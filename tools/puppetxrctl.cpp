#include "base.h"

#include <stdio.h>
#include <stdlib.h>

//
// Types
//

#define CTL_MAX_SIMULATORS 64
#define CTL_MAX_REQUEST    32767          // matches API_MAX_LINE - 1 (plus trailing newline)
#define CTL_MAX_REPLY      (1024 * 1024)  // upper bound on one reply line
#define CTL_EXIT_OK        0
#define CTL_EXIT_FAILED    1 // the simulator refused the command
#define CTL_EXIT_USAGE     2
#define CTL_EXIT_CONNECT   3 // no simulator, ambiguous target, version mismatch or lost connection

namespace
{

enum class CTL_ReceiveStatus : u8
{
    Ok,
    Timeout,
    Closed,
    TooLarge,
};

struct CTL_Simulator
{
    u32  pid;
    u32  port;
    char address[64];
    char app[128];
    char version[32];
};

struct CTL_Discovery
{
    char          dir[OS_MAX_PATH];
    CTL_Simulator simulators[CTL_MAX_SIMULATORS];
    u32           count;
};

struct CTL_Connection
{
    OS_Socket*  socket;
    Array<char> buffer;
    i32         next_id;
};

struct CTL_Options
{
    const char* target;
    b8          json;
    u32         timeout_ms;
};

// A float as JSON that reads back bit-exactly
struct CTL_Number
{
    char text[32];
};

} // namespace

//
// Statics
//

static const char* ctl_usage =
    "usage: puppetxrctl [--target <pid|app|host:port>] [--json] [--timeout <ms>] <command> [args]\n"
    "\n"
    "  list                                 running simulators\n"
    "  status\n"
    "  pose <device> [x y z [qx qy qz qw]]  get, or set in stage space; devices: head, left, right\n"
    "  active <device> on|off\n"
    "  haptic left|right [main|trigger|thumb] what the app plays: active, amplitude, frequency, remaining_s\n"
    "  input <device> <input> [x [y]|on|off] get or set, e.g. input right trigger/value 1\n"
    "  controls on|off                      keyboard and mouse control of the simulator\n"
    "  fixed-step on|off\n"
    "  focus on|off            the app's focus; off as a system menu over it\n"
    "  presence on|off         the headset on or off (XR_EXT_user_presence)\n"
    "  recenter\n"
    "  profile [name]                       get or set the control profile: what keyboard and mouse drive\n"
    "  profiler start <path> | stop         a zone profile capture into a Chrome trace (docs/profiling.md)\n"
    "  mode [body|head|left|right]          the profiles that were the control modes\n"
    "  reset [hands]                        head and hands to their start poses, or hands in front of the head\n"
    "  point left|right <u> <v> [left|right] [grip <pitch>] [ahead <m>] [at <m>]  aim from an eye through (u, v) of\n"
    "                                       its image, 0 0 top left; the aim pose, or the grip turned pitch degrees up\n"
    "                                       (OVRPlugin: grip -60); ahead starts the ray that far along it from the eye; a\n"
    "                                       tracked hand aims from the shoulder and hits (u, v) at m metres (default 1)\n"
    "  key <name> down|up                   press or release a key as a person would, names as in docs/config.md\n"
    "  mouse <dx> <dy>                      relative mouse motion in pixels; turns as the captured mouse does\n"
    "  mirror left|right|both\n"
    "  screenshot <path>                    PNG of the last composited frame, written by the simulator\n"
    "  wait <frames>                        returns once that many more frames ran\n"
    "  pause | resume                       hold the app in xrWaitFrame, or let it run\n"
    "  step <frames>                        run exactly that many frames, then pause\n"
    "  frame fault wait|begin|locate|end <XrResult> [count]   fail the next frame calls, e.g. -2 (runtime failure)\n"
    "  record start <path> | record stop\n"
    "  replay start <path> | replay stop\n"
    "  controller [oculus_touch|khr_simple|meta_touch_pro|meta_touch_plus]\n"
    "  hand left|right [controller|hand]  what tracks the hand; a tracked hand pinches with trigger/value, grabs with squeeze/value\n"
    "  gesture list | show <name>           the loaded gestures, a gesture's JSON (docs/hand-motion.md)\n"
    "  gesture check <file> | load <file|dir>   check a file here, or load files into the simulator\n"
    "  gesture play <name|file.json> [left|right] [k=v ...]   play on that hand with params (v: a number,\n"
    "                                       x,y,z, or an expression); prints the play id\n"
    "  gesture wait <play> | events <play> | stop   the events once it ended, now, or stop it\n"
    "  body                                 the body tracking joints in stage space (docs/body-tracking.md)\n"
    "  body get | reset | set <json>        the body as JSON, back to the configured one, or merge JSON onto it\n"
    "  body save <file> | load <file>       the body to a file, or the configured body with the file's on top\n"
    "  body height <m> | pose stand|t_pose|a_pose|arms_forward|sit | bone <joint> <scale>\n"
    "  body joint <joint> rot <x y z w> | tracked on|off | confidence <c>\n"
    "  body arm|leg left|right follow|posed  an arm follows its controller, a leg the floor, or both hold their pose\n"
    "  face                                 the 70 face weights and where the eyes look (docs/face-tracking.md)\n"
    "  face get | reset | set <json> | save <file> | load <file>   as for body\n"
    "  face preset neutral|smile|frown|surprise|eyes_closed|jaw_open | weight <name> <w> | viseme <name> <w>\n"
    "  face blink on|off | gaze <yaw> <pitch> | look <x y z> | look ahead   blinks, the gaze from the head\n"
    "                                       in degrees, or the eyes on a point in stage space\n"
    "  vkb                                  the app's virtual keyboard: shown, pose, scale, text context\n"
    "  vkb key <name>                       where a key's top is; a letter or digit, ',' '.', backspace, enter, shift or space\n"
    "  vkb type <text>                      type into the shown keyboard at the next frame; \\n is enter, \\b backspace\n"
    "  props                                the props: id, kind, motion, pose, where it is now\n"
    "  prop add qr <text> <x y z> [qx qy qz qw]     a QR code facing its +Z; prop add keyboard <x y z> [q]\n"
    "  prop add mesh <model> <x y z> [q]    a model, built in (chair, pencil, case) or loaded\n"
    "  prop move <id> <x y z> [qx qy qz qw]\n"
    "  prop motion <id> still | linear <x y z> <speed> | circle <radius> <speed>\n"
    "  prop size <id> <meters> | prop text <id> <text> | prop remove <id>\n"
    "  prop scale <id> <factor> | prop model <id> <model>\n"
    "  models                               the loaded and the built-in models\n"
    "  model load <path> [name]             a .glb or .gltf as a model, named after the file by default\n"
    "  room [name|none]\n"
    "  anchors                              stored anchors of the app and simulated user, local then cloud\n"
    "  anchors wipe [cloud]                 empty the local store, with cloud also the user's cloud anchors\n"
    "  anchors fault save|erase|load|share <XrResult> [count]   fail the next requests, e.g. -1000169002 (network timeout)\n"
    "  anchors timing <latency frames> <localize frames>\n"
    "  anchors lose <frames>                the anchors lose tracking for that many frames, 0 finds them again\n"
    "  origin                               where the stage origin lay in the room at instance creation\n"
    "  drift                                tracking drift: where STAGE lies in the stage at creation, and its rate\n"
    "  drift <x y z> [yaw] | drift reset    move the tracking origin now, metres and degrees about +Y; the room stays\n"
    "  drift rate <x y z> [yaw]             drift every frame by m/s and degrees/s; drift rate 0 0 0 stops\n"
    "  exit                                 ask the app to end its session\n"
    "  send <json>                          one raw request\n"
    "  shell [once]                         commands or raw JSON lines from stdin, JSON replies on stdout;\n"
    "                                       once ends with the instance instead of following the app to its next\n"
    "\n"
    "Simulators listen only when started with PUPPETXR_CONTROL=1. Client and simulator must be the same version.\n";

static void version_string (char* out, usize size)
{
    cstr_format(out, size, "%u.%u.%u", (u32)PUPPETXR_BUILD_VERSION_MAJOR, (u32)PUPPETXR_BUILD_VERSION_MINOR, (u32)PUPPETXR_BUILD_VERSION_PATCH);
}

