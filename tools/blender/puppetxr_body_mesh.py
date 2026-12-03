# Fits the sculpted body of data/motion/body.blend to the body skeleton of src/sim.cpp and writes
# data/motion/body_mesh.json, the clothed body that passthrough and environment depth show when the
# simulated user's body is visible (config body.visible, docs/body-tracking.md, Visible body):
#
#   HOME=/tmp blender -b data/motion/body.blend --factory-startup --disable-autoexec --python tools/blender/puppetxr_body_mesh.py -- src/sim.cpp data/motion/hand_mesh.json data/motion/body_mesh.json
#
# The sculpt stands in an A-pose facing -Y, Z up. It is scaled to the skeleton's height and bound
# where it stands: the joints are found in it (ankles and wrists where the limb is narrowest, the
# others where the skeleton's proportions put them, centred in the limb), turned from the T-pose of
# Meta's default skeleton so each bone runs along the sculpt's, and skinning carries the rest. Head
# and neck are cut off, as the headset's cameras never see them and its eyes would sit inside them,
# and so are the hands: the hand mesh of data/motion/hand_mesh.json is joined to each forearm instead,
# so the skin runs on from the arm into the hand without an edge. Faces are a T-shirt, trousers, shoes or skin;
# clothes and shoes are smoothed, so they read as cloth rather than anatomy.

import base64
import json
import math
import re
import struct
import sys

import bmesh
import bpy
from mathutils import Matrix, Quaternion, Vector
from mathutils.kdtree import KDTree

HEIGHT = 1.75          # SIM_BODY_REFERENCE_HEIGHT
NECK_CUT = 1.42        # m: above this the head and neck are cut off, at the collar, as the chin hides the neck
STITCH = 0.02          # m before the wrist joint where the forearm is cut and joined to the hand mesh
STITCH_RINGS = 3       # rings of the join between the forearm and the hand
SHOES = 0.105          # m: feet below are shoes
WAIST = 0.985          # m: the trousers' waistband
SLEEVE = 0.55          # of the upper arm from the shoulder: the T-shirt's sleeve
SMOOTH_SHIRT = 24      # passes over the T-shirt: a loose shirt hangs flatter than the skin under it
SMOOTH_TROUSERS = 6
SMOOTH_SHOES = 14
WEIGHT_SMOOTHING = 3
INFLUENCES = 4
BODY_DECIMATE = 0.5     # of the sculpt's faces kept: a self view needs fewer than a sculpt has
HAND_DECIMATE = 0.5     # of the hand mesh's faces kept in the body (XR_FB_hand_tracking_mesh keeps them all)
MAX_VERTICES, MAX_INDICES = 16000, 96000  # SIM_BODY_MESH_MAX_VERTICES, SIM_BODY_MESH_MAX_INDICES

SKIN, SHIRT, TROUSERS, SHOES_MATERIAL = 0, 1, 2, 3

# SIM_BodyJoint
HIPS, SPINE_LOWER, SPINE_MIDDLE, SPINE_UPPER, CHEST, NECK, HEAD = 1, 2, 3, 4, 5, 6, 7
SHOULDER = {"left": 8, "right": 13}   # + 1 scapula, + 2 upper arm, + 3 lower arm, + 4 wrist twist
UPPER_LEG = {"left": 70, "right": 77}  # + 1 lower leg, + 2 ankle twist, + 3 ankle, + 4 subtalar, + 5 transverse, + 6 ball
SIDE_X = {"left": -1.0, "right": 1.0}  # the skeleton's +X is the body's right


