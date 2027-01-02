cmake_minimum_required(VERSION 3.25)

project(puppetxr VERSION 0.3.2 LANGUAGES C CXX)
# The Metal backend and the Cocoa windows are Objective-C++ (src/render_metal.mm, src/platform_macos.mm)
if (APPLE)
    enable_language(OBJCXX)
endif ()

option(PUPPETXR_VALIDATION  "Internal asserts and consistency checks" ON)
option(PUPPETXR_HEADLESS_ONLY "No video drivers but the offscreen one, no ImGui, no mirror window" OFF)
option(PUPPETXR_WERROR    "Treat warnings as errors" ON)
set(PUPPETXR_SANITIZE "" CACHE STRING "Sanitizers on our targets: address (ASan and UBSan) or thread (TSan)")
set_property(CACHE PUPPETXR_SANITIZE PROPERTY STRINGS "" address thread)
option(PUPPETXR_CLANG_TIDY  "Run clang-tidy (.clang-tidy) on the runtime and puppetxrctl while building; findings fail the build" OFF)
option(PUPPETXR_CLANG_TIDY_ALL "With PUPPETXR_CLANG_TIDY, also on the tests, apps and build tools" OFF)
option(PUPPETXR_DIST        "The distributed build: Release, LTO, hardened, reproducible, stripped (cmake/dist.cmake)" OFF)
set(PUPPETXR_MAX_GLIBC "" CACHE STRING "Newest glibc symbol version the shipped binaries may need, e.g. 2.28 (test shipped_binaries_need_only_glibc); empty: any")
option(PUPPETXR_FAST_MATH   "Allow libm and FMA; breaks cross-platform determinism" OFF)
option(PUPPETXR_BUILD_TESTS "Build the gtest binary" ON)
option(PUPPETXR_BUILD_APPS  "Build the sample apps in apps/" ON)
option(PUPPETXR_BUILD_CTS   "Fetch OpenXR-CTS and add a ctest entry" OFF)
option(PUPPETXR_BUILD_SAMPLES "Fetch, patch and build third-party OpenXR samples and add the samples ctest entry" OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_OBJCXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Windows: the C runtime is linked in except for the UCRT, a part of Windows 10 and later. The
# library then needs no redistributable and shares stdin, stdout and the environment with every
# app on the UCRT (os_capture_output_*). The debug UCRT comes with Visual Studio. Sanitized builds
# take the plain DLL runtime, the one the ASan runtime intercepts.
if (WIN32 AND (MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC"))
    if (PUPPETXR_SANITIZE)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
        foreach (lang C CXX)
            string(REPLACE "/RTC1" "" CMAKE_${lang}_FLAGS_DEBUG "${CMAKE_${lang}_FLAGS_DEBUG}")
            string(REPLACE "-D_DEBUG" "" CMAKE_${lang}_FLAGS_DEBUG "${CMAKE_${lang}_FLAGS_DEBUG}")
        endforeach ()
    else ()
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        add_link_options("LINKER:/NODEFAULTLIB:libucrt$<$<CONFIG:Debug>:d>.lib")
        link_libraries("ucrt$<$<CONFIG:Debug>:d>")
    endif ()
    # Windows finds a DLL beside the executable; clang's ASan runtime is in its resource directory,
    # MSVC's on the PATH of its developer shell
    if (PUPPETXR_SANITIZE STREQUAL "address" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-resource-dir OUTPUT_VARIABLE clang_resource_dir OUTPUT_STRIP_TRAILING_WHITESPACE)
        find_file(PUPPETXR_ASAN_RUNTIME clang_rt.asan_dynamic-x86_64.dll PATHS ${clang_resource_dir}/lib/windows ${clang_resource_dir}/lib/x86_64-pc-windows-msvc NO_DEFAULT_PATH REQUIRED)
        file(COPY ${PUPPETXR_ASAN_RUNTIME} DESTINATION ${CMAKE_BINARY_DIR}/bin)
    endif ()
endif ()

include(cmake/dist.cmake)
add_subdirectory(third_party)
include(cmake/flags.cmake)
include(cmake/shaders.cmake)

#
# Shaders, compiled to SPIR-V and embedded as C arrays so the library ships as one file
#

# Windows compiles the shaders to DXBC for D3D11 and D3D12 with a tool of its own (tools/hlsl_compile.cpp)
if (WIN32)
    add_executable(puppetxr_hlsl tools/hlsl_compile.cpp)
    target_compile_features(puppetxr_hlsl PRIVATE cxx_std_20)
    puppetxr_apply_flags(puppetxr_hlsl)
endif ()

puppetxr_add_shaders(puppetxr_shaders
    data/shaders/blit.vert
    data/shaders/blit.frag
    data/shaders/composite.vert
    data/shaders/composite.frag
    data/shaders/composite_depth.frag
    data/shaders/composite_resolve.frag
    data/shaders/imgui.vert
    data/shaders/imgui.frag
    data/shaders/passthrough.vert
    data/shaders/passthrough.frag
    data/shaders/environment_depth.vert
    data/shaders/environment_depth.frag
    data/shaders/environment_depth_upload.vert
    data/shaders/environment_depth_upload.frag
)

#
# Core object library, shared by the runtime and the tests
#

# The platform layer: shared code, then one file per platform (docs/architecture.md)
set(PUPPETXR_PLATFORM_SOURCES src/platform.h src/platform_internal.h src/platform.cpp)
if (WIN32)
    list(APPEND PUPPETXR_PLATFORM_SOURCES src/platform_win32.cpp)
elseif (APPLE)
    list(APPEND PUPPETXR_PLATFORM_SOURCES src/platform_unix.cpp src/platform_macos.mm)
else ()
    list(APPEND PUPPETXR_PLATFORM_SOURCES src/platform_unix.cpp src/platform_linux.cpp)
endif ()

set(PUPPETXR_SOURCES
    ${PUPPETXR_PLATFORM_SOURCES}
    src/base.h
    src/base.cpp
    src/zmath.h
    src/zmath.cpp
    src/sim.h
    src/sim.cpp
    src/world.h
    src/world.cpp
    src/oxr.h
    src/oxr.cpp
    src/render.h
    src/render_internal.h
    src/render.cpp
    src/render_vulkan.cpp
    src/render_gl.cpp
    src/comp.h
    src/comp.cpp
    src/rec.h
    src/rec.cpp
    src/oxr_internal.h
    src/oxr_vulkan.cpp
    src/oxr_gl.cpp
    src/oxr_d3d.cpp
    src/oxr_metal.cpp
    src/oxr_trace.cpp
    src/puppetxr.h
    src/puppetxr_api.cpp
)
if (NOT PUPPETXR_HEADLESS_ONLY)
    list(APPEND PUPPETXR_SOURCES src/ui.h src/ui.cpp)
endif ()
# D3D11 and D3D12 exist on Windows only; the rest of the runtime asks r_backend_available
if (WIN32)
    set(PUPPETXR_HAVE_D3D ON)
    list(APPEND PUPPETXR_SOURCES src/render_d3d11.cpp src/render_d3d12.cpp)
else ()
    set(PUPPETXR_HAVE_D3D OFF)
endif ()
# macOS has no GLX, EGL or WGL to share the app's context through; render_gl.cpp still builds
if (APPLE)
    set(PUPPETXR_HAVE_GL OFF)
else ()
    set(PUPPETXR_HAVE_GL ON)
endif ()
set(PUPPETXR_HAVE_METAL OFF)
if (APPLE)
    set(PUPPETXR_HAVE_METAL ON)
    list(APPEND PUPPETXR_SOURCES src/render_metal.mm)
endif ()

# The rooms of data/rooms/ are compiled in, so the library ships as one file (docs/world.md). The
# generated source is tens of megabytes of bytes, so it is a library of its own that clang-tidy skips.
file(GLOB puppetxr_room_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/rooms/*/room.json ${CMAKE_CURRENT_SOURCE_DIR}/data/rooms/*/room.bin ${CMAKE_CURRENT_SOURCE_DIR}/data/rooms/*/room_albedo.jpg ${CMAKE_CURRENT_SOURCE_DIR}/data/rooms/*/room_albedo.png)
set(puppetxr_rooms_source ${CMAKE_BINARY_DIR}/rooms/rooms_embedded.cpp)
add_custom_command(
    OUTPUT ${puppetxr_rooms_source}
    COMMAND ${CMAKE_COMMAND} -DROOMS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/data/rooms -DOUTPUT=${puppetxr_rooms_source} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_rooms.cmake
    DEPENDS ${puppetxr_room_files} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_rooms.cmake
    COMMENT "Embedding rooms"
    VERBATIM)
# The built-in models of data/models/ (docs/props.md, Models) go into the same library
file(GLOB puppetxr_model_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/models/*/*.glb)
set(puppetxr_models_source ${CMAKE_BINARY_DIR}/models/models_embedded.cpp)
add_custom_command(
    OUTPUT ${puppetxr_models_source}
    COMMAND ${CMAKE_COMMAND} -DMODELS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/data/models -DOUTPUT=${puppetxr_models_source} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_models.cmake
    DEPENDS ${puppetxr_model_files} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_models.cmake
    COMMENT "Embedding models"
    VERBATIM)
# The hand model and gestures of data/motion/ (docs/hand-motion.md) too
file(GLOB_RECURSE puppetxr_motion_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/motion/*.json)
set(puppetxr_motion_source ${CMAKE_BINARY_DIR}/motion/motion_embedded.cpp)
add_custom_command(
    OUTPUT ${puppetxr_motion_source}
    COMMAND ${CMAKE_COMMAND} -DDIR=${CMAKE_CURRENT_SOURCE_DIR}/data/motion -DSYMBOL=sim_embedded_motion -DOUTPUT=${puppetxr_motion_source} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_motion.cmake
    DEPENDS ${puppetxr_motion_files} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_motion.cmake
    COMMENT "Embedding the hand model"
    VERBATIM)
# The controllers and keyboards of data/devices/ (docs/openxr.md, Render models)
file(GLOB puppetxr_device_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/devices/*.json)
set(puppetxr_devices_source ${CMAKE_BINARY_DIR}/devices/devices_embedded.cpp)
add_custom_command(
    OUTPUT ${puppetxr_devices_source}
    COMMAND ${CMAKE_COMMAND} -DDIR=${CMAKE_CURRENT_SOURCE_DIR}/data/devices -DSYMBOL=sim_embedded_devices -DOUTPUT=${puppetxr_devices_source} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_motion.cmake
    DEPENDS ${puppetxr_device_files} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_motion.cmake
    COMMENT "Embedding the device models"
    VERBATIM)
# The mirror window's icon, the logo rendered by tools/gen_icon.sh into data/icon/
file(GLOB puppetxr_icon_files CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/icon/*.rgba)
set(puppetxr_icon_source ${CMAKE_BINARY_DIR}/icon/icon_embedded.cpp)
add_custom_command(
    OUTPUT ${puppetxr_icon_source}
    COMMAND ${CMAKE_COMMAND} -DDIR=${CMAKE_CURRENT_SOURCE_DIR}/data/icon -DOUTPUT=${puppetxr_icon_source} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_icon.cmake
    DEPENDS ${puppetxr_icon_files} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_icon.cmake
    COMMENT "Embedding the icon"
    VERBATIM)
add_library(puppetxr_rooms STATIC ${puppetxr_rooms_source} ${puppetxr_models_source} ${puppetxr_motion_source} ${puppetxr_devices_source} ${puppetxr_icon_source})
target_compile_features(puppetxr_rooms PRIVATE cxx_std_20)
target_include_directories(puppetxr_rooms PRIVATE src)
set_target_properties(puppetxr_rooms PROPERTIES POSITION_INDEPENDENT_CODE ON)
puppetxr_apply_flags(puppetxr_rooms)

# The OpenXR API trace prints every registry command and struct (docs/openxr.md, API trace)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(puppetxr_trace_header ${CMAKE_BINARY_DIR}/generated/oxr_trace_gen.h)
add_custom_command(
    OUTPUT ${puppetxr_trace_header}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_trace.py ${PUPPETXR_OPENXR_REGISTRY} ${puppetxr_trace_header}
    DEPENDS ${PUPPETXR_OPENXR_REGISTRY} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_trace.py
    COMMENT "Generating the OpenXR API trace"
    VERBATIM)

add_library(puppetxr_core OBJECT ${PUPPETXR_SOURCES} ${puppetxr_trace_header})
target_compile_features(puppetxr_core PUBLIC cxx_std_20)
target_include_directories(puppetxr_core PUBLIC src PRIVATE ${CMAKE_BINARY_DIR}/generated)
# Winsock for the control sockets, user32 and gdi32 for the windows (platform_win32.cpp); AppKit for
# the windows, Carbon for the keyboard layout (platform_macos.mm). Linux loads its window system
# libraries at runtime; pthreads are a library of their own before glibc 2.34.
if (WIN32)
    set(PUPPETXR_PLATFORM_LIBS ws2_32 ole32 user32 gdi32 advapi32)
elseif (APPLE)
    set(PUPPETXR_PLATFORM_LIBS "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework AppKit" "-framework Carbon" "-framework CoreGraphics")
else ()
    find_package(Threads REQUIRED)
    set(PUPPETXR_PLATFORM_LIBS Threads::Threads)
endif ()
# mingw's printf family is the Microsoft runtime's unless asked for C99, which cstr_format needs
if (MINGW)
    target_compile_definitions(puppetxr_core PUBLIC __USE_MINGW_ANSI_STDIO=1)
endif ()
target_link_libraries(puppetxr_core PUBLIC puppetxr_rooms jsmn openxr_headers volk stb puppetxr_shaders ${PUPPETXR_PLATFORM_LIBS} ${CMAKE_DL_LIBS})
if (NOT PUPPETXR_HEADLESS_ONLY)
    target_link_libraries(puppetxr_core PUBLIC imgui implot)
endif ()
target_compile_definitions(puppetxr_core PUBLIC
    PUPPETXR_VALIDATION=$<BOOL:${PUPPETXR_VALIDATION}>
    PUPPETXR_HEADLESS_ONLY=$<BOOL:${PUPPETXR_HEADLESS_ONLY}>
    PUPPETXR_FAST_MATH=$<BOOL:${PUPPETXR_FAST_MATH}>
    PUPPETXR_DIST=$<BOOL:${PUPPETXR_DIST}>
    PUPPETXR_HAVE_D3D=$<BOOL:${PUPPETXR_HAVE_D3D}>
    PUPPETXR_HAVE_GL=$<BOOL:${PUPPETXR_HAVE_GL}>
    PUPPETXR_HAVE_METAL=$<BOOL:${PUPPETXR_HAVE_METAL}>
    PUPPETXR_BUILD_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    PUPPETXR_BUILD_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    PUPPETXR_BUILD_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)

# Rooms are found next to the library when it is installed (wherever the tree was moved), in
# the source tree for development builds, else at the install prefix. The dist build never
# looks into the source tree it was built from.
include(GNUInstallDirs)
# Windows installs DLLs next to the executables
if (WIN32)
    set(PUPPETXR_INSTALL_FULL_MODULEDIR ${CMAKE_INSTALL_FULL_BINDIR})
else ()
    set(PUPPETXR_INSTALL_FULL_MODULEDIR ${CMAKE_INSTALL_FULL_LIBDIR})
endif ()
file(RELATIVE_PATH puppetxr_relative_rooms_dir ${PUPPETXR_INSTALL_FULL_MODULEDIR} ${CMAKE_INSTALL_FULL_DATADIR}/puppetxr/rooms)
if (PUPPETXR_DIST)
    set(puppetxr_source_rooms_dir "")
else ()
    set(puppetxr_source_rooms_dir "${CMAKE_CURRENT_SOURCE_DIR}/data/rooms")
endif ()
target_compile_definitions(puppetxr_core PRIVATE
    PUPPETXR_RELATIVE_ROOMS_DIR="${puppetxr_relative_rooms_dir}"
    PUPPETXR_SOURCE_ROOMS_DIR="${puppetxr_source_rooms_dir}"
    PUPPETXR_INSTALL_ROOMS_DIR="${CMAKE_INSTALL_FULL_DATADIR}/puppetxr/rooms"
)
puppetxr_apply_flags(puppetxr_core)

#
# The runtime
#

add_library(puppetxr SHARED)
target_link_libraries(puppetxr PRIVATE puppetxr_core)
# libpuppetxr.so, but puppetxr.dll as Windows names libraries (PUPPETXR_LIBRARY_NAME in puppetxr.h)
if (WIN32)
    set_target_properties(puppetxr PROPERTIES PREFIX "" OUTPUT_NAME "puppetxr")
else ()
    set_target_properties(puppetxr PROPERTIES PREFIX "lib" OUTPUT_NAME "puppetxr")
endif ()

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT APPLE AND NOT WIN32)
    target_link_options(puppetxr PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/puppetxr.map)
    # The sanitizer runtimes are linked into the executable, so a sanitized library has undefined symbols
    if (NOT PUPPETXR_SANITIZE)
        target_link_options(puppetxr PRIVATE -Wl,--no-undefined)
    endif ()
endif ()
# Only the loader's entry point and the control API leave the dylib
if (APPLE)
    target_link_options(puppetxr PRIVATE -Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/cmake/puppetxr.exports)
    set_target_properties(puppetxr PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/puppetxr.exports INSTALL_NAME_DIR "@rpath")
endif ()

#
# puppetxrctl: drives running simulators over their control port. It only needs the platform and
# base layers, so it builds them itself instead of linking the whole runtime.
#

add_executable(puppetxrctl tools/puppetxrctl.cpp ${PUPPETXR_PLATFORM_SOURCES} src/base.cpp)
target_compile_features(puppetxrctl PRIVATE cxx_std_20)
target_include_directories(puppetxrctl PRIVATE src)
if (MINGW)
    target_compile_definitions(puppetxrctl PRIVATE __USE_MINGW_ANSI_STDIO=1)
endif ()
target_link_libraries(puppetxrctl PRIVATE jsmn stb ${PUPPETXR_PLATFORM_LIBS} ${CMAKE_DL_LIBS})
target_compile_definitions(puppetxrctl PRIVATE
    PUPPETXR_VALIDATION=$<BOOL:${PUPPETXR_VALIDATION}>
    PUPPETXR_HEADLESS_ONLY=$<BOOL:${PUPPETXR_HEADLESS_ONLY}>
    PUPPETXR_DIST=$<BOOL:${PUPPETXR_DIST}>
    PUPPETXR_BUILD_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    PUPPETXR_BUILD_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    PUPPETXR_BUILD_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)
puppetxr_apply_flags(puppetxrctl)
if (PUPPETXR_DIST)
    puppetxr_split_debug_info(puppetxr)
    puppetxr_split_debug_info(puppetxrctl)
endif ()

include(cmake/manifest.cmake)
puppetxr_write_manifest(puppetxr ${CMAKE_BINARY_DIR}/puppetxr-dev.json)
include(cmake/install.cmake)

#
# Tests
#

# macOS's dyld searches neither Homebrew's lib nor a manifest's bare library name, so the tests
# get the Vulkan loader's directory and a validation layer manifest with the full library path
set(PUPPETXR_TEST_ENVIRONMENT "")
if (APPLE)
    set(PUPPETXR_TEST_VULKAN_DRIVER "" CACHE STRING "macOS: Vulkan driver the tests run on, kosmickrisp or moltenvk; empty: KosmicKrisp where it runs and is installed, else MoltenVK")
    find_library(PUPPETXR_VULKAN_LOADER NAMES vulkan.1 vulkan HINTS /opt/homebrew/lib /usr/local/lib)
    if (PUPPETXR_VULKAN_LOADER)
        get_filename_component(puppetxr_vulkan_dir ${PUPPETXR_VULKAN_LOADER} DIRECTORY)
        list(APPEND PUPPETXR_TEST_ENVIRONMENT "DYLD_FALLBACK_LIBRARY_PATH=${puppetxr_vulkan_dir}:/usr/local/lib:/usr/lib")
        set(puppetxr_layer_manifest ${puppetxr_vulkan_dir}/../share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json)
        if (EXISTS ${puppetxr_layer_manifest})
            file(READ ${puppetxr_layer_manifest} puppetxr_layer_json)
            string(REPLACE "\"library_path\": \"libVkLayer" "\"library_path\": \"${puppetxr_vulkan_dir}/libVkLayer" puppetxr_layer_json "${puppetxr_layer_json}")
            file(WRITE ${CMAKE_BINARY_DIR}/vulkan_layers/VkLayer_khronos_validation.json "${puppetxr_layer_json}")
            list(APPEND PUPPETXR_TEST_ENVIRONMENT "VK_LAYER_PATH=${CMAKE_BINARY_DIR}/vulkan_layers")
        endif ()

        # One driver for the whole run: with both installed the loader lists both, and a test could
        # draw on the other one unnoticed (RenderVulkanDriverTest checks it)
        foreach (dir share etc)
            file(GLOB found LIST_DIRECTORIES false ${puppetxr_vulkan_dir}/../${dir}/vulkan/icd.d/*.json)
            list(APPEND puppetxr_vulkan_drivers ${found})
        endforeach ()
        set(puppetxr_kosmickrisp_driver ${puppetxr_vulkan_drivers})
        list(FILTER puppetxr_kosmickrisp_driver INCLUDE REGEX "kosmickrisp[^/]*$")
        set(puppetxr_moltenvk_driver ${puppetxr_vulkan_drivers})
        list(FILTER puppetxr_moltenvk_driver INCLUDE REGEX "MoltenVK[^/]*$")
        set(puppetxr_test_driver "${PUPPETXR_TEST_VULKAN_DRIVER}")
        if (NOT puppetxr_test_driver)
            # KosmicKrisp needs Metal 4: macOS 26 (Darwin 25) on Apple silicon
            if (puppetxr_kosmickrisp_driver AND CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "arm64" AND CMAKE_HOST_SYSTEM_VERSION VERSION_GREATER_EQUAL 25)
                set(puppetxr_test_driver kosmickrisp)
            elseif (puppetxr_moltenvk_driver)
                set(puppetxr_test_driver moltenvk)
            endif ()
        elseif (NOT puppetxr_test_driver MATCHES "^(kosmickrisp|moltenvk)$")
            message(FATAL_ERROR "PUPPETXR_TEST_VULKAN_DRIVER is kosmickrisp or moltenvk, not ${puppetxr_test_driver}")
        elseif (NOT puppetxr_${puppetxr_test_driver}_driver)
            message(FATAL_ERROR "PUPPETXR_TEST_VULKAN_DRIVER: no ${puppetxr_test_driver} manifest near ${puppetxr_vulkan_dir} (brew install mesa for kosmickrisp, molten-vk for moltenvk)")
        endif ()
        if (puppetxr_test_driver)
            list(GET puppetxr_${puppetxr_test_driver}_driver 0 puppetxr_test_driver_manifest)
            get_filename_component(puppetxr_test_driver_manifest ${puppetxr_test_driver_manifest} REALPATH)
            list(APPEND PUPPETXR_TEST_ENVIRONMENT "VK_DRIVER_FILES=${puppetxr_test_driver_manifest}" "PUPPETXR_TEST_VULKAN_DRIVER=${puppetxr_test_driver}")
            message(STATUS "Vulkan tests run on ${puppetxr_test_driver}: ${puppetxr_test_driver_manifest}")
        else ()
            message(WARNING "No Vulkan driver found (brew install mesa, or molten-vk on Intel and before macOS 26): the Vulkan tests skip")
        endif ()
    else ()
        message(WARNING "No Vulkan loader found (brew install vulkan-loader): the Vulkan tests skip")
    endif ()
endif ()

if (PUPPETXR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    # Unix line endings everywhere (AGENTS.md, Style); the second test proves the check catches a
    # CRLF file, staged in a repository of its own. Source tarballs have no git checkout to check.
    find_package(Git QUIET)
    if (Git_FOUND AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/.git)
        add_test(NAME files_have_unix_line_endings
            COMMAND ${CMAKE_COMMAND} -DGIT=${GIT_EXECUTABLE} -DREPO=${CMAKE_CURRENT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_line_endings.cmake)
        set(puppetxr_crlf_repo ${CMAKE_CURRENT_BINARY_DIR}/crlf_repo)
        # file(WRITE) writes text mode on Windows, which would turn a CR LF into CR CR LF
        file(CONFIGURE OUTPUT ${puppetxr_crlf_repo}/crlf.txt CONTENT "a\nb\n" NEWLINE_STYLE CRLF)
        execute_process(COMMAND ${GIT_EXECUTABLE} init --quiet ${puppetxr_crlf_repo} COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND ${GIT_EXECUTABLE} -c safe.directory=* -c core.autocrlf=false -C ${puppetxr_crlf_repo} add crlf.txt COMMAND_ERROR_IS_FATAL ANY)
        add_test(NAME line_ending_check_rejects_crlf
            COMMAND ${CMAKE_COMMAND} -DGIT=${GIT_EXECUTABLE} -DREPO=${puppetxr_crlf_repo} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_line_endings.cmake)
        set_tests_properties(line_ending_check_rejects_crlf PROPERTIES PASS_REGULAR_EXPRESSION "crlf.txt has CRLF")
    endif ()
    # The tools no test runs, such as the Blender exporter, at least parse
    file(GLOB_RECURSE puppetxr_python_tools CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/*.py)
    add_test(NAME python_tools_parse
        COMMAND ${Python3_EXECUTABLE} -c "import ast, sys; [ast.parse(open(f, encoding = 'utf-8').read(), f) for f in sys.argv[1:]]" ${puppetxr_python_tools})
    # The shipped binaries run on any distribution with PUPPETXR_MAX_GLIBC (tools/dist/dist.sh);
    # the second test proves the check catches a binary that does not
    if (PUPPETXR_DIST AND NOT WIN32 AND NOT APPLE)
        set(puppetxr_shipped $<TARGET_FILE:puppetxr> $<TARGET_FILE:puppetxrctl>)
        add_test(NAME shipped_binaries_need_only_glibc
            COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${CMAKE_OBJDUMP} "-DFILES=${puppetxr_shipped}" -DMAX_GLIBC=${PUPPETXR_MAX_GLIBC} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_glibc.cmake)
        add_test(NAME glibc_check_rejects_newer_glibc
            COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${CMAKE_OBJDUMP} "-DFILES=${puppetxr_shipped}" -DMAX_GLIBC=2.0 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_glibc.cmake)
        set_tests_properties(glibc_check_rejects_newer_glibc PROPERTIES PASS_REGULAR_EXPRESSION "needs GLIBC_2[.0-9]+, newer than 2.0")
        # CMake wraps a long message between words, wherever the checkout's path length puts the
        # line end; the paths of growing length move it across the whole message
        set(puppetxr_padded_paths)
        foreach (padding RANGE 39)
            string(REPEAT "./" ${padding} puppetxr_padding)
            list(APPEND puppetxr_padded_paths "$<TARGET_FILE_DIR:puppetxr>/${puppetxr_padding}$<TARGET_FILE_NAME:puppetxr>")
        endforeach ()
        add_test(NAME glibc_check_messages_survive_wrapping
            COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${CMAKE_OBJDUMP} "-DFILES=${puppetxr_padded_paths}" -DMAX_GLIBC=2.0 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_glibc.cmake)
        set_tests_properties(glibc_check_messages_survive_wrapping PROPERTIES PASS_REGULAR_EXPRESSION "needs GLIBC_2[.0-9]+, newer than 2.0" FAIL_REGULAR_EXPRESSION "needs\n|GLIBC_2[.0-9]+,\n|newer\n|than\n")
    endif ()
    # On macOS they need nothing beyond the system (tools/dist/dist-macos.sh), and each
    # architecture's .dSYM holds the debug info of the code link-time optimization made
    if (PUPPETXR_DIST AND APPLE)
        set(puppetxr_shipped $<TARGET_FILE:puppetxr> $<TARGET_FILE:puppetxrctl>)
        add_test(NAME shipped_binaries_need_only_system_libraries
            COMMAND ${CMAKE_COMMAND} "-DFILES=${puppetxr_shipped}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_dylibs.cmake)
        add_test(NAME dylib_check_rejects_other_libraries
            COMMAND ${CMAKE_COMMAND} "-DFILES=${puppetxr_shipped}" -DALLOW=/usr/lib/ -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_dylibs.cmake)
        set_tests_properties(dylib_check_rejects_other_libraries PROPERTIES PASS_REGULAR_EXPRESSION "links[ \r\n]+/System/")
        foreach (arch ${CMAKE_OSX_ARCHITECTURES})
            add_test(NAME dsym_holds_the_debug_info_${arch}
                COMMAND dwarfdump --arch=${arch} --name=oxr_xrWaitFrame $<TARGET_FILE:puppetxr>.dSYM)
            set_tests_properties(dsym_holds_the_debug_info_${arch} PROPERTIES PASS_REGULAR_EXPRESSION "DW_TAG_subprogram")
        endforeach ()
    endif ()
    # On Windows they need no redistributable (tools/dist/dist.ps1); llvm-objdump comes with clang
    if (PUPPETXR_DIST AND WIN32)
        get_filename_component(puppetxr_compiler_dir ${CMAKE_CXX_COMPILER} DIRECTORY)
        find_program(PUPPETXR_LLVM_OBJDUMP llvm-objdump HINTS ${puppetxr_compiler_dir})
        if (PUPPETXR_LLVM_OBJDUMP)
            set(puppetxr_shipped $<TARGET_FILE:puppetxr> $<TARGET_FILE:puppetxrctl>)
            add_test(NAME shipped_binaries_need_only_windows_dlls
                COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${PUPPETXR_LLVM_OBJDUMP} "-DFILES=${puppetxr_shipped}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_dlls.cmake)
            add_test(NAME dll_check_rejects_other_dlls
                COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${PUPPETXR_LLVM_OBJDUMP} "-DFILES=${puppetxr_shipped}" -DDENY=kernel32.dll -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_dlls.cmake)
            set_tests_properties(dll_check_rejects_other_dlls PROPERTIES PASS_REGULAR_EXPRESSION "imports[ \r\n]+kernel32.dll")
        else ()
            message(WARNING "llvm-objdump not found: shipped_binaries_need_only_windows_dlls is not run")
        endif ()
        find_program(PUPPETXR_LLVM_READOBJ llvm-readobj HINTS ${puppetxr_compiler_dir})
        if (PUPPETXR_LLVM_READOBJ)
            set(puppetxr_shipped $<TARGET_FILE:puppetxr> $<TARGET_FILE:puppetxrctl>)
            add_test(NAME shipped_binaries_are_hardened
                COMMAND ${CMAKE_COMMAND} -DREADOBJ=${PUPPETXR_LLVM_READOBJ} "-DFILES=${puppetxr_shipped}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_hardening.cmake)
            add_test(NAME hardening_check_rejects_missing_flags
                COMMAND ${CMAKE_COMMAND} -DREADOBJ=${PUPPETXR_LLVM_READOBJ} "-DFILES=${puppetxr_shipped}" -DREQUIRE=NO_SUCH_FLAG -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_hardening.cmake)
            set_tests_properties(hardening_check_rejects_missing_flags PROPERTIES PASS_REGULAR_EXPRESSION "lacks[ \r\n]+NO_SUCH_FLAG")
        else ()
            message(WARNING "llvm-readobj not found: shipped_binaries_are_hardened is not run")
        endif ()
    endif ()
endif ()

if (PUPPETXR_BUILD_CTS)
    enable_testing()
    include(cmake/cts.cmake)
endif ()

if (PUPPETXR_BUILD_SAMPLES)
    enable_testing()
    include(cmake/samples.cmake)
endif ()

if (PUPPETXR_BUILD_APPS)
    add_subdirectory(apps)
    add_subdirectory(tools/recorder)
endif ()