static void discovery_entry (const char* name, void* user)
{
    CTL_Discovery& discovery = *(CTL_Discovery*)user;
    const usize    length    = cstr_length(name);
    if (length < 6 || !cstr_equal(name + length - 5, ".json") || discovery.count == CTL_MAX_SIMULATORS)
    {
        return;
    }
    char path[OS_MAX_PATH];
    cstr_format(path, sizeof(path), "%s/%s", discovery.dir, name);
    // A file nobody holds belongs to a simulator that is gone, crashed or not
    if (os_lock_file_is_stale(path))
    {
        os_delete_file(path);
        return;
    }
    JsonParser* parser = json_parse_from_file(path);
    if (!parser)
    {
        return;
    }
    const JsonValue root      = json_get_root(parser);
    CTL_Simulator&  simulator = discovery.simulators[discovery.count];
    simulator                 = {};
    json_find_uint(root, "pid", simulator.pid);
    json_find_uint(root, "port", simulator.port);
    json_find_string(root, "address", simulator.address, nullptr, sizeof(simulator.address), "127.0.0.1");
    json_find_string(root, "app", simulator.app, nullptr, sizeof(simulator.app));
    json_find_string(root, "version", simulator.version, nullptr, sizeof(simulator.version));
    json_release(parser);
    if (simulator.port > 0 && simulator.port <= 65535)
    {
        discovery.count++;
    }
}

static i32 compare_simulators (const CTL_Simulator* a, const CTL_Simulator* b)
{
    return a->pid < b->pid ? -1 : a->pid > b->pid ? 1 : 0;
}

static void discover (CTL_Discovery& discovery)
{
    discovery = {};
    char runtime[OS_MAX_PATH];
    if (!os_runtime_dir(runtime, sizeof(runtime)))
    {
        return;
    }
    cstr_format(discovery.dir, sizeof(discovery.dir), "%s/puppetxr", runtime);
    os_list_directory(discovery.dir, discovery_entry, &discovery);
    quicksort(discovery.simulators, discovery.count, compare_simulators);
}

static b8 parse_u32 (const char* text, u32& out_value)
{
    if (!text || !text[0])
    {
        return false;
    }
    u64 value = 0;
    for (const char* c = text; *c; c++)
    {
        if (*c < '0' || *c > '9' || value > 0xFFFFFFFFull)
        {
            return false;
        }
        value = value * 10 + (u64)(*c - '0');
    }
    out_value = (u32)value;
    return value <= 0xFFFFFFFFull;
}

static b8 parse_i32 (const char* text, i32& out_value)
{
    if (!text || !text[0])
    {
        return false;
    }
    const b8    negative = text[0] == '-';
    const char* start    = negative || text[0] == '+' ? text + 1 : text;
    if (!start[0])
    {
        return false;
    }
    const u64 limit = negative ? 0x80000000ull : 0x7FFFFFFFull;
    u64       value = 0;
    for (const char* c = start; *c; c++)
    {
        if (*c < '0' || *c > '9')
        {
            return false;
        }
        value = value * 10 + (u64)(*c - '0');
        if (value > limit)
        {
            return false;
        }
    }
    out_value = negative ? (i32)(0ull - value) : (i32)value;
    return true;
}

// "host:port" connects directly, a number picks a pid, anything else an app name
static b8 resolve_target (const char* target, CTL_Simulator& out_simulator, b8 report)
{
    const char* colon = target ? cstr_find(target, ":") : nullptr;
    if (colon)
    {
        out_simulator = {};
        const usize host = (usize)(colon - target);
        if (host == 0 || host >= sizeof(out_simulator.address) || !parse_u32(colon + 1, out_simulator.port) || out_simulator.port > 65535)
        {
            if (report)
            {
                os_print_error("puppetxrctl: target %s is not host:port\n", target);
            }
            return false;
        }
        memory_copy(out_simulator.address, target, host);
        out_simulator.address[host] = 0;
        return true;
    }

    CTL_Discovery discovery = {};
    discover(discovery);
    u32 pid      = 0;
    u32 matches  = 0;
    const b8 by_pid = target && parse_u32(target, pid);
    for (u32 i = 0; i < discovery.count; i++)
    {
        const CTL_Simulator& simulator = discovery.simulators[i];
        if (!target || (by_pid && simulator.pid == pid) || (!by_pid && cstr_equal(simulator.app, target)))
        {
            out_simulator = simulator;
            matches++;
        }
    }
    if (matches == 1)
    {
        return true;
    }
    if (!report)
    {
        return false;
    }
    if (matches == 0)
    {
        os_print_error(discovery.count == 0 ? "puppetxrctl: no simulator is listening; start the app with PUPPETXR_CONTROL=1\n" : "puppetxrctl: no simulator matches %s; see puppetxrctl list\n", target ? target : "");
        return false;
    }
    os_print_error("puppetxrctl: %u simulators match, pick one with --target:\n", matches);
    for (u32 i = 0; i < discovery.count; i++)
    {
        os_print_error("  %u  %s\n", discovery.simulators[i].pid, discovery.simulators[i].app);
    }
    return false;
}

static void close_connection (CTL_Connection& connection)
{
    os_socket_close(connection.socket);
    connection.socket = nullptr;
    connection.buffer.clear();
}

static b8 send_all (const CTL_Connection& connection, const char* data, usize size, u32 timeout_ms)
{
    const u64 deadline = os_monotonic_ns() + (u64)timeout_ms * 1000000ull;
    while (size > 0)
    {
        usize                 sent   = 0;
        const OS_SocketResult result = os_socket_send(connection.socket, data, size, sent);
        if (result == OS_SocketResult::Closed)
        {
            return false;
        }
        if (result == OS_SocketResult::WouldBlock)
        {
            const u64 now = os_monotonic_ns();
            if (now >= deadline || !os_socket_wait(connection.socket, (u32)((deadline - now) / 1000000ull) + 1, true))
            {
                return false;
            }
        }
        data += sent;
        size -= sent;
    }
    return true;
}

// The next reply line, null-terminated in out_reply
static CTL_ReceiveStatus receive_line (CTL_Connection& connection, u32 timeout_ms, Array<char>& out_reply)
{
    const u64 deadline = os_monotonic_ns() + (u64)timeout_ms * 1000000ull;
    out_reply.clear();
    while (true)
    {
        for (usize i = 0; i < connection.buffer.length; i++)
        {
            if (connection.buffer[i] == '\n')
            {
                out_reply.add(connection.buffer.data, i);
                out_reply.add(0);
                connection.buffer.remove(0, i + 1);
                return CTL_ReceiveStatus::Ok;
            }
        }
        if (connection.buffer.length >= CTL_MAX_REPLY)
        {
            return CTL_ReceiveStatus::TooLarge;
        }
        const u64 now = os_monotonic_ns();
        if (now >= deadline || !os_socket_wait(connection.socket, (u32)((deadline - now) / 1000000ull) + 1))
        {
            return CTL_ReceiveStatus::Timeout;
        }
        char                  chunk[8192];
        const usize           room     = CTL_MAX_REPLY - connection.buffer.length;
        const usize           want     = room < sizeof(chunk) ? room : sizeof(chunk);
        usize                 received = 0;
        const OS_SocketResult result   = os_socket_receive(connection.socket, chunk, want, received);
        if (result == OS_SocketResult::Closed)
        {
            return CTL_ReceiveStatus::Closed;
        }
        if (result == OS_SocketResult::Ok && received > 0)
        {
            connection.buffer.add(chunk, received);
        }
    }
}

static b8 request (CTL_Connection& connection, const char* line, u32 timeout_ms, Array<char>& out_reply)
{
    if (!send_all(connection, line, cstr_length(line), timeout_ms) || !send_all(connection, "\n", 1, timeout_ms))
    {
        os_print_error("puppetxrctl: the connection to the simulator was lost\n");
        return false;
    }
    const CTL_ReceiveStatus status = receive_line(connection, timeout_ms, out_reply);
    if (status == CTL_ReceiveStatus::Ok)
    {
        return true;
    }
    if (status == CTL_ReceiveStatus::Closed)
    {
        os_print_error("puppetxrctl: the connection to the simulator was lost\n");
    }
    else if (status == CTL_ReceiveStatus::TooLarge)
    {
        os_print_error("puppetxrctl: reply exceeded %u bytes\n", (u32)CTL_MAX_REPLY);
    }
    else
    {
        os_print_error("puppetxrctl: no reply within %u ms; the app may not be running frames\n", timeout_ms);
    }
    return false;
}

static b8 reply_ok (const char* reply)
{
    JsonParser* parser = json_parse_from_string(reply);
    b8          ok     = false;
    if (parser)
    {
        json_find_bool(json_get_root(parser), "ok", ok);
        json_release(parser);
    }
    return ok;
}