def rest_skeleton(sim_cpp):
    # sim_body_torso_rest and sim_body_leg_rest, by joint
    with open(sim_cpp) as f:
        text = f.read()

    def table(name):
        body = re.search(r"static const SIM_BodyRest %s\[\d+\] = \{(.*?)\n\};" % name, text, re.S).group(1)
        rows = re.findall(r"\{ \{ ([^}]*) \}, \{ ([^}]*) \} \}", body)
        return [(Vector([float(c.rstrip("f")) for c in p.split(",")]), Quaternion([float(c.rstrip("f")) for c in q.split(",")][3:] + [float(c.rstrip("f")) for c in q.split(",")][:3])) for p, q in rows]

    rest = {}
    for j, row in enumerate(table("sim_body_torso_rest")):
        rest[j] = row
    for j, row in enumerate(table("sim_body_leg_rest")):
        rest[70 + j] = row
    return rest


def decimated(mesh, ratio):
    # Blender's collapse decimation of a copy, as the modifier applies it
    obj = bpy.data.objects.new("decimate", mesh)
    bpy.context.collection.objects.link(obj)
    modifier = obj.modifiers.new("decimate", "DECIMATE")
    modifier.ratio = ratio
    depsgraph = bpy.context.evaluated_depsgraph_get()
    out = bpy.data.meshes.new_from_object(obj.evaluated_get(depsgraph))
    bpy.data.objects.remove(obj, do_unlink=True)
    return out


def sculpt():
    # The sculpt in the skeleton's frame: +X right, +Y up, facing -Z, feet on the floor, centred
    obj = bpy.data.objects["body"]
    mesh = obj.data.copy()
    mesh.transform(obj.matrix_world)
    low = min(v.co.z for v in mesh.vertices)
    high = max(v.co.z for v in mesh.vertices)
    band = [v.co for v in mesh.vertices if 0.50 < (v.co.z - low) / (high - low) < 0.58]
    cx = sum(p.x for p in band) / len(band)
    s = HEIGHT / (high - low)
    # (x, y, z) -> (-x, z, y) turns -Y forward into -Z forward and the sculpt's left (+X) to -X
    mesh.transform(Matrix.Scale(s, 4) @ Matrix(((-1, 0, 0, 0), (0, 0, 1, 0), (0, 1, 0, 0), (0, 0, 0, 1))) @ Matrix.Translation((-cx, 0, -low)))
    return decimated(mesh, BODY_DECIMATE)


def centroid(points):
    return sum(points, Vector()) / len(points) if points else None


def landmarks(mesh):
    V = [v.co.copy() for v in mesh.vertices]
    marks = {}
    for side, sx in SIDE_X.items():
        leg = lambda y, half=0.004: [p for p in V if abs(p.y - y) < half and 0.005 < sx * p.x < 0.25]
        knee = centroid(leg(0.479, 0.006))
        thigh = centroid(leg(0.80, 0.006))
        shin = centroid(leg(0.11, 0.004))
        marks[side + "_hip"] = Vector((sx * 0.08, 0.898, thigh.z))
        marks[side + "_knee"] = knee
        marks[side + "_ankle"] = Vector((shin.x, 0.075, shin.z))
        # The arm: far from the torso, below the armpit; its wrist where it is narrowest
        arm = [p for p in V if sx * p.x > 0.21 and 0.6 < p.y < 1.36]
        top = max(arm, key=lambda p: p.y)
        bottom = min(arm, key=lambda p: p.y)
        axis = (bottom - top).normalized()
        along = [((p - top).dot(axis), p) for p in arm]
        length = max(d for d, _ in along)
        best = None
        for i in range(80):
            t = length * (0.45 + i * 0.006)
            ring = [p for d, p in along if abs(d - t) < 0.004]
            if len(ring) < 6:
                continue
            c = centroid(ring)
            r = max((p - c).length for p in ring)
            if best is None or r < best[0]:
                best = (r, c)
        wrist = best[1]
        shoulder = Vector((sx * 0.175, 1.40, 0.0))
        shoulder.z = centroid([p for p in V if (p - shoulder).length < 0.06]).z
        elbow = shoulder.lerp(wrist, 0.256 / (0.256 + 0.254))
        bone = (wrist - shoulder).normalized()
        elbow = centroid([p for p in V if abs((p - elbow).dot(bone)) < 0.006 and (p - elbow).length < 0.07])
        marks[side + "_shoulder"] = shoulder
        marks[side + "_elbow"] = elbow
        marks[side + "_wrist"] = wrist
    return marks