static b8 connect (const CTL_Simulator& simulator, u32 timeout_ms, CTL_Connection& out_connection)
{
    close_connection(out_connection);
    out_connection.next_id = 0;
    out_connection.socket  = os_socket_connect(simulator.address, (u16)simulator.port, timeout_ms);
    if (!out_connection.socket)
    {
        os_print_error("puppetxrctl: cannot connect to %s:%u\n", simulator.address, simulator.port);
        return false;
    }
    char version[32];
    version_string(version, sizeof(version));
    char hello[128];
    cstr_format(hello, sizeof(hello), "{\"id\":0,\"cmd\":\"hello\",\"version\":\"%s\"}", version);
    Array<char> reply = {};
    defer { reply.release(); };
    if (!request(out_connection, hello, timeout_ms, reply))
    {
        close_connection(out_connection);
        return false;
    }
    if (!reply_ok(reply.data))
    {
        JsonParser* parser       = json_parse_from_string(reply.data);
        char        message[256] = {};
        if (parser)
        {
            json_find_string(json_get_root(parser), "message", message, nullptr, sizeof(message));
            json_release(parser);
        }
        os_print_error("puppetxrctl: %s\n", message[0] ? message : reply.data);
        close_connection(out_connection);
        return false;
    }
    out_connection.next_id = 1;
    return true;
}

static void append (char* out, usize size, const char* fmt, ...) PRINTF_LIKE(3, 4);
static void append (char* out, usize size, const char* fmt, ...)
{
    const usize length = cstr_length(out);
    va_list     args   = {};
    va_start(args, fmt);
    cstr_format_v(out + length, size - length, fmt, args);
    va_end(args);
}

static void append_json_string (char* out, usize size, const char* value)
{
    append(out, size, "\"");
    for (const char* c = value; *c; c++)
    {
        if (*c == '"' || *c == '\\')
        {
            append(out, size, "\\%c", *c);
        }
        else if (*c == '\n')
        {
            append(out, size, "\\n");
        }
        else if (*c == '\r')
        {
            append(out, size, "\\r");
        }
        else if (*c == '\t')
        {
            append(out, size, "\\t");
        }
        else if ((u8)*c < 0x20)
        {
            append(out, size, "\\u%04x", (u32)(u8)*c);
        }
        else
        {
            append(out, size, "%c", *c);
        }
    }
    append(out, size, "\"");
}

static void append_string (char* out, usize size, const char* key, const char* value)
{
    append(out, size, ",\"%s\":", key);
    append_json_string(out, size, value);
}

// Text for the virtual keyboard: the escapes \n (enter), \b (backspace) and \\ pass on as such
static void append_typed (char* out, usize size, u32 count, const char* const* words)
{
    append(out, size, ",\"text\":\"");
    for (u32 w = 0; w < count; w++)
    {
        if (w > 0)
        {
            append(out, size, " ");
        }
        for (const char* c = words[w]; *c; c++)
        {
            if (*c == '\\' && (c[1] == 'n' || c[1] == 'b' || c[1] == '\\'))
            {
                append(out, size, "\\%c", c[1]);
                c++;
            }
            else if (*c == '"' || *c == '\\')
            {
                append(out, size, "\\%c", *c);
            }
            else if (*c == '\n' || *c == '\b')
            {
                append(out, size, "\\%c", *c == '\n' ? 'n' : 'b');
            }
            else if ((u8)*c >= 0x20)
            {
                append(out, size, "%c", *c);
            }
        }
    }
    append(out, size, "\"");
}

// Paths are read and written by the simulator, which may run in another directory
static void append_path (char* out, usize size, const char* key, const char* path)
{
    char absolute[OS_MAX_PATH] = {};
    if (os_path_is_absolute(path) || !os_current_directory(absolute, sizeof(absolute)))
    {
        cstr_copy(absolute, sizeof(absolute), path);
    }
    else
    {
        const usize length    = cstr_length(absolute);
        const b8    separated = length > 0 && (absolute[length - 1] == '/' || absolute[length - 1] == '\\');
        cstr_format(absolute + length, sizeof(absolute) - length, "%s%s", separated ? "" : "/", path);
    }
    append_string(out, size, key, absolute);
}

static b8 parse_float (const char* text, f32& out_value)
{
    char* end = nullptr;
    out_value = text ? strtof(text, &end) : 0.0f;
    return text && end && end != text && *end == 0;
}

static b8 parse_switch (const char* text, b8& out_on)
{
    out_on = cstr_equal(text, "on") || cstr_equal(text, "1") || cstr_equal(text, "true");
    return out_on || cstr_equal(text, "off") || cstr_equal(text, "0") || cstr_equal(text, "false");
}