def turned(rest, joint, child, head, tail):
    # The rest orientation turned so the bone from joint to child runs from head to tail
    position, orientation = rest[joint]
    delta = (rest[child][0] - position).rotation_difference(tail - head)
    return (head.copy(), delta @ orientation, delta)


def bind_skeleton(rest, marks):
    bind = {j: (p.copy(), q.copy()) for j, (p, q) in rest.items()}
    for side in SIDE_X:
        s, u = SHOULDER[side], UPPER_LEG[side]
        shoulder, elbow, wrist = marks[side + "_shoulder"], marks[side + "_elbow"], marks[side + "_wrist"]
        bind[s + 2] = turned(rest, s + 2, s + 3, shoulder, elbow)[:2]
        lower = turned(rest, s + 3, s + 4, elbow, wrist)
        bind[s + 3] = lower[:2]
        # The twist sits where it does on the rest forearm, 0.231 of its 0.254 m
        bind[s + 4] = (elbow.lerp(wrist, 0.231 / 0.254), lower[2] @ rest[s + 4][1])
        hip, knee, ankle = marks[side + "_hip"], marks[side + "_knee"], marks[side + "_ankle"]
        bind[u] = turned(rest, u, u + 1, hip, knee)[:2]
        shin = turned(rest, u + 1, u + 2, knee, ankle)
        bind[u + 1] = shin[:2]
        # The foot keeps its rest shape, moved to the sculpt's ankle
        offset = ankle - rest[u + 3][0]
        for j in range(u + 2, u + 7):
            bind[j] = (rest[j][0] + offset, rest[j][1].copy())
    return bind


def cut(mesh, marks):
    # Head and neck off above NECK_CUT, the hands off past the wrists; every opening capped
    bm = bmesh.new()
    bm.from_mesh(mesh)
    bmesh.ops.bisect_plane(bm, geom=bm.verts[:] + bm.edges[:] + bm.faces[:], dist=0.001, plane_co=(0, NECK_CUT, 0), plane_no=(0, 1, 0), clear_outer=True)
    for side in SIDE_X:
        wrist, elbow = marks[side + "_wrist"], marks[side + "_elbow"]
        normal = (wrist - elbow).normalized()
        # Only the arm: the plane would cut the thigh where the hand hangs beside it
        geom = [v for v in bm.verts if (v.co - wrist).length < 0.25 and SIDE_X[side] * v.co.x > 0.26]
        edges = list({e for v in geom for e in v.link_edges})
        faces = list({f for v in geom for f in v.link_faces})
        bmesh.ops.bisect_plane(bm, geom=geom + edges + faces, dist=0.001, plane_co=wrist - normal * STITCH, plane_no=normal, clear_outer=True)
    bmesh.ops.holes_fill(bm, edges=[e for e in bm.edges if e.is_boundary], sides=0)
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    # Islands left behind by the cuts (fingertips beside the thigh) go
    seen, islands = set(), []
    for v in bm.verts:
        if v in seen:
            continue
        stack, island = [v], []
        seen.add(v)
        while stack:
            x = stack.pop()
            island.append(x)
            for e in x.link_edges:
                o = e.other_vert(x)
                if o not in seen:
                    seen.add(o)
                    stack.append(o)
        islands.append(island)
    islands.sort(key=len, reverse=True)
    bmesh.ops.delete(bm, geom=[v for island in islands[1:] for v in island], context="VERTS")
    bm.to_mesh(mesh)
    bm.free()
    mesh.update()


def hems(mesh, marks):
    # Edge loops where the clothes end, so their borders run straight instead of along the sculpt's faces
    bm = bmesh.new()
    bm.from_mesh(mesh)

    def bisect(keep, co, no):
        geom = [v for v in bm.verts if keep(v.co)]
        edges = list({e for v in geom for e in v.link_edges})
        faces = list({f for v in geom for f in v.link_faces})
        bmesh.ops.bisect_plane(bm, geom=geom + edges + faces, dist=0.0005, plane_co=co, plane_no=no)

    bisect(lambda p: abs(p.x) < 0.24, (0, WAIST, 0), (0, 1, 0))
    bisect(lambda p: True, (0, SHOES, 0), (0, 1, 0))
    for side, sx in SIDE_X.items():
        shoulder, elbow = marks[side + "_shoulder"], marks[side + "_elbow"]
        bone = elbow - shoulder
        bisect(lambda p, sx=sx, shoulder=shoulder: sx * p.x > abs(shoulder.x) - 0.03 and p.y > 1.0, shoulder + bone * SLEEVE, bone.normalized())
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    bm.to_mesh(mesh)
    bm.free()
    mesh.update()


def materials(mesh, marks):
    # Per face: trousers from the waistband to the shoes, a T-shirt above with sleeves over part of
    # the upper arm, closed at the collar, skin for the rest of the arms
    out = []
    for f in mesh.polygons:
        c = f.center
        m = SHIRT
        if c.y < SHOES:
            m = SHOES_MATERIAL
        elif c.y < WAIST and abs(c.x) < 0.24:
            m = TROUSERS
        else:
            for side, sx in SIDE_X.items():
                shoulder, elbow = marks[side + "_shoulder"], marks[side + "_elbow"]
                bone = elbow - shoulder
                t = (c - shoulder).dot(bone) / bone.length_squared
                if sx * c.x > abs(shoulder.x) - 0.01 and t > SLEEVE:
                    m = SKIN
        out.append(m)
    return out


def split_materials(mesh, face_materials):
    # Vertices on a border between two materials are split, so every triangle has one colour
    bm = bmesh.new()
    bm.from_mesh(mesh)
    bm.faces.ensure_lookup_table()
    layer = bm.faces.layers.int.new("material")
    for f, m in zip(bm.faces, face_materials):
        f[layer] = m
    border = [e for e in bm.edges if len(e.link_faces) == 2 and e.link_faces[0][layer] != e.link_faces[1][layer]]
    bmesh.ops.split_edges(bm, edges=border)
    bm.to_mesh(mesh)
    mesh.update()
    result = [f[layer] for f in bm.faces]
    bm.free()
    return result


def smooth(mesh, face_materials):
    # The clothes and shoes smoothed, their borders held so the parts stay closed
    vertex_material = {}
    for f, m in zip(mesh.polygons, face_materials):
        for v in f.vertices:
            vertex_material.setdefault(v, set()).add(m)
    neighbours = [[] for _ in mesh.vertices]
    for a, b in mesh.edge_keys:
        neighbours[a].append(b)
        neighbours[b].append(a)
    # After the split the borders are open edges, one face each
    faces_of = {}
    for f in mesh.polygons:
        for key in f.edge_keys:
            faces_of[key] = faces_of.get(key, 0) + 1
    border = {v for key, count in faces_of.items() if count == 1 for v in key}
    for passes, material in ((SMOOTH_SHIRT, SHIRT), (SMOOTH_TROUSERS, TROUSERS), (SMOOTH_SHOES, SHOES_MATERIAL)):
        moving = [v for v, ms in vertex_material.items() if ms == {material} and v not in border]
        # Taubin's: a step in and one a little further out, so the cloth does not shrink
        for step in range(2 * passes):
            factor = 0.5 if step % 2 == 0 else -0.53
            co = [v.co.copy() for v in mesh.vertices]
            for v in moving:
                mean = sum((co[o] for o in neighbours[v]), Vector()) / len(neighbours[v])
                mesh.vertices[v].co = co[v] + (mean - co[v]) * factor
    mesh.update()