// A model name from a file name: its base name without a .glb or .gltf extension, lowercase,
// anything outside [a-z0-9_-] as _, so chair.v1.glb and chair.v2.glb stay two models
static void model_name_of (const char* path, char* out, usize size)
{
    const char* base = path;
    for (const char* c = path; *c; c++)
    {
        base = *c == '/' || *c == '\\' ? c + 1 : base;
    }
    const char* end = base + cstr_length(base);
    const usize length = (usize)(end - base);
    if (length > 4 && (cstr_equal(end - 4, ".glb") || cstr_equal(end - 4, ".GLB")))
    {
        end -= 4;
    }
    else if (length > 5 && (cstr_equal(end - 5, ".gltf") || cstr_equal(end - 5, ".GLTF")))
    {
        end -= 5;
    }
    usize n = 0;
    for (const char* c = base; c < end && n + 1 < size; c++)
    {
        const char lower = *c >= 'A' && *c <= 'Z' ? (char)(*c - 'A' + 'a') : *c;
        out[n++]         = (lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9') || lower == '-' ? lower : '_';
    }
    out[n] = 0;
}

// Position and an optional orientation: x y z [qx qy qz qw]
static b8 append_prop_pose (u32 count, const char* const* words, char* out, usize size)
{
    f32 values[7] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
    if (count != 3 && count != 7)
    {
        return false;
    }
    for (u32 i = 0; i < count; i++)
    {
        if (!parse_float(words[i], values[i]))
        {
            return false;
        }
    }
    append(out, size, ",\"position\":[%.9g,%.9g,%.9g]", (f64)values[0], (f64)values[1], (f64)values[2]);
    if (count == 7)
    {
        append(out, size, ",\"orientation\":[%.9g,%.9g,%.9g,%.9g]", (f64)values[3], (f64)values[4], (f64)values[5], (f64)values[6]);
    }
    return true;
}

// prop add|move|motion|size|text|remove ...; the words after "prop"
static b8 build_prop_request (u32 count, const char* const* words, char* out, usize size)
{
    const char* verb = words[0];
    f32         a    = 0.0f;
    f32         b    = 0.0f;
    if (cstr_equal(verb, "add") && count >= 2 && cstr_equal(words[1], "qr"))
    {
        append(out, size, ",\"cmd\":\"add_prop\",\"kind\":\"qr\"");
        if (count < 3)
        {
            return false;
        }
        append_string(out, size, "text", words[2]);
        return append_prop_pose(count - 3, words + 3, out, size);
    }
    if (cstr_equal(verb, "add") && count >= 3 && cstr_equal(words[1], "mesh"))
    {
        append(out, size, ",\"cmd\":\"add_prop\",\"kind\":\"mesh\"");
        append_string(out, size, "model", words[2]);
        return append_prop_pose(count - 3, words + 3, out, size);
    }
    if (cstr_equal(verb, "add") && count >= 2 && cstr_equal(words[1], "keyboard"))
    {
        append(out, size, ",\"cmd\":\"add_prop\",\"kind\":\"keyboard\"");
        return append_prop_pose(count - 2, words + 2, out, size);
    }
    if (count < 2)
    {
        return false;
    }
    u32 id = 0;
    if (!parse_u32(words[1], id))
    {
        return false;
    }
    append(out, size, ",\"cmd\":\"%s\",\"prop\":%u", cstr_equal(verb, "remove") ? "remove_prop" : "update_prop", id);
    if (cstr_equal(verb, "remove"))
    {
        return count == 2;
    }
    if (cstr_equal(verb, "move"))
    {
        return append_prop_pose(count - 2, words + 2, out, size);
    }
    if (cstr_equal(verb, "size") && count == 3 && parse_float(words[2], a))
    {
        append(out, size, ",\"size\":%.9g", (f64)a);
        return true;
    }
    if (cstr_equal(verb, "text") && count == 3)
    {
        append_string(out, size, "text", words[2]);
        return true;
    }
    if (cstr_equal(verb, "scale") && count == 3 && parse_float(words[2], a))
    {
        append(out, size, ",\"scale\":%.9g", (f64)a);
        return true;
    }
    if (cstr_equal(verb, "model") && count == 3)
    {
        append_string(out, size, "model", words[2]);
        return true;
    }
    if (cstr_equal(verb, "motion") && count == 3 && cstr_equal(words[2], "still"))
    {
        append(out, size, ",\"motion\":\"still\"");
        return true;
    }
    if (cstr_equal(verb, "motion") && count == 5 && cstr_equal(words[2], "circle") && parse_float(words[3], a) && parse_float(words[4], b))
    {
        append(out, size, ",\"motion\":\"circle\",\"radius\":%.9g,\"speed\":%.9g", (f64)a, (f64)b);
        return true;
    }
    f32 target[3] = {};
    if (cstr_equal(verb, "motion") && count == 7 && cstr_equal(words[2], "linear") && parse_float(words[3], target[0]) && parse_float(words[4], target[1]) && parse_float(words[5], target[2]) && parse_float(words[6], b))
    {
        append(out, size, ",\"motion\":\"linear\",\"target\":[%.9g,%.9g,%.9g],\"speed\":%.9g", (f64)target[0], (f64)target[1], (f64)target[2], (f64)b);
        return true;
    }
    return false;
}

// Turns command words into one request; false for a usage error
// A joint, limb or pose name as the body JSON takes it; the simulator rejects unknown ones
static b8 body_name (const char* text)
{
    if (!text || !text[0])
    {
        return false;
    }
    for (const char* c = text; *c; c++)
    {
        if (!((*c >= 'a' && *c <= 'z') || *c == '_'))
        {
            return false;
        }
    }
    return true;
}

// The file's JSON on one line: the protocol is a line per request, and JSON strings hold no newlines
static b8 append_body_file (char* out, usize size, const char* path)
{
    u8*   data   = nullptr;
    usize length = 0;
    if (!os_read_file(path, &data, &length))
    {
        os_print_error("puppetxrctl: cannot read %s\n", path);
        return false;
    }
    defer { os_memory_release(data); };
    const usize used = cstr_length(out);
    if (used + length + 2 >= size)
    {
        os_print_error("puppetxrctl: %s is too large\n", path);
        return false;
    }
    for (usize i = 0; i < length; i++)
    {
        const char c       = (char)data[i];
        out[used + i]      = c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
    }
    out[used + length] = 0;
    return true;
}

// body [get | reset | set <json> | save <file> | load <file> | height <m> | pose <name> |
// bone <joint> <scale> | joint <joint> rot <x y z w> | joint <joint> tracked on|off |
// joint <joint> confidence <c> | arm|leg left|right follow|posed]
static CTL_Number number (f32 value)
{
    CTL_Number out = {};
    json_format_f32(out.text, sizeof(out.text), value);
    return out;
}

// drift | drift reset | drift <x y z> [yaw] | drift rate <x y z> [yaw per second]; all the words
static b8 build_drift_request (u32 count, const char* const* words, char* out, usize size)
{
    if (count == 1)
    {
        append(out, size, ",\"cmd\":\"get_tracking_drift\"");
        return true;
    }
    if (count == 2 && cstr_equal(words[1], "reset"))
    {
        append(out, size, ",\"cmd\":\"reset_tracking_drift\"");
        return true;
    }
    const b8  rate      = cstr_equal(words[1], "rate");
    const u32 first     = rate ? 2 : 1;
    const u32 given     = count - first;
    f32       values[4] = {};
    if (given != 3 && given != 4)
    {
        return false;
    }
    for (u32 i = 0; i < given; i++)
    {
        if (!parse_float(words[first + i], values[i]))
        {
            return false;
        }
    }
    append(out, size, rate ? ",\"cmd\":\"set_tracking_drift_rate\",\"velocity\":[%.9g,%.9g,%.9g],\"yaw_rate\":%.9g" : ",\"cmd\":\"set_tracking_drift\",\"position\":[%.9g,%.9g,%.9g],\"yaw_degrees\":%.9g", (f64)values[0], (f64)values[1], (f64)values[2], (f64)values[3]);
    return true;
}

// A param value of `gesture play`: a number, x,y,z as a point, else an expression
static void append_gesture_param (char* out, usize size, const char* key, const char* value)
{
    f32         number       = 0.0f;
    f32         xyz[3]       = {};
    char        parts[3][64] = {};
    u32         n            = 0;
    b8          extra        = false;
    const char* at           = value;
    while (n < 3)
    {
        const char* comma = at;
        while (*comma && *comma != ',')
        {
            comma++;
        }
        const usize length = (usize)(comma - at);
        if (length == 0 || length >= sizeof(parts[0]))
        {
            break;
        }
        memory_copy(parts[n], at, length);
        n++;
        if (!*comma)
        {
            break;
        }
        extra = n == 3;
        at    = comma + 1;
    }
    append_json_string(out, size, key);
    append(out, size, ":");
    if (parse_float(value, number))
    {
        append(out, size, "%.9g", (f64)number);
    }
    else if (n == 3 && !extra && parse_float(parts[0], xyz[0]) && parse_float(parts[1], xyz[1]) && parse_float(parts[2], xyz[2]))
    {
        append(out, size, "[%.9g,%.9g,%.9g]", (f64)xyz[0], (f64)xyz[1], (f64)xyz[2]);
    }
    else
    {
        append_json_string(out, size, value);
    }
}

// gesture list | show <name> | check <file> | load <file|dir> | play <name|file.json> [left|right]
// [k=v ...] | wait <id> | events <id> | stop (docs/control-cli.md)
static b8 build_gesture_request (u32 count, const char* const* words, char* out, usize size, u32& inout_timeout_ms)
{
    const char* verb = count >= 2 ? words[1] : "";
    u32         id   = 0;
    if (cstr_equal(verb, "list") && count == 2)
    {
        append(out, size, ",\"cmd\":\"list_gestures\"");
    }
    else if (cstr_equal(verb, "show") && count == 3)
    {
        append(out, size, ",\"cmd\":\"get_gesture\"");
        append_string(out, size, "name", words[2]);
    }
    else if (cstr_equal(verb, "check") && count == 3)
    {
        append(out, size, ",\"cmd\":\"check_gesture\",\"gesture\":");
        return append_body_file(out, size, words[2]);
    }
    else if (cstr_equal(verb, "load") && count == 3)
    {
        append(out, size, ",\"cmd\":\"load_gesture\"");
        append_path(out, size, "path", words[2]);
    }
    else if (cstr_equal(verb, "play") && count >= 3)
    {
        append(out, size, ",\"cmd\":\"play_gesture\"");
        u32 next = 3;
        if (next < count && (cstr_equal(words[next], "left") || cstr_equal(words[next], "right")))
        {
            append_string(out, size, "hand", words[next++]);
        }
        const usize length = cstr_length(words[2]);
        if (length > 5 && cstr_equal(words[2] + length - 5, ".json"))
        {
            append(out, size, ",\"gesture\":");
            if (!append_body_file(out, size, words[2]))
            {
                return false;
            }
        }
        else
        {
            append_string(out, size, "name", words[2]);
        }
        if (next < count)
        {
            append(out, size, ",\"params\":{");
            for (u32 i = next; i < count; i++)
            {
                const char* equals = words[i];
                while (*equals && *equals != '=')
                {
                    equals++;
                }
                char key[64] = {};
                if (!*equals || equals == words[i] || (usize)(equals - words[i]) >= sizeof(key))
                {
                    os_print_error("puppetxrctl: a param is name=value, not %s\n", words[i]);
                    return false;
                }
                memory_copy(key, words[i], (usize)(equals - words[i]));
                append(out, size, i > next ? "," : "");
                append_gesture_param(out, size, key, equals + 1);
            }
            append(out, size, "}");
        }
    }
    else if ((cstr_equal(verb, "wait") || cstr_equal(verb, "events")) && count == 3 && parse_u32(words[2], id))
    {
        append(out, size, ",\"cmd\":\"%s\",\"play\":%u", cstr_equal(verb, "wait") ? "wait_gesture" : "get_gesture_state", id);
        // A gesture lasts up to 600 s
        inout_timeout_ms = cstr_equal(verb, "wait") && inout_timeout_ms < 660000u ? 660000u : inout_timeout_ms;
    }
    else if (cstr_equal(verb, "stop") && count == 2)
    {
        append(out, size, ",\"cmd\":\"stop_gesture\"");
    }
    else
    {
        return false;
    }
    return true;
}

static b8 build_body_request (u32 count, const char* const* words, char* out, usize size)
{
    const char* verb = count >= 2 ? words[1] : "";
    f32         values[4] = {};
    b8          on        = false;
    if (count == 1)
    {
        append(out, size, ",\"cmd\":\"get_body_joints\"");
    }
    else if ((cstr_equal(verb, "get") || cstr_equal(verb, "save")) && count == (cstr_equal(verb, "get") ? 2u : 3u))
    {
        append(out, size, ",\"cmd\":\"get_body\"");
    }
    else if (cstr_equal(verb, "reset") && count == 2)
    {
        append(out, size, ",\"cmd\":\"reset_body\"");
    }
    else if (cstr_equal(verb, "load") && count == 3)
    {
        append(out, size, ",\"cmd\":\"set_body\",\"replace\":true,\"body\":");
        if (!append_body_file(out, size, words[2]))
        {
            return false;
        }
    }
    else if (cstr_equal(verb, "set") && count == 3)
    {
        append(out, size, ",\"cmd\":\"set_body\",\"body\":%s", words[2]);
    }
    else if (cstr_equal(verb, "height") && count == 3 && parse_float(words[2], values[0]))
    {
        append(out, size, ",\"cmd\":\"set_body\",\"body\":{\"height\":%s}", number(values[0]).text);
    }
    else if (cstr_equal(verb, "pose") && count == 3 && body_name(words[2]))
    {
        append(out, size, ",\"cmd\":\"set_body\",\"body\":{\"pose\":\"%s\"}", words[2]);
    }
    else if (cstr_equal(verb, "bone") && count == 4 && body_name(words[2]) && parse_float(words[3], values[0]))
    {
        append(out, size, ",\"cmd\":\"set_body\",\"body\":{\"bones\":{\"%s\":%s}}", words[2], number(values[0]).text);
    }
    else if (cstr_equal(verb, "joint") && count == 8 && body_name(words[2]) && cstr_equal(words[3], "rot") && parse_float(words[4], values[0]) && parse_float(words[5], values[1]) && parse_float(words[6], values[2]) && parse_float(words[7], values[3]))
    {
        append(out, size, ",\"cmd\":\"set_body\",\"body\":{\"joints\":{\"%s\":{\"rotation\":[%s,%s,%s,%s]}}}", words[2], number(values[0]).text, number(values[1]).text, number(values[2]).text, number(values[3]).text);
    }
    else if (cstr_equal(verb, "joint") && count == 5 && body_name(words[2]) && cstr_equal(words[3], "tracked") && parse_switch(words[4], on))
    {
        append(out, size, ",\"cmd\":\"set_body\",\"body\":{\"joints\":{\"%s\":{\"tracked\":%s}}}", words[2], on ? "true" : "false");
    }
    else if (cstr_equal(verb, "joint") && count == 5 && body_name(words[2]) && cstr_equal(words[3], "confidence") && parse_float(words[4], values[0]))
    {
        append(out, size, ",\"cmd\":\"set_body\",\"body\":{\"joints\":{\"%s\":{\"confidence\":%s}}}", words[2], number(values[0]).text);
    }
    else if ((cstr_equal(verb, "arm") || cstr_equal(verb, "leg")) && count == 4 && (cstr_equal(words[2], "left") || cstr_equal(words[2], "right")) && (cstr_equal(words[3], "follow") || cstr_equal(words[3], "posed")))
    {
        append(out, size, ",\"cmd\":\"set_body\",\"body\":{\"limbs\":{\"%s_%s\":\"%s\"}}", words[2], verb, words[3]);
    }
    else
    {
        return false;
    }
    return true;
}

// face [get | reset | set <json> | save <file> | load <file> | preset <name> | weight <name> <w> |
// viseme <name> <w> | blink on|off | gaze <yaw> <pitch> | look <x y z> | look ahead]
static b8 build_face_request (u32 count, const char* const* words, char* out, usize size)
{
    const char* verb      = count >= 2 ? words[1] : "";
    f32         values[3] = {};
    b8          on        = false;
    if (count == 1)
    {
        append(out, size, ",\"cmd\":\"get_face_frame\"");
    }
    else if ((cstr_equal(verb, "get") && count == 2) || (cstr_equal(verb, "save") && count == 3))
    {
        append(out, size, ",\"cmd\":\"get_face\"");
    }
    else if (cstr_equal(verb, "reset") && count == 2)
    {
        append(out, size, ",\"cmd\":\"reset_face\"");
    }
    else if (cstr_equal(verb, "load") && count == 3)
    {
        append(out, size, ",\"cmd\":\"set_face\",\"replace\":true,\"face\":");
        if (!append_body_file(out, size, words[2]))
        {
            return false;
        }
    }
    else if (cstr_equal(verb, "set") && count == 3)
    {
        append(out, size, ",\"cmd\":\"set_face\",\"face\":%s", words[2]);
    }
    else if (cstr_equal(verb, "preset") && count == 3 && body_name(words[2]))
    {
        append(out, size, ",\"cmd\":\"set_face\",\"face\":{\"preset\":\"%s\"}", words[2]);
    }
    else if ((cstr_equal(verb, "weight") || cstr_equal(verb, "viseme")) && count == 4 && body_name(words[2]) && parse_float(words[3], values[0]))
    {
        append(out, size, ",\"cmd\":\"set_face\",\"face\":{\"%ss\":{\"%s\":%s}}", verb, words[2], number(values[0]).text);
    }
    else if (cstr_equal(verb, "blink") && count == 3 && parse_switch(words[2], on))
    {
        append(out, size, ",\"cmd\":\"set_face\",\"face\":{\"blink\":%s}", on ? "true" : "false");
    }
    else if (cstr_equal(verb, "gaze") && count == 4 && parse_float(words[2], values[0]) && parse_float(words[3], values[1]))
    {
        append(out, size, ",\"cmd\":\"set_face\",\"face\":{\"gaze\":[%s,%s],\"look_at\":null}", number(values[0]).text, number(values[1]).text);
    }
    else if (cstr_equal(verb, "look") && count == 3 && cstr_equal(words[2], "ahead"))
    {
        append(out, size, ",\"cmd\":\"set_face\",\"face\":{\"look_at\":null}");
    }
    else if (cstr_equal(verb, "look") && count == 5 && parse_float(words[2], values[0]) && parse_float(words[3], values[1]) && parse_float(words[4], values[2]))
    {
        append(out, size, ",\"cmd\":\"set_face\",\"face\":{\"look_at\":[%s,%s,%s]}", number(values[0]).text, number(values[1]).text, number(values[2]).text);
    }
    else
    {
        return false;
    }
    return true;
}

// body save, face save: the reply's object of that key into the file
static b8 save_body (const char* reply, const char* key, const char* path)
{
    JsonParser* parser = json_parse_from_string(reply);
    if (!parser)
    {
        return false;
    }
    defer { json_release(parser); };
    const char* text   = nullptr;
    usize       length = 0;
    if (!json_raw(json_find(json_get_root(parser), key), text, length))
    {
        return false;
    }
    Array<char> line = {};
    defer { line.release(); };
    line.reserve(length + 1);
    line.add(text, length);
    line.add('\n');
    if (!os_write_file(path, line.data, line.length))
    {
        os_print_error("puppetxrctl: cannot write %s\n", path);
        return false;
    }
    return true;
}

static b8 build_request (u32 count, const char* const* words, i32 id, char* out, usize size, u32& inout_timeout_ms)
{
    if (count == 0)
    {
        return false;
    }
    const char* command = words[0];
    out[0]              = 0;
    append(out, size, "{\"id\":%d", id);
    b8 on = false;

    if (cstr_equal(command, "status") && count == 1)
    {
        append(out, size, ",\"cmd\":\"status\"");
    }
    else if (cstr_equal(command, "pose") && (count == 2 || count == 5 || count == 9))
    {
        append(out, size, ",\"cmd\":\"%s\"", count == 2 ? "get_pose" : "set_pose");
        append_string(out, size, "device", words[1]);
        f32 values[7] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
        for (u32 i = 2; i < count; i++)
        {
            if (!parse_float(words[i], values[i - 2]))
            {
                return false;
            }
        }
        if (count > 2)
        {
            append(out, size, ",\"position\":[%.9g,%.9g,%.9g],\"orientation\":[%.9g,%.9g,%.9g,%.9g]", (f64)values[0], (f64)values[1], (f64)values[2], (f64)values[3], (f64)values[4], (f64)values[5], (f64)values[6]);
        }
    }
    else if (cstr_equal(command, "hand") && (count == 2 || count == 3))
    {
        append(out, size, ",\"cmd\":\"%s\"", count == 2 ? "get_hand_source" : "set_hand_source");
        append_string(out, size, "device", words[1]);
        if (count == 3)
        {
            append_string(out, size, "source", words[2]);
        }
    }
    else if (cstr_equal(command, "vkb") && count == 1)
    {
        append(out, size, ",\"cmd\":\"get_virtual_keyboard\"");
    }
    else if (cstr_equal(command, "vkb") && count == 3 && cstr_equal(words[1], "key"))
    {
        append(out, size, ",\"cmd\":\"get_virtual_keyboard_key\"");
        append_string(out, size, "key", words[2]);
    }
    else if (cstr_equal(command, "vkb") && count >= 3 && cstr_equal(words[1], "type"))
    {
        append(out, size, ",\"cmd\":\"type_text\"");
        append_typed(out, size, count - 2, words + 2);
    }
    else if (cstr_equal(command, "models") && count == 1)
    {
        append(out, size, ",\"cmd\":\"get_models\"");
    }
    else if (cstr_equal(command, "model") && (count == 3 || count == 4) && cstr_equal(words[1], "load"))
    {
        char name[64] = {};
        if (count == 4)
        {
            cstr_copy(name, sizeof(name), words[3]);
        }
        else
        {
            model_name_of(words[2], name, sizeof(name));
        }
        append(out, size, ",\"cmd\":\"load_model\"");
        append_string(out, size, "name", name);
        append_path(out, size, "path", words[2]);
    }
    else if (cstr_equal(command, "props") && count == 1)
    {
        append(out, size, ",\"cmd\":\"get_props\"");
    }
    else if (cstr_equal(command, "prop") && count >= 2)
    {
        if (!build_prop_request(count - 1, words + 1, out, size))
        {
            return false;
        }
    }
    else if (cstr_equal(command, "haptic") && (count == 2 || count == 3))
    {
        append(out, size, ",\"cmd\":\"get_haptic\"");
        append_string(out, size, "device", words[1]);
        if (count == 3)
        {
            append_string(out, size, "output", words[2]);
        }
    }
    else if (cstr_equal(command, "active") && count == 3 && parse_switch(words[2], on))
    {
        append(out, size, ",\"cmd\":\"set_active\"");
        append_string(out, size, "device", words[1]);
        append(out, size, ",\"active\":%s", on ? "true" : "false");
    }
    else if (cstr_equal(command, "input") && count >= 3 && count <= 5)
    {
        append(out, size, ",\"cmd\":\"%s\"", count == 3 ? "get_input" : "set_input");
        append_string(out, size, "device", words[1]);
        append_string(out, size, "input", words[2]);
        f32 x = 0.0f;
        f32 y = 0.0f;
        if (count == 4 && parse_switch(words[3], on))
        {
            append(out, size, ",\"value\":%s", on ? "true" : "false");
        }
        else if (count >= 4)
        {
            if (!parse_float(words[3], x) || (count == 5 && !parse_float(words[4], y)))
            {
                return false;
            }
            append(out, size, ",\"value\":[%.9g,%.9g]", (f64)x, (f64)y);
        }
    }
    else if ((cstr_equal(command, "controls") || cstr_equal(command, "fixed-step")) && count == 2 && parse_switch(words[1], on))
    {
        append(out, size, ",\"cmd\":\"%s\",\"enabled\":%s", cstr_equal(command, "controls") ? "set_controls" : "set_fixed_step", on ? "true" : "false");
    }
    else if (cstr_equal(command, "focus") && count == 2 && parse_switch(words[1], on))
    {
        append(out, size, ",\"cmd\":\"set_focus\",\"focused\":%s", on ? "true" : "false");
    }
    else if (cstr_equal(command, "presence") && count == 2 && parse_switch(words[1], on))
    {
        append(out, size, ",\"cmd\":\"set_user_present\",\"present\":%s", on ? "true" : "false");
    }
    else if ((cstr_equal(command, "pause") || cstr_equal(command, "resume")) && count == 1)
    {
        append(out, size, ",\"cmd\":\"%s\"", command);
    }
    else if (cstr_equal(command, "step") && count == 2)
    {
        u32 frames = 0;
        if (!parse_u32(words[1], frames) || frames == 0)
        {
            return false;
        }
        append(out, size, ",\"cmd\":\"step\",\"frames\":%u", frames);
        inout_timeout_ms = inout_timeout_ms > 60000u ? inout_timeout_ms : 60000u;
    }
    else if (cstr_equal(command, "recenter") && count == 1)
    {
        append(out, size, ",\"cmd\":\"recenter\"");
    }
    else if (cstr_equal(command, "profiler") && count == 3 && cstr_equal(words[1], "start"))
    {
        append(out, size, ",\"cmd\":\"profiler_start\"");
        append_string(out, size, "path", words[2]);
    }
    else if (cstr_equal(command, "profiler") && count == 2 && cstr_equal(words[1], "stop"))
    {
        append(out, size, ",\"cmd\":\"profiler_stop\"");
    }
    else if (cstr_equal(command, "gesture"))
    {
        if (!build_gesture_request(count, words, out, size, inout_timeout_ms))
        {
            return false;
        }
    }
    else if (cstr_equal(command, "body"))
    {
        if (!build_body_request(count, words, out, size))
        {
            return false;
        }
    }
    else if (cstr_equal(command, "face"))
    {
        if (!build_face_request(count, words, out, size))
        {
            return false;
        }
    }
    else if (cstr_equal(command, "profile") && count <= 2)
    {
        append(out, size, ",\"cmd\":\"%s\"", count == 1 ? "get_profile" : "set_profile");
        if (count == 2)
        {
            append_string(out, size, "profile", words[1]);
        }
    }
    else if (cstr_equal(command, "mode") && count <= 2)
    {
        append(out, size, ",\"cmd\":\"%s\"", count == 1 ? "get_control_mode" : "set_control_mode");
        if (count == 2)
        {
            append_string(out, size, "mode", words[1]);
        }
    }
    else if (cstr_equal(command, "reset") && (count == 1 || (count == 2 && cstr_equal(words[1], "hands"))))
    {
        append(out, size, ",\"cmd\":\"%s\"", count == 1 ? "reset_poses" : "reset_hands");
    }
    else if (cstr_equal(command, "point") && count >= 4 && count <= 11)
    {
        f32 u = 0.0f;
        f32 v = 0.0f;
        if (!parse_float(words[2], u) || !parse_float(words[3], v))
        {
            return false;
        }
        u32 next = 4;
        append(out, size, ",\"cmd\":\"point_hand\"");
        append_string(out, size, "device", words[1]);
        if (next < count && !cstr_equal(words[next], "grip") && !cstr_equal(words[next], "ahead") && !cstr_equal(words[next], "at"))
        {
            append_string(out, size, "eye", words[next++]);
        }
        if (next + 1 < count && cstr_equal(words[next], "grip"))
        {
            f32 pitch = 0.0f;
            if (!parse_float(words[next + 1], pitch))
            {
                return false;
            }
            append(out, size, ",\"grip_pitch\":%.9g", (f64)pitch);
            next += 2;
        }
        if (next + 1 < count && cstr_equal(words[next], "ahead"))
        {
            f32 ahead = 0.0f;
            if (!parse_float(words[next + 1], ahead))
            {
                return false;
            }
            append(out, size, ",\"ahead\":%.9g", (f64)ahead);
            next += 2;
        }
        if (next + 1 < count && cstr_equal(words[next], "at"))
        {
            f32 distance = 0.0f;
            if (!parse_float(words[next + 1], distance))
            {
                return false;
            }
            append(out, size, ",\"distance\":%.9g", (f64)distance);
            next += 2;
        }
        if (next != count)
        {
            return false;
        }
        append(out, size, ",\"u\":%.9g,\"v\":%.9g", (f64)u, (f64)v);
    }
    else if (cstr_equal(command, "key") && count == 3 && (cstr_equal(words[2], "down") || cstr_equal(words[2], "up")))
    {
        append(out, size, ",\"cmd\":\"key\"");
        append_string(out, size, "key", words[1]);
        append(out, size, ",\"down\":%s", cstr_equal(words[2], "down") ? "true" : "false");
    }
    else if (cstr_equal(command, "mouse") && count == 3)
    {
        f32 dx = 0.0f;
        f32 dy = 0.0f;
        if (!parse_float(words[1], dx) || !parse_float(words[2], dy))
        {
            return false;
        }
        append(out, size, ",\"cmd\":\"mouse\",\"delta\":[%.9g,%.9g]", (f64)dx, (f64)dy);
    }
    else if (cstr_equal(command, "lens") && count == 3 && cstr_equal(words[1], "mask") && (cstr_equal(words[2], "on") || cstr_equal(words[2], "off")))
    {
        append(out, size, ",\"cmd\":\"set_lens_mask\",\"on\":%s", cstr_equal(words[2], "on") ? "true" : "false");
    }
    else if (cstr_equal(command, "ui") && count == 2 && (cstr_equal(words[1], "show") || cstr_equal(words[1], "hide")))
    {
        append(out, size, ",\"cmd\":\"show_ui\",\"shown\":%s", cstr_equal(words[1], "show") ? "true" : "false");
    }
    else if (cstr_equal(command, "ui") && count >= 3 && (cstr_equal(words[1], "click") || cstr_equal(words[1], "find")))
    {
        // Labels have spaces: the words after "click" or "find" are one label
        char label[48] = {};
        usize used     = 0;
        for (u32 i = 2; i < count; i++)
        {
            used += cstr_format(label + used, sizeof(label) - used, "%s%s", i > 2 ? " " : "", words[i]);
            if (used >= sizeof(label))
            {
                return false;
            }
        }
        append(out, size, cstr_equal(words[1], "click") ? ",\"cmd\":\"ui_click\"" : ",\"cmd\":\"ui_find\"");
        append_string(out, size, "label", label);
    }
    else if (cstr_equal(command, "mirror") && count == 2)
    {
        append(out, size, ",\"cmd\":\"set_mirror_view\"");
        append_string(out, size, "view", words[1]);
    }
    else if (cstr_equal(command, "screenshot") && count == 2)
    {
        append(out, size, ",\"cmd\":\"screenshot\"");
        append_path(out, size, "path", words[1]);
    }
    else if (cstr_equal(command, "wait") && count == 2)
    {
        u32 frames = 0;
        if (!parse_u32(words[1], frames))
        {
            return false;
        }
        append(out, size, ",\"cmd\":\"wait_frames\",\"frames\":%u", frames);
        inout_timeout_ms = inout_timeout_ms > 60000u ? inout_timeout_ms : 60000u;
    }
    else if ((cstr_equal(command, "record") || cstr_equal(command, "replay")) && count >= 2)
    {
        if (cstr_equal(words[1], "start") && count == 3)
        {
            append(out, size, ",\"cmd\":\"%s_start\"", command);
            append_path(out, size, "path", words[2]);
        }
        else if (cstr_equal(words[1], "stop") && count == 2)
        {
            append(out, size, ",\"cmd\":\"%s_stop\"", command);
        }
        else
        {
            return false;
        }
    }
    else if (cstr_equal(command, "controller") && count <= 2)
    {
        append(out, size, ",\"cmd\":\"%s\"", count == 1 ? "get_controller" : "set_controller");
        if (count == 2)
        {
            append_string(out, size, "controller", words[1]);
        }
    }
    else if (cstr_equal(command, "room") && count <= 2)
    {
        append(out, size, ",\"cmd\":\"%s\"", count == 1 ? "get_room" : "set_room");
        if (count == 2)
        {
            append_string(out, size, "room", cstr_equal(words[1], "none") ? "" : words[1]);
        }
    }
    else if (cstr_equal(command, "anchors") && count == 1)
    {
        append(out, size, ",\"cmd\":\"get_anchors\"");
    }
    else if (cstr_equal(command, "anchors") && cstr_equal(words[1], "wipe") && (count == 2 || (count == 3 && cstr_equal(words[2], "cloud"))))
    {
        append(out, size, ",\"cmd\":\"wipe_anchors\",\"cloud\":%s", count == 3 ? "true" : "false");
    }
    else if (cstr_equal(command, "anchors") && cstr_equal(words[1], "fault") && (count == 4 || count == 5))
    {
        i32 code  = 0;
        u32 times = 1;
        if (!parse_i32(words[3], code) || (count == 5 && !parse_u32(words[4], times)))
        {
            return false;
        }
        append(out, size, ",\"cmd\":\"set_anchor_fault\"");
        append_string(out, size, "op", words[2]);
        append(out, size, ",\"result\":%d,\"count\":%u", code, times);
    }
    else if (cstr_equal(command, "frame") && (count == 4 || count == 5) && cstr_equal(words[1], "fault"))
    {
        i32 code  = 0;
        u32 times = 1;
        if (!parse_i32(words[3], code) || (count == 5 && !parse_u32(words[4], times)))
        {
            return false;
        }
        append(out, size, ",\"cmd\":\"set_frame_fault\"");
        append_string(out, size, "op", words[2]);
        append(out, size, ",\"result\":%d,\"count\":%u", code, times);
    }
    else if (cstr_equal(command, "anchors") && cstr_equal(words[1], "timing") && count == 4)
    {
        u32 latency  = 0;
        u32 localize = 0;
        if (!parse_u32(words[2], latency) || !parse_u32(words[3], localize))
        {
            return false;
        }
        append(out, size, ",\"cmd\":\"set_anchor_timing\",\"latency_frames\":%u,\"localize_frames\":%u", latency, localize);
    }
    else if (cstr_equal(command, "anchors") && cstr_equal(words[1], "lose") && count == 3)
    {
        u32 frames = 0;
        if (!parse_u32(words[2], frames))
        {
            return false;
        }
        append(out, size, ",\"cmd\":\"lose_anchor_tracking\",\"frames\":%u", frames);
    }
    else if (cstr_equal(command, "origin") && count == 1)
    {
        append(out, size, ",\"cmd\":\"get_origin_offset\"");
    }
    else if (cstr_equal(command, "drift"))
    {
        if (!build_drift_request(count, words, out, size))
        {
            return false;
        }
    }
    else if (cstr_equal(command, "exit") && count == 1)
    {
        append(out, size, ",\"cmd\":\"request_exit\"");
    }
    else
    {
        return false;
    }
    if (cstr_length(out) + 1 >= size)
    {
        os_print_error("puppetxrctl: request exceeded %u bytes\n", (u32)(size - 1));
        return false;
    }
    append(out, size, "}");
    return true;
}

static void print_reply (const char* reply, b8 json)
{
    if (json)
    {
        os_print("%s\n", reply);
        return;
    }
    JsonParser* parser = json_parse_from_string(reply);
    if (!parser)
    {
        os_print("%s\n", reply);
        return;
    }
    const JsonValue root    = json_get_root(parser);
    b8              ok      = false;
    u32             printed = 0;
    json_find_bool(root, "ok", ok);
    if (!ok)
    {
        char error[64] = {};
        char message[256] = {};
        json_find_string(root, "error", error, nullptr, sizeof(error));
        json_find_string(root, "message", message, nullptr, sizeof(message));
        os_print_error("puppetxrctl: %s (%s)\n", error, message);
    }
    for (const JsonMember member : json_members(root))
    {
        char key[64] = {};
        json_as_string(member.key, key, nullptr, sizeof(key));
        const char* text   = nullptr;
        usize       length = 0;
        if (!ok || cstr_equal(key, "id") || cstr_equal(key, "ok") || !json_raw(member.value, text, length))
        {
            continue;
        }
        os_print("%s: %.*s\n", key, (int)length, text);
        printed++;
    }
    if (ok && printed == 0)
    {
        os_print("ok\n");
    }
    json_release(parser);
}

static i32 run_list (b8 json)
{
    CTL_Discovery discovery = {};
    discover(discovery);
    if (json)
    {
        os_print("[");
        for (u32 i = 0; i < discovery.count; i++)
        {
            const CTL_Simulator& s           = discovery.simulators[i];
            char                 entry[1024] = {};
            append(entry, sizeof(entry), "%s{\"pid\":%u,\"address\":", i ? "," : "", s.pid);
            append_json_string(entry, sizeof(entry), s.address);
            append(entry, sizeof(entry), ",\"port\":%u,\"version\":", s.port);
            append_json_string(entry, sizeof(entry), s.version);
            append(entry, sizeof(entry), ",\"app\":");
            append_json_string(entry, sizeof(entry), s.app);
            append(entry, sizeof(entry), "}");
            os_print("%s", entry);
        }
        os_print("]\n");
        return CTL_EXIT_OK;
    }
    if (discovery.count == 0)
    {
        os_print("no simulator is listening; start the app with PUPPETXR_CONTROL=1\n");
        return CTL_EXIT_OK;
    }
    os_print("%-8s %-21s %-10s %s\n", "PID", "ADDRESS", "VERSION", "APP");
    for (u32 i = 0; i < discovery.count; i++)
    {
        const CTL_Simulator& s = discovery.simulators[i];
        char address[96];
        cstr_format(address, sizeof(address), "%s:%u", s.address, s.port);
        os_print("%-8u %-21s %-10s %s\n", s.pid, address, s.version, s.app);
    }
    return CTL_EXIT_OK;
}

// Words split at spaces; a line starting with { goes out as it is
// Connects once the target listens on another port than `skip_port` (0: any), for at most the
// timeout. Unreal has no simulator between its first instance and its second
static b8 connect_when_listening (const CTL_Options& options, u32 skip_port, CTL_Simulator& out_simulator, CTL_Connection& connection)
{
    const u64 deadline = os_monotonic_ns() + (u64)options.timeout_ms * 1000000ull;
    u32       pid      = 0;
    const b8  by_pid   = options.target && parse_u32(options.target, pid);
    while (os_monotonic_ns() < deadline)
    {
        // A crashed app's discovery file outlives it
        if (by_pid && !os_process_alive(pid))
        {
            os_print_error("puppetxrctl: process %u is not running\n", pid);
            return false;
        }
        CTL_Simulator next = {};
        // A server may go away between its discovery file and the hello, so a failed connect
        // waits for the next like a missing one
        if (resolve_target(options.target, next, false) && next.port != skip_port)
        {
            const i32 next_id = connection.next_id;
            if (connect(next, options.timeout_ms, connection))
            {
                connection.next_id = next_id > 0 ? next_id : connection.next_id;
                out_simulator      = next;
                return true;
            }
            skip_port = next.port;
        }
        os_sleep_ns(50000000);
    }
    CTL_Simulator reported = {};
    (void)resolve_target(options.target, reported, true);
    return false;
}

// An app may destroy its instance and create another, as Unreal does at start; the new instance
// serves on another port, which the target resolves to once its discovery file is written
static b8 follow_target (const CTL_Options& options, CTL_Simulator& inout_simulator, CTL_Connection& connection)
{
    return connect_when_listening(options, inout_simulator.port, inout_simulator, connection);
}

// Splits a shell line into words in place; supports '...' (literal) and "..." (\" and \\)
static b8 split_shell_words (char* line, Array<const char*>& out_words)
{
    out_words.clear();
    char* src = line; // NOLINT(misc-const-correctness): false positive, writes through dst
    while (*src)
    {
        while (*src == ' ' || *src == '\t')
        {
            src++;
        }
        if (!*src)
        {
            break;
        }
        char* dst = src;
        out_words.add(dst);
        while (*src && *src != ' ' && *src != '\t')
        {
            if (*src == '\'')
            {
                src++;
                while (*src && *src != '\'')
                {
                    *dst++ = *src++;
                }
                if (*src != '\'')
                {
                    return false;
                }
                src++;
            }
            else if (*src == '"')
            {
                src++;
                while (*src && *src != '"')
                {
                    if (*src == '\\' && (src[1] == '"' || src[1] == '\\'))
                    {
                        src++;
                    }
                    *dst++ = *src++;
                }
                if (*src != '"')
                {
                    return false;
                }
                src++;
            }
            else
            {
                *dst++ = *src++;
            }
        }
        if (*src)
        {
            src++;
        }
        *dst = 0;
    }
    return true;
}

static i32 run_shell (CTL_Connection& connection, CTL_Simulator& simulator, const CTL_Options& options, b8 once)
{
    char               line[CTL_MAX_REQUEST];
    Array<const char*> words  = {};
    Array<char>        reply  = {};
    defer {
        words.release();
        reply.release();
    };
    i32 status = CTL_EXIT_OK;
    while (fgets(line, sizeof(line), stdin))
    {
        usize length = cstr_length(line);
        if (length == sizeof(line) - 1 && line[length - 1] != '\n' && !feof(stdin))
        {
            int ch = 0;
            while ((ch = fgetc(stdin)) != '\n' && ch != EOF)
            {
            }
            os_print("{\"id\":null,\"ok\":false,\"error\":\"usage\",\"message\":\"line exceeded %u bytes\"}\n", (u32)(sizeof(line) - 1));
            status = CTL_EXIT_FAILED;
            continue;
        }
        while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r'))
        {
            line[--length] = 0;
        }
        if (length == 0 || line[0] == '#')
        {
            continue;
        }
        char     request_line[CTL_MAX_REQUEST];
        u32      timeout = options.timeout_ms;
        const b8 raw     = line[0] == '{';
        if (raw)
        {
            cstr_copy(request_line, sizeof(request_line), line);
        }
        else
        {
            if (!split_shell_words(line, words) || !build_request((u32)words.length, words.data, connection.next_id++, request_line, sizeof(request_line), timeout))
            {
                os_print("{\"id\":null,\"ok\":false,\"error\":\"usage\",\"message\":\"see puppetxrctl --help\"}\n");
                status = CTL_EXIT_FAILED;
                continue;
            }
        }
        if (!request(connection, request_line, timeout, reply) &&
            (once || !follow_target(options, simulator, connection) || !request(connection, request_line, timeout, reply)))
        {
            return CTL_EXIT_CONNECT;
        }
        if (!raw && words.length == 3 && (cstr_equal(words[0], "body") || cstr_equal(words[0], "face")) && cstr_equal(words[1], "save") && reply_ok(reply.data))
        {
            if (!save_body(reply.data, words[0], words[2]))
            {
                os_print("{\"id\":null,\"ok\":false,\"error\":\"io\",\"message\":\"cannot write file\"}\n");
                status = CTL_EXIT_FAILED;
                continue;
            }
        }
        os_print("%s\n", reply.data);
        status = reply_ok(reply.data) ? status : CTL_EXIT_FAILED;
    }
    return status;
}

//
// Entry point
//

int main (int argc, char** argv) // NOLINT(misc-const-correctness): the signature of main
{
    CTL_Options options = { .target = os_env("PUPPETXR_TARGET"), .json = false, .timeout_ms = 10000 };
    i32         first   = 1;
    for (; first < argc && argv[first][0] == '-'; first++)
    {
        const char* flag = argv[first];
        if ((cstr_equal(flag, "--target") || cstr_equal(flag, "-t")) && first + 1 < argc)
        {
            options.target = argv[++first];
        }
        else if (cstr_equal(flag, "--json"))
        {
            options.json = true;
        }
        else if (cstr_equal(flag, "--timeout") && first + 1 < argc && parse_u32(argv[first + 1], options.timeout_ms))
        {
            first++;
        }
        else if (cstr_equal(flag, "--help") || cstr_equal(flag, "-h"))
        {
            os_print("%s", ctl_usage);
            return CTL_EXIT_OK;
        }
        else if (cstr_equal(flag, "--version"))
        {
            char version[32];
            version_string(version, sizeof(version));
            os_print("puppetxrctl %s\n", version);
            return CTL_EXIT_OK;
        }
        else
        {
            os_print_error("%s", ctl_usage);
            return CTL_EXIT_USAGE;
        }
    }
    if (first >= argc)
    {
        os_print_error("%s", ctl_usage);
        return CTL_EXIT_USAGE;
    }
    const char*        command = argv[first];
    const u32          count   = (u32)(argc - first);
    const char* const* words   = (const char* const*)(argv + first);
    if (cstr_equal(command, "list"))
    {
        return run_list(options.json);
    }

    char request_line[CTL_MAX_REQUEST];
    u32  timeout = options.timeout_ms;
    if (cstr_equal(command, "send") && count == 2)
    {
        if (cstr_length(words[1]) >= sizeof(request_line))
        {
            os_print_error("puppetxrctl: request exceeded %u bytes\n", (u32)(sizeof(request_line) - 1));
            return CTL_EXIT_USAGE;
        }
        cstr_copy(request_line, sizeof(request_line), words[1]);
    }
    else if (cstr_equal(command, "shell"))
    {
        if (count > 2 || (count == 2 && !cstr_equal(words[1], "once")))
        {
            os_print_error("%s", ctl_usage);
            return CTL_EXIT_USAGE;
        }
    }
    else if (!build_request(count, words, 1, request_line, sizeof(request_line), timeout))
    {
        os_print_error("%s", ctl_usage);
        return CTL_EXIT_USAGE;
    }

    CTL_Simulator  simulator  = {};
    CTL_Connection connection = {};
    defer {
        close_connection(connection);
        connection.buffer.release();
    };
    if (cstr_equal(command, "shell"))
    {
        return connect_when_listening(options, 0, simulator, connection) ? run_shell(connection, simulator, options, count == 2 && cstr_equal(words[1], "once")) : CTL_EXIT_CONNECT;
    }
    if (!resolve_target(options.target, simulator, true) || !connect(simulator, options.timeout_ms, connection))
    {
        return CTL_EXIT_CONNECT;
    }
    Array<char> reply = {};
    defer { reply.release(); };
    if (!request(connection, request_line, timeout, reply))
    {
        return CTL_EXIT_CONNECT;
    }
    if ((cstr_equal(command, "body") || cstr_equal(command, "face")) && count == 3 && cstr_equal(words[1], "save") && reply_ok(reply.data))
    {
        return save_body(reply.data, command, words[2]) ? CTL_EXIT_OK : CTL_EXIT_FAILED;
    }
    print_reply(reply.data, options.json);
    return reply_ok(reply.data) ? CTL_EXIT_OK : CTL_EXIT_FAILED;
}