def heat_weights(mesh, bind):
    # Blender's automatic weights from bones joint -> child, kept as the mesh's vertex groups, named
    # by joint, so splitting the mesh carries them along
    chains = [(HIPS, SPINE_LOWER), (SPINE_LOWER, SPINE_MIDDLE), (SPINE_MIDDLE, SPINE_UPPER), (SPINE_UPPER, CHEST), (CHEST, NECK)]
    for side in SIDE_X:
        s, u = SHOULDER[side], UPPER_LEG[side]
        chains += [(s, s + 1), (s + 1, s + 2), (s + 2, s + 3), (s + 3, s + 4), (u, u + 1), (u + 1, u + 3)]
        chains += [(u + 3, u + 6)]
    body = bpy.data.objects.new("fit", mesh)
    armature = bpy.data.objects.new("bones", bpy.data.armatures.new("bones"))
    for o in (body, armature):
        bpy.context.collection.objects.link(o)
    bpy.context.view_layer.objects.active = armature
    bpy.ops.object.mode_set(mode="EDIT")
    for joint, child in chains:
        bone = armature.data.edit_bones.new(str(joint))
        bone.head, bone.tail = bind[joint][0], bind[child][0]
    # The wrist twist bone runs on to the cut
    for side in SIDE_X:
        s = SHOULDER[side]
        bone = armature.data.edit_bones.new(str(s + 4))
        bone.head = bind[s + 4][0]
        bone.tail = bind[s + 4][0] + (bind[s + 4][0] - bind[s + 3][0]).normalized() * 0.03
    bpy.ops.object.mode_set(mode="OBJECT")
    for o in bpy.context.selected_objects:
        o.select_set(False)
    body.select_set(True)
    armature.select_set(True)
    bpy.context.view_layer.objects.active = armature
    bpy.ops.object.parent_set(type="ARMATURE_AUTO")
    missing = sum(1 for v in mesh.vertices if not any(g.weight > 1e-4 for g in v.groups))
    if missing:
        sys.exit("puppetxr_body_mesh.py: the heat weights leave %d vertices without a bone" % missing)
    return {g.index: int(g.name) for g in body.vertex_groups}


def read_weights(mesh, names):
    weights = [{names[g.group]: g.weight for g in v.groups if g.weight > 1e-4} for v in mesh.vertices]
    weights = [{n: x / sum(w.values()) for n, x in w.items()} for w in weights]
    neighbours = [[] for _ in weights]
    for a, b in mesh.edge_keys:
        neighbours[a].append(b)
        neighbours[b].append(a)
    for _ in range(WEIGHT_SMOOTHING):
        smooth = []
        for v, w in enumerate(weights):
            mixed = {n: 0.5 * x for n, x in w.items()}
            for other in neighbours[v]:
                for n, x in weights[other].items():
                    mixed[n] = mixed.get(n, 0.0) + 0.5 * x / max(len(neighbours[v]), 1)
            smooth.append(mixed)
        weights = smooth
    return weights


def unpack(document, key, fmt, count):
    return struct.unpack("<%d%s" % (count, fmt), base64.b64decode(document[key]))


def hand_part(hand_path, side, wrist):
    # The hand mesh in the wrist's frame (the left one mirrored across x, as the simulator does),
    # cut at the wrist, posed at `wrist`; per vertex its position, hand joints and weights
    with open(hand_path) as f:
        doc = json.load(f)
    n = doc["vertices"]
    pos = unpack(doc, "positions", "f", 3 * n)
    joints = unpack(doc, "joints", "B", 2 * n)
    weights = unpack(doc, "weights", "f", 2 * n)
    idx = unpack(doc, "indices", "H", 3 * doc["triangles"])
    sx = SIDE_X[side]
    local = [Vector((sx * pos[3 * i], pos[3 * i + 1], pos[3 * i + 2])) for i in range(n)]
    full = bpy.data.meshes.new("hand")
    faces = [(idx[t], idx[t + 2], idx[t + 1]) if sx < 0 else (idx[t], idx[t + 1], idx[t + 2]) for t in range(0, len(idx), 3)]
    full.from_pydata(local, [], faces)
    full.update()
    bm = bmesh.new()
    bm.from_mesh(decimated(full, HAND_DECIMATE))
    # Behind the wrist (+Z) is the stub of forearm the hand mesh ends in
    bmesh.ops.bisect_plane(bm, geom=bm.verts[:] + bm.edges[:] + bm.faces[:], dist=0.0005, plane_co=(0, 0, 0), plane_no=(0, 0, 1), clear_outer=True)
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    tree = KDTree(n)
    for i, p in enumerate(local):
        if p.z <= 0.0:
            tree.insert(p, i)
    tree.balance()
    bm.verts.index_update()
    out_pos, out_weights = [], []
    for v in bm.verts:
        _, i, _ = tree.find(v.co)
        w = {}
        for k in range(2):
            if weights[2 * i + k] > 0.0:
                w[joints[2 * i + k]] = w.get(joints[2 * i + k], 0.0) + weights[2 * i + k]
        out_pos.append(wrist[0] + wrist[1] @ v.co)
        out_weights.append(w)
    tris = [[v.index for v in f.verts] for f in bm.faces]
    bm.free()
    return out_pos, out_weights, tris


def wrist_frame(marks, side):
    # XR_EXT_hand_tracking's wrist axes on the sculpt's wrist: +Z back along the forearm, +Y out of
    # the back of the hand, which faces away from the body
    wrist, elbow = marks[side + "_wrist"], marks[side + "_elbow"]
    z = (elbow - wrist).normalized()
    out = Vector((SIDE_X[side], 0.0, 0.0))
    y = (out - z * out.dot(z)).normalized()
    x = y.cross(z)
    return (wrist.copy(), Matrix((x, y, z)).transposed().to_quaternion().to_matrix())


def ring_of(positions, triangles, near, axis):
    # The open edge loop of the mesh near a point, sorted by its angle about the axis
    count = {}
    for t in range(0, len(triangles), 3):
        for a, b in ((triangles[t], triangles[t + 1]), (triangles[t + 1], triangles[t + 2]), (triangles[t + 2], triangles[t])):
            key = (min(a, b), max(a, b))
            count[key] = count.get(key, 0) + 1
    ring = {v for key, c in count.items() if c == 1 for v in key if (positions[v] - near).length < 0.07}
    u = axis.orthogonal().normalized()
    w = axis.cross(u)
    centre = sum((positions[v] for v in ring), Vector()) / len(ring)
    angle = lambda v: math.atan2((positions[v] - centre).dot(w), (positions[v] - centre).dot(u))
    return sorted(ring, key=angle), centre, u, w


def zipper(a, b, angle):
    # Triangles between two closed loops sorted by angle, walking both by angle
    tris = []
    i = j = 0
    na, nb = len(a), len(b)
    unwrap = lambda loop, k: angle(loop[k % len(loop)]) + 2 * math.pi * (k // len(loop))
    while i < na or j < nb:
        if j >= nb or (i < na and unwrap(a, i + 1) < unwrap(b, j + 1)):
            tris.append((a[i % na], a[(i + 1) % na], b[j % nb]))
            i += 1
        else:
            tris.append((a[i % na], b[(j + 1) % nb], b[j % nb]))
            j += 1
    return tris


def stitch(positions, weights, materials_of, triangles, marks, hand_path):
    # Each forearm, cut STITCH before the wrist, runs on into the hand mesh through rings that
    # blend the two cross sections and their weights; the hands' triangles go last
    hands = []
    for side in ("left", "right"):
        wrist, elbow = marks[side + "_wrist"], marks[side + "_elbow"]
        axis = (wrist - elbow).normalized()
        plane = wrist - axis * STITCH
        cap = lambda v: abs((positions[v] - plane).dot(axis)) < 1.5e-3 and (positions[v] - plane).length < 0.07
        kept = []
        for t in range(0, len(triangles), 3):
            if not (cap(triangles[t]) and cap(triangles[t + 1]) and cap(triangles[t + 2])):
                kept += triangles[t:t + 3]
        triangles[:] = kept
        frame = wrist_frame(marks, side)
        hand_pos, hand_weights, hand_tris = hand_part(hand_path, side, frame)
        base = len(positions)
        first = 18 if side == "left" else 44  # SIM_BodyJoint::LeftHandPalm, RightHandPalm
        positions += hand_pos
        weights += [{first + j: x for j, x in w.items()} for w in hand_weights]
        materials_of += [SKIN] * len(hand_pos)
        hand_triangles = [base + v for tri in hand_tris for v in tri]
        arm, arm_centre, u, w = ring_of(positions, triangles, plane, axis)
        hand, hand_centre, _, _ = ring_of(positions, hand_triangles, wrist, axis)
        angle_of = {}
        for loop, centre in ((arm, arm_centre), (hand, hand_centre)):
            for v in loop:
                angle_of[v] = math.atan2((positions[v] - centre).dot(w), (positions[v] - centre).dot(u))
        # Intermediate rings at the angles of the longer loop, each point between the loops' points
        # at that angle, the weights blended the same way
        n = max(len(arm), len(hand))
        def at(loop, a):
            angles = [angle_of[v] for v in loop]
            for k in range(len(loop)):
                a0, a1 = angles[k], angles[(k + 1) % len(loop)] + (2 * math.pi if k + 1 == len(loop) else 0.0)
                t = (a + 2 * math.pi if a < a0 else a)
                if a0 <= t <= a1:
                    f = (t - a0) / max(a1 - a0, 1e-6)
                    return positions[loop[k]].lerp(positions[loop[(k + 1) % len(loop)]], f), (loop[k], loop[(k + 1) % len(loop)], f)
            return positions[loop[0]], (loop[0], loop[0], 0.0)
        def blend(*parts):
            out = {}
            for wts, f in parts:
                for j, x in wts.items():
                    out[j] = out.get(j, 0.0) + x * f
            return out
        loops = [arm]
        start = min(angle_of[v] for v in arm + hand)
        for r in range(1, STITCH_RINGS + 1):
            s = r / (STITCH_RINGS + 1)
            s = s * s * (3 - 2 * s)
            ring = []
            for k in range(n):
                a = start + 2 * math.pi * k / n
                pa, (a0, a1, fa) = at(arm, a)
                pb, (b0, b1, fb) = at(hand, a)
                positions.append(pa.lerp(pb, s))
                weights.append(blend((weights[a0], (1 - fa) * (1 - s)), (weights[a1], fa * (1 - s)), (weights[b0], (1 - fb) * s), (weights[b1], fb * s)))
                materials_of.append(SKIN)
                angle_of[len(positions) - 1] = a - 2 * math.pi if a > math.pi else a
                ring.append(len(positions) - 1)
            ring.sort(key=lambda v: angle_of[v])
            loops.append(ring)
        loops.append(hand)
        bridge = []
        for k in range(len(loops) - 1):
            bridge += zipper(loops[k], loops[k + 1], lambda v: angle_of[v])
        # Wound to face out of the arm
        for a, b, c in bridge:
            normal = (positions[b] - positions[a]).cross(positions[c] - positions[a])
            mid = (positions[a] + positions[b] + positions[c]) / 3
            outward = mid - plane - axis * (mid - plane).dot(axis)
            triangles += [a, b, c] if normal.dot(outward) >= 0 else [a, c, b]
        hands.append(hand_triangles)
    body_count = len(triangles)
    ranges = []
    for hand_triangles in hands:
        ranges.append([len(triangles), len(hand_triangles)])
        triangles += hand_triangles
    return body_count, ranges


def main():
    sim_cpp, hand_path, out_path = sys.argv[sys.argv.index("--") + 1:][:3]
    rest = rest_skeleton(sim_cpp)
    mesh = sculpt()
    marks = landmarks(mesh)
    bind = bind_skeleton(rest, marks)
    cut(mesh, marks)
    hems(mesh, marks)
    names = heat_weights(mesh, bind)
    face_materials = materials(mesh, marks)
    face_materials = split_materials(mesh, face_materials)
    smooth(mesh, face_materials)
    weights = read_weights(mesh, names)

    positions = [v.co.copy() for v in mesh.vertices]
    vertex_material = [SKIN] * len(positions)
    triangles = []
    for f, m in zip(mesh.polygons, face_materials):
        corners = list(f.vertices)
        for i in range(1, len(corners) - 1):
            triangles += [corners[0], corners[i], corners[i + 1]]
        for v in corners:
            vertex_material[v] = m
    body_count, hand_ranges = stitch(positions, weights, vertex_material, triangles, marks, hand_path)
    frames = {side: wrist_frame(marks, side) for side in ("left", "right")}
    if len(positions) > MAX_VERTICES or len(triangles) > MAX_INDICES:
        sys.exit("puppetxr_body_mesh.py: %d vertices and %d indices are more than the simulator holds" % (len(positions), len(triangles)))
    normals = [Vector() for _ in positions]
    neighbours = [set() for _ in positions]
    for t in range(0, len(triangles), 3):
        a, b, c = triangles[t:t + 3]
        n = (positions[b] - positions[a]).cross(positions[c] - positions[a])
        for x in (a, b, c):
            normals[x] += n
            neighbours[x].update((a, b, c))
    # Slivers where the hand mesh is cut can leave a vertex whose faces cancel: it takes its neighbours'
    for _ in range(4):
        for v, n in enumerate(normals):
            if n.length < 1e-9:
                normals[v] = sum((normals[o] for o in neighbours[v] if normals[o].length >= 1e-9), Vector())
    normals = [n.normalized() for n in normals]
    if any(n.length < 0.5 for n in normals):
        sys.exit("puppetxr_body_mesh.py: a vertex has no normal")

    joints, influences = [], []
    for w in weights:
        top = sorted(w.items(), key=lambda x: (-x[1], x[0]))[:INFLUENCES]
        total = sum(x for _, x in top)
        rounded = [round(x / total, 3) for _, x in top]
        rounded[0] = round(1.0 - sum(rounded[1:]), 3)
        top += [(top[0][0], 0.0)] * (INFLUENCES - len(top))
        rounded += [0.0] * (INFLUENCES - len(rounded))
        joints += [j for j, _ in top]
        influences += rounded

    def pack(fmt, values):
        return base64.b64encode(struct.pack("<" + fmt * len(values), *values)).decode("ascii")

    used = sorted({j for j in joints})
    document = {
        "format": "puppetxr-body-mesh",
        "version": 1,
        "source": "fitted by tools/blender/puppetxr_body_mesh.py to the body skeleton of src/sim.cpp; sculpt: Human Base Meshes 1.4.1, Blender Studio, CC0",
        "height": HEIGHT,
        "bind": [[j, [round(c, 5) for c in bind[j][0]], [round(c, 6) for c in (bind[j][1].x, bind[j][1].y, bind[j][1].z, bind[j][1].w)]] for j in used if j in bind and not 18 <= j < 70],
        "vertices": len(positions),
        "triangles": len(triangles) // 3,
        "positions": pack("f", [c for p in positions for c in p]),
        "normals": pack("f", [c for n in normals for c in n]),
        "joints": pack("B", joints),
        "weights": pack("f", influences),
        "materials": pack("B", vertex_material),
        "body_indices": body_count,
        "hands": hand_ranges,
        "wrists": [[[round(c, 5) for c in frames[side][0]], [round(c, 6) for c in (lambda q: (q.x, q.y, q.z, q.w))(frames[side][1].to_quaternion())]] for side in ("left", "right")],
        "indices": pack("H", triangles),
    }
    with open(out_path, "w") as f:
        f.write(json.dumps(document, indent=1) + "\n")
    print("BODY", len(positions), "vertices", len(triangles) // 3, "triangles,", len(used), "joints")


main()
