cmake_minimum_required(VERSION 3.24)
project(catherine_full_body_pc LANGUAGES C CXX)
set(CFB_PORT_VERSION "0.2.0")

if (NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "Build with Clang: MSYS2 CLANG64 (tools\\build.ps1) on Windows, tools/build.sh on Linux.")
endif()
if (NOT WIN32 AND NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$"))
    message(FATAL_ERROR "Supported targets: Windows x64 and Linux x86_64.")
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if (WIN32)
    set(CMAKE_C_EXTENSIONS OFF)
else()
    set(CMAKE_C_EXTENSIONS ON) # POSIX interfaces (sigjmp_buf, memfd_create) are GNU extensions of C11.
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# Repository paths in __FILE__ and std::source_location stay out of the binary; debug info keeps them.
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=>")
if (NOT WIN32)
    # Non-PIE: the host heap and image stay below the PS4 user range (64 GiB - 1 TiB) the guest maps at fixed addresses.
    set(CMAKE_POSITION_INDEPENDENT_CODE OFF)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fno-pie>")
    add_link_options(-no-pie)
else()
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fstack-protector-strong>")
endif()

if (NOT CFB_PORT_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    message(FATAL_ERROR "CFB_PORT_VERSION must start with MAJOR.MINOR.PATCH")
endif()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/generated/cfb_version.h CONTENT "#define CFB_VERSION_NUMBERS \
${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},0\n#define CFB_FILE_VERSION_STRING \
\"${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}.0\"\n#define CFB_VERSION_STRING \"${CFB_PORT_VERSION}\"\n")

include(cmake/CfbPinnedSources.cmake)
cfb_pinned_sources()

find_package(SDL3 CONFIG REQUIRED)
find_package(Freetype REQUIRED)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)

# Host services per platform: the log, the crypto backend and the system libraries behind them.
if (WIN32)
    set(CFB_LOG_SOURCE ${CMAKE_SOURCE_DIR}/src/runtime_log.c)
    set(CFB_CRYPTO_SOURCE ${CMAKE_SOURCE_DIR}/launcher/crypto_win.cpp)
    set(CFB_CRYPTO_LIBS bcrypt)
    set(CFB_SOCKET_LIBS ws2_32)
    set(CFB_MEMORY_LIBS onecore)
    set(CFB_THREAD_LIBS -pthread)
else()
    find_package(OpenSSL REQUIRED COMPONENTS SSL Crypto)
    set(CFB_LOG_SOURCE ${CMAKE_SOURCE_DIR}/src/runtime_log_posix.c)
    set(CFB_CRYPTO_SOURCE ${CMAKE_SOURCE_DIR}/launcher/crypto_openssl.cpp)
    set(CFB_CRYPTO_LIBS OpenSSL::Crypto)
    set(CFB_SOCKET_LIBS)
    set(CFB_MEMORY_LIBS)
    set(CFB_THREAD_LIBS Threads::Threads ${CMAKE_DL_LIBS} m)
endif()
set(CFB_SYSTEM_LIBS ${CFB_MEMORY_LIBS} ${CFB_CRYPTO_LIBS} ${CFB_SOCKET_LIBS} ${CFB_THREAD_LIBS})

# Keyboard bindings shared by the launcher, the runtime pad and the video core.
add_library(cfb_keys STATIC src/cfb_keys.c src/cfb_pad_bindings.c src/cfb_pad_assign.c src/cfb_pad_owner.c src/cfb_keyboard_player.c)
target_include_directories(cfb_keys PUBLIC src)
target_link_libraries(cfb_keys PUBLIC SDL3::SDL3)
target_compile_options(cfb_keys PRIVATE -Wall -Wextra -Werror)

# The startup stages logged by the loader and the video core, and read back by the launcher.
add_library(cfb_startup STATIC src/startup_stage.c)
target_include_directories(cfb_startup PUBLIC src)
target_compile_options(cfb_startup PRIVATE -Wall -Wextra -Werror)

# The verified in-memory changes to the supported executable: render resolution, Skip Intro and Remove Cutscene Borders.
add_library(cfb_game_patches STATIC src/game_patch.c src/render_resolution.c src/skip_intro.c src/cutscene_borders.c src/exit_game.c src/title_menu_ptbr.c src/rapunzel_font_ptbr.c src/movie_subtitles_ptbr.c src/native_text_ptbr.c src/frame_timing.c src/engine_probe.c src/game_timing.c src/interface_probe.c src/menu_probe.c src/gameplay_probe.c src/native_morph.c src/native_scene.c src/jaguar_recip.c src/puzzle_log.c src/no_clothes.c src/online_sites.c)
target_sources(cfb_game_patches PRIVATE src/timing_validation.cpp)
target_compile_features(cfb_game_patches PRIVATE cxx_std_17)
# The pt-BR movie subtitle rows are assembled into movie_subtitles_ptbr.c (.incbin): rebuild it when the table changes.
set(CFB_MOVIE_SUBTITLES_PTBR ${CMAKE_SOURCE_DIR}/localization/pt-BR/movie_subtitles.tsv)
set_source_files_properties(src/movie_subtitles_ptbr.c PROPERTIES
    COMPILE_DEFINITIONS "CFB_MOVIE_SUBTITLES_PTBR_PATH=\"${CFB_MOVIE_SUBTITLES_PTBR}\"" OBJECT_DEPENDS "${CFB_MOVIE_SUBTITLES_PTBR}")
set(CFB_NATIVE_TEXT_PTBR ${CMAKE_SOURCE_DIR}/localization/pt-BR/native_text.tsv)
set_source_files_properties(src/native_text_ptbr.c PROPERTIES
    COMPILE_DEFINITIONS "CFB_NATIVE_TEXT_PTBR_PATH=\"${CFB_NATIVE_TEXT_PTBR}\"" OBJECT_DEPENDS "${CFB_NATIVE_TEXT_PTBR}")
target_include_directories(cfb_game_patches PUBLIC src)
target_compile_options(cfb_game_patches PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb_game_patches PUBLIC ZLIB::ZLIB)

# Identity, lobby link, STUN, UPnP and peer transport for the launcher's Online page and the game's online play; nothing
# in it runs unless Online play is on.
add_library(cfb_net STATIC src/net/addr.cpp src/net/connection_test.cpp src/net/crypto.cpp src/net/identity.cpp
    src/net/json.cpp src/net/lobby_link.cpp src/net/online_config.cpp src/net/online_version.cpp src/net/peer_socket.cpp
    src/net/relay_frame.cpp src/net/stun.cpp src/net/upnp.cpp src/net/websocket.cpp
    $<IF:$<BOOL:${WIN32}>,src/net/websocket_win.cpp,src/net/websocket_posix.cpp>)
target_include_directories(cfb_net PUBLIC src)
# The one online service (server/online): an https:// origin; its lobby is the same origin over wss://. Empty builds
# without online play and without report sending.
set(CFB_ONLINE_SERVICE_URL "https://cfb.saulobenigno.workers.dev" CACHE STRING
    "https:// origin of the Catherine online service Worker (cfb); empty disables online play and bug reports")
# A build folder that kept the former default moves to the Worker that took over its data.
if (CFB_ONLINE_SERVICE_URL STREQUAL "https://cfb-online.saulobenigno.workers.dev")
    message(STATUS "CFB_ONLINE_SERVICE_URL: the former default cfb-online is replaced by https://cfb.saulobenigno.workers.dev")
    set(CFB_ONLINE_SERVICE_URL "https://cfb.saulobenigno.workers.dev" CACHE STRING
        "https:// origin of the Catherine online service Worker (cfb); empty disables online play and bug reports" FORCE)
endif()
# The separate report Worker's setting, kept in older build folders, must never send this build to the retired service.
if (DEFINED CACHE{CFB_REPORT_SERVICE_URL})
    message(WARNING "CFB_REPORT_SERVICE_URL is obsolete and was removed from this build folder; the launcher uses "
        "CFB_ONLINE_SERVICE_URL (${CFB_ONLINE_SERVICE_URL}).")
    unset(CFB_REPORT_SERVICE_URL CACHE)
endif()
if (CFB_ONLINE_SERVICE_URL MATCHES "^[a-z]+://cfb-(reports|lobby|online)\\.")
    message(FATAL_ERROR "CFB_ONLINE_SERVICE_URL names a retired Worker (${CFB_ONLINE_SERVICE_URL}); use "
        "https://cfb.saulobenigno.workers.dev or a development service.")
endif()
target_compile_definitions(cfb_net PRIVATE CFB_PORT_VERSION="${CFB_PORT_VERSION}" _WIN32_WINNT=0x0A00
    CFB_ONLINE_SERVICE_URL="${CFB_ONLINE_SERVICE_URL}")
set_target_properties(cfb_net PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb_net PRIVATE -Wall -Wextra -Werror)
if (WIN32)
    target_link_libraries(cfb_net PUBLIC winhttp ws2_32 bcrypt)
else()
    # The distribution's CA bundle verifies the service; TLS is never relaxed.
    target_link_libraries(cfb_net PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
endif()

add_subdirectory(gpu)
add_subdirectory(launcher)

# pt-BR picture text over the English burned into a few movies (Videodec2 frames), from numeric tables and Catherine.ttf,
# and the No Clothes 3D phone video renderer for Rin's e350/020 piano clip (from Model.cpk).
add_library(cfb_movie_overlay STATIC src/movie_overlay_ptbr.cpp src/no_clothes_movie.cpp)
set_target_properties(cfb_movie_overlay PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb_movie_overlay PUBLIC src PRIVATE launcher gpu/third_party/imgui)
set_source_files_properties(src/movie_overlay_ptbr.cpp PROPERTIES OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/movie_overlay_ptbr_data.inc")
target_compile_options(cfb_movie_overlay PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb_movie_overlay PUBLIC cfb_launcher_core cfb_game_patches)

set(CFB_RUNTIME_SOURCES
    src/runtime.c
    src/runtime_audio.c
    src/runtime_content.c
    src/runtime_eventflag.c
    src/runtime_extra.c
    src/runtime_fiber.c
    src/runtime_file.c
    src/runtime_font.c
    src/runtime_kernel.c
    src/runtime_matching2.cpp
    src/runtime_memory.c
    src/runtime_mutex.c
    src/runtime_np.c
    src/runtime_online.cpp
    src/runtime_online_menu.cpp
    src/runtime_p2p.cpp
    src/runtime_pad.c
    src/runtime_platform.c
    src/runtime_redzone.c
    src/runtime_rtc.c
    src/runtime_rwlock.c
    src/runtime_savedata.c
    src/runtime_score.cpp
    src/runtime_session_log.c
    src/runtime_sema.c
    src/runtime_services.c
    src/runtime_thread.c
    src/runtime_time.c
    src/runtime_zlib.c)
# The built-in system fonts are assembled into runtime_font.c (.incbin): rebuild it when a font changes.
set(CFB_NOTO_SANS ${CMAKE_SOURCE_DIR}/third_party/fonts/NotoSans-Regular.ttf)
set(CFB_NOTO_SANS_TC ${CMAKE_SOURCE_DIR}/third_party/fonts/NotoSansTC-Regular.otf)
set_source_files_properties(src/runtime_font.c PROPERTIES
    COMPILE_DEFINITIONS "CFB_NOTO_SANS_PATH=\"${CFB_NOTO_SANS}\";CFB_NOTO_SANS_TC_PATH=\"${CFB_NOTO_SANS_TC}\""
    OBJECT_DEPENDS "${CFB_NOTO_SANS};${CFB_NOTO_SANS_TC}")

if (WIN32)
    enable_language(RC)
    # Relink when the application icon, the manifest or the version changes.
    set_source_files_properties(src/catherine_full_body.rc PROPERTIES OBJECT_DEPENDS
        "${CMAKE_SOURCE_DIR}/packaging/icons/app-icon.ico;${CMAKE_SOURCE_DIR}/src/catherine_full_body.manifest;${CMAKE_BINARY_DIR}/generated/cfb_version.h")
    set(CFB_PLATFORM_SOURCES src/compat_win.c src/runtime_log.c src/hang_watchdog.c src/catherine_full_body.rc)
    set(CFB_SUBSYSTEM WIN32)
else()
    set(CFB_PLATFORM_SOURCES src/runtime_log_posix.c src/hang_watchdog.c)
    set(CFB_SUBSYSTEM)
endif()
add_executable(catherine_full_body ${CFB_SUBSYSTEM} src/loader.c src/crash_report.c src/crash_dump.c src/hang_report.c
    src/isa_emulate.c ${CFB_RUNTIME_SOURCES} ${CFB_PLATFORM_SOURCES})
set_target_properties(catherine_full_body PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(catherine_full_body PRIVATE src launcher ${CMAKE_BINARY_DIR}/generated)
target_compile_options(catherine_full_body PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -fno-omit-frame-pointer>)
target_compile_options(catherine_full_body PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
if (WIN32)
    # Windows 10 1903+ APIs (VirtualAlloc2, MapViewOfFile3).
    target_compile_definitions(catherine_full_body PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    # The PS4 user range (64 GiB - 1 TiB) must stay free of host allocations: no high-entropy ASLR.
    # The guest main thread runs on the process stack: 16 MiB, committed (guest code has no stack probes).
    target_link_options(catherine_full_body PRIVATE -Wl,--disable-high-entropy-va "SHELL:-Xlinker --stack -Xlinker 16777216,16777216")
else()
    # -rdynamic: fault reports name host symbols (dladdr).
    target_link_options(catherine_full_body PRIVATE -rdynamic)
endif()
target_link_libraries(catherine_full_body PRIVATE cfb_launcher cfbgpu cfb_startup cfb_game_patches cfb_movie_overlay SDL3::SDL3
    Freetype::Freetype ZLIB::ZLIB ${CFB_SYSTEM_LIBS})

# The launcher reads its images next to the executable; each copy is a build output, so an image-only change syncs.
set(CFB_LAUNCHER_ASSET_DIR "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/assets/launcher")
set(CFB_LAUNCHER_ASSET_COPIES)
foreach(asset header-art.png sponsor-heart.png)
    set(asset_source "${CMAKE_CURRENT_SOURCE_DIR}/assets/launcher/${asset}")
    set(asset_copy "${CFB_LAUNCHER_ASSET_DIR}/${asset}")
    add_custom_command(OUTPUT "${asset_copy}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CFB_LAUNCHER_ASSET_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${asset_source}" "${asset_copy}"
        COMMAND ${CMAKE_COMMAND} -E touch_nocreate "${asset_copy}"
        DEPENDS "${asset_source}"
        VERBATIM)
    list(APPEND CFB_LAUNCHER_ASSET_COPIES "${asset_copy}")
endforeach()
add_custom_target(cfb_launcher_assets DEPENDS ${CFB_LAUNCHER_ASSET_COPIES})
add_dependencies(catherine_full_body cfb_launcher_assets)

# Windows Release: ThinLTO across the program and the project libraries it is linked from, with the LTO backend at -O3
# like the compile. Without debug information the program has no use for a COFF symbol table or a build id, and a
# fixed PE time stamp makes the same inputs link to the same bytes.
if (WIN32)
    foreach(target catherine_full_body cfbgpu cfb_launcher cfb_launcher_core trg_launcher trg_core cfb_imgui_sdl cfb_keys
            cfb_startup)
        target_compile_options(${target} PRIVATE "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-flto=thin>")
    endforeach()
    set(CFB_RELEASE_LINK -flto=thin -Wl,--lto-O3 "-Wl,--thinlto-cache-dir=${CMAKE_BINARY_DIR}/lto-cache" -Wl,--strip-all
        -Wl,--build-id=none -Wl,--no-insert-timestamp)
    target_link_options(catherine_full_body PRIVATE "$<$<CONFIG:Release>:${CFB_RELEASE_LINK}>")
endif()

# tools\test.ps1 -UpdaterUI: the program with updates served from 127.0.0.1 only (tests/update_ui_config.cpp). Not part
# of the default build and never packaged.
get_target_property(CFB_PROGRAM_SOURCES catherine_full_body SOURCES)
add_executable(cfb-updater-ui EXCLUDE_FROM_ALL ${CFB_SUBSYSTEM} tests/update_ui_config.cpp ${CFB_PROGRAM_SOURCES})
set_source_files_properties(tests/update_ui_config.cpp PROPERTIES
    COMPILE_DEFINITIONS "CFB_PORT_VERSION=\"${CFB_PORT_VERSION}\"")
foreach(property CXX_STANDARD CXX_STANDARD_REQUIRED CXX_EXTENSIONS INCLUDE_DIRECTORIES COMPILE_OPTIONS
        COMPILE_DEFINITIONS LINK_OPTIONS LINK_LIBRARIES)
    get_target_property(value catherine_full_body ${property})
    # Linux leaves some unset, and copying the NOTFOUND result would define a macro named value.
    if (NOT value STREQUAL "value-NOTFOUND")
        set_property(TARGET cfb-updater-ui PROPERTY ${property} "${value}")
    endif()
endforeach()
add_dependencies(cfb-updater-ui cfb_launcher_assets)
if (WIN32)
    add_dependencies(cfb-updater-ui trg-updater)
endif()

# Focused tests of the game profile, the settings file, the keys and the window fit (tools\test.ps1);
# not part of the default build.
add_executable(cfb-tests EXCLUDE_FROM_ALL tests/game_tests.cpp ${CFB_LOG_SOURCE} src/runtime_session_log.c
    src/crash_report.c src/hang_report.c)
set_target_properties(cfb-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-tests PRIVATE src launcher gpu/shim)
target_compile_definitions(cfb-tests PRIVATE CFB_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(cfb-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-tests PRIVATE cfb_launcher_core SDL3::SDL3)

# Processes started with closed standard streams (GUI subsystem, desktop launchers); the log must still work, and its
# numbering must follow the crash dumps beside it (tools\test.ps1).
add_executable(cfb-log-tests EXCLUDE_FROM_ALL tests/log_tests.c ${CFB_LOG_SOURCE} src/runtime_session_log.c)
target_include_directories(cfb-log-tests PRIVATE src)
target_compile_definitions(cfb-log-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_compile_options(cfb-log-tests PRIVATE -Wall -Wextra -Werror)
if (NOT WIN32)
    target_link_libraries(cfb-log-tests PRIVATE Threads::Threads)
endif()

# Focused tests of the unsupported-build diagnostics (tools\test.ps1): synthetic SELFs, CPKs and fake PKGs in a
# temporary folder; not part of the default build.
add_executable(cfb-build-diagnostics-tests EXCLUDE_FROM_ALL tests/build_diagnostics_tests.cpp ${CFB_LOG_SOURCE}
    src/runtime_session_log.c)
set_target_properties(cfb-build-diagnostics-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-build-diagnostics-tests PRIVATE src launcher)
target_compile_definitions(cfb-build-diagnostics-tests PRIVATE CFB_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(cfb-build-diagnostics-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-build-diagnostics-tests PRIVATE cfb_launcher_core)

# The runtime's import registry as the diagnostics use it: the production runtime and video core linked, only their
# lookups run (tools\test.ps1); not part of the default build.
add_executable(cfb-import-registry-tests EXCLUDE_FROM_ALL tests/import_registry_tests.cpp src/crash_report.c
    src/crash_dump.c src/hang_report.c src/isa_emulate.c src/compat_win.c ${CFB_LOG_SOURCE} src/hang_watchdog.c
    ${CFB_RUNTIME_SOURCES})
set_target_properties(cfb-import-registry-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-import-registry-tests PRIVATE src launcher ${CMAKE_BINARY_DIR}/generated)
target_compile_options(cfb-import-registry-tests PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(cfb-import-registry-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_link_libraries(cfb-import-registry-tests PRIVATE cfb_launcher_core cfbgpu cfb_startup cfb_game_patches SDL3::SDL3 Freetype::Freetype
    ZLIB::ZLIB ${CFB_SYSTEM_LIBS})

# Focused tests of the GPU tiling parameters and macro-tiled addresses (tools\test.ps1); not part of the default build.
add_executable(cfb-tiling-tests EXCLUDE_FROM_ALL tests/tiling_tests.cpp)
set_target_properties(cfb-tiling-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-tiling-tests PRIVATE gpu/shim gpu/shadps4 tests src ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_options(cfb-tiling-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-tiling-tests PRIVATE cfbgpu)

# Focused tests of the graceful device-lost path: first-fault ownership, stopped submissions and waits, the stop
# reason (tools\test.ps1); no Vulkan device. Not part of the default build.
add_executable(cfb-device-lost-tests EXCLUDE_FROM_ALL tests/device_lost_tests.cpp launcher/session_diagnostics.cpp)
set_target_properties(cfb-device-lost-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-device-lost-tests PRIVATE gpu/shim gpu/shadps4 tests src launcher ${CMAKE_BINARY_DIR}/gpu/include
    gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(cfb-device-lost-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-device-lost-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-device-lost-tests PRIVATE cfbgpu)

# Focused tests of crash detection: the previous session's ending, its minidump's association and checks, the attachment
# the player may choose, log numbering and the startup stages, in isolated temporary folders and headless child processes
# with synthetic minidumps (tools\test.ps1); not part of the default build.
add_executable(cfb-crash-tests EXCLUDE_FROM_ALL tests/crash_tests.cpp src/crash_dump.c src/crash_report.c ${CFB_LOG_SOURCE}
    src/runtime_session_log.c)
set_target_properties(cfb-crash-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-crash-tests PRIVATE src launcher)
target_compile_definitions(cfb-crash-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-crash-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-crash-tests PRIVATE cfb_launcher_core cfb_startup $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)

# Focused tests of Bug Report: privacy filter, bounded log, logs offered, package and preview, crash attachment, My reports,
# the protocol client, TRG's POST on loopback and the launcher against the Worker run by Node on loopback (CFB_NODE), in
# isolated temporary folders with synthetic logs and minidumps (tools\test.ps1); not part of the default build.
add_executable(cfb-report-tests EXCLUDE_FROM_ALL tests/report_tests.cpp src/crash_dump.c src/crash_report.c ${CFB_LOG_SOURCE}
    src/runtime_session_log.c)
set_target_properties(cfb-report-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-report-tests PRIVATE src launcher)
target_compile_definitions(cfb-report-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    CFB_ONLINE_SERVICE_URL_FOR_TESTS="${CFB_ONLINE_SERVICE_URL}" CFB_TRG_SOURCE="${CFB_SOURCE_DIR_trg-launcher}")
target_compile_options(cfb-report-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-report-tests PRIVATE cfb_launcher_core cfb_startup ${CFB_SOCKET_LIBS})

# Focused tests of the swapchain policy and the vblank clock (tools\test.ps1); not part of the default build.
add_executable(cfb-present-tests EXCLUDE_FROM_ALL tests/present_tests.cpp)
set_target_properties(cfb-present-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-present-tests PRIVATE gpu/shim gpu/shadps4)
target_compile_definitions(cfb-present-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-present-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the Frame rate: choices, repeat pacing, the guest flip rate, the frame report and their wiring
# (tools\test.ps1); not part of the default build.
add_executable(cfb-frame-pacing-tests EXCLUDE_FROM_ALL tests/frame_pacing_tests.cpp)
set_target_properties(cfb-frame-pacing-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-frame-pacing-tests PRIVATE gpu/shim gpu/shadps4 src)
target_compile_definitions(cfb-frame-pacing-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-frame-pacing-tests PRIVATE -Wall -Wextra -Werror)
if (NOT WIN32)
    target_link_libraries(cfb-frame-pacing-tests PRIVATE Threads::Threads)
endif()

# Focused tests of the engine probe and its timeline, and the hang watchdog's engine-progress rule (tools\test.ps1);
# not part of the default build.
add_executable(cfb-engine-probe-tests EXCLUDE_FROM_ALL tests/engine_probe_tests.cpp)
set_target_properties(cfb-engine-probe-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-engine-probe-tests PRIVATE gpu/shim src)
target_compile_definitions(cfb-engine-probe-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-engine-probe-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-engine-probe-tests PRIVATE cfb_game_patches)

# Focused tests of the authored timing above 30 FPS: its sites, its 30 Hz clock and its hooks (tools\test.ps1);
# not part of the default build.
add_executable(cfb-game-timing-tests EXCLUDE_FROM_ALL tests/game_timing_tests.cpp)
set_target_properties(cfb-game-timing-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-game-timing-tests PRIVATE src)
target_compile_definitions(cfb-game-timing-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-game-timing-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-game-timing-tests PRIVATE cfb_game_patches)
add_executable(cfb-gameplay-probe-tests EXCLUDE_FROM_ALL tests/gameplay_probe_tests.cpp ${CFB_CRYPTO_SOURCE})
set_target_properties(cfb-gameplay-probe-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-gameplay-probe-tests PRIVATE src launcher)
target_compile_definitions(cfb-gameplay-probe-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-gameplay-probe-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-gameplay-probe-tests PRIVATE cfb_game_patches ${CFB_CRYPTO_LIBS} $<$<NOT:$<BOOL:${WIN32}>>:Threads::Threads>)

# Focused tests of the low video memory fallbacks and sampler lifetime (tools\test.ps1); not part of the default build.
add_executable(cfb-render-lifetime-tests EXCLUDE_FROM_ALL tests/render_lifetime_tests.cpp)
set_target_properties(cfb-render-lifetime-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-render-lifetime-tests PRIVATE gpu/shim gpu/shadps4 tests src
    ${CMAKE_BINARY_DIR}/gpu/include gpu/third_party/gcn/include gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_options(cfb-render-lifetime-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-render-lifetime-tests PRIVATE cfbgpu)

# Focused tests of the interface between shader stages (tools\test.ps1); not part of the default build.
add_executable(cfb-shader-interface-tests EXCLUDE_FROM_ALL tests/shader_interface_tests.cpp)
set_target_properties(cfb-shader-interface-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-shader-interface-tests PRIVATE gpu/shim tests src ${CMAKE_BINARY_DIR}/gpu/include)
# Vendored headers: their own warnings are not this test's.
target_include_directories(cfb-shader-interface-tests SYSTEM PRIVATE gpu/shadps4 gpu/third_party/gcn/include
    gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_options(cfb-shader-interface-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-shader-interface-tests PRIVATE cfbgpu)

# Focused tests of the pipeline cache invalidation after shader-interface changes (tools\test.ps1); not part of
# the default build.
add_executable(cfb-pipeline-cache-tests EXCLUDE_FROM_ALL tests/pipeline_cache_tests.cpp)
set_target_properties(cfb-pipeline-cache-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-pipeline-cache-tests PRIVATE gpu/shim tests src ${CMAKE_BINARY_DIR}/gpu/include)
target_include_directories(cfb-pipeline-cache-tests SYSTEM PRIVATE gpu/shadps4 gpu/third_party/gcn/include
    gpu/third_party/half/include gpu/third_party/xbyak)
target_compile_definitions(cfb-pipeline-cache-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-pipeline-cache-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-pipeline-cache-tests PRIVATE cfbgpu)

# Focused tests of the vertex input routes, GPU compatibility profiles and colour blending, without a GPU and rendered
# offscreen on this machine's (tools\test.ps1); not part of the default build.
foreach (suite vertex-input vertex-input-gpu color-blend color-blend-gpu)
    string(REPLACE - _ source ${suite})
    add_executable(cfb-${suite}-tests EXCLUDE_FROM_ALL tests/${source}_tests.cpp)
    set_target_properties(cfb-${suite}-tests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_include_directories(cfb-${suite}-tests PRIVATE gpu/shim tests src ${CMAKE_BINARY_DIR}/gpu/include)
    target_include_directories(cfb-${suite}-tests SYSTEM PRIVATE gpu/shadps4 gpu/third_party/gcn/include
        gpu/third_party/half/include gpu/third_party/xbyak)
    target_compile_options(cfb-${suite}-tests PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(cfb-${suite}-tests PRIVATE cfbgpu)
endforeach ()
target_sources(cfb-color-blend-gpu-tests PRIVATE launcher/prompt_texture.cpp)

# Focused tests of the callee-saved register probe around driver calls (tools\test.ps1); not part of the default build.
add_executable(cfb-abi-probe-tests EXCLUDE_FROM_ALL tests/abi_probe_tests.cpp gpu/shim/cfb_abi_probe.cpp)
set_target_properties(cfb-abi-probe-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-abi-probe-tests PRIVATE gpu/shim)
target_compile_definitions(cfb-abi-probe-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-abi-probe-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the runtime's locks and guest memory table (tools\test.ps1); not part of the default build.
add_executable(cfb-runtime-tests EXCLUDE_FROM_ALL tests/runtime_sync_tests.c src/runtime_rwlock.c src/runtime_mutex.c
    src/runtime_thread.c src/compat_win.c)
target_include_directories(cfb-runtime-tests PRIVATE src)
target_compile_options(cfb-runtime-tests PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(cfb-runtime-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_link_libraries(cfb-runtime-tests PRIVATE ${CFB_MEMORY_LIBS} ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

if (WIN32)
    # Focused tests of the sparse Windows guest memory backing (tools\test.ps1); not part of the default build.
    add_executable(cfb-memory-windows-tests EXCLUDE_FROM_ALL tests/memory_windows_tests.c)
    target_include_directories(cfb-memory-windows-tests PRIVATE src)
    target_compile_definitions(cfb-memory-windows-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    target_compile_options(cfb-memory-windows-tests PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(cfb-memory-windows-tests PRIVATE onecore -pthread)
    target_link_options(cfb-memory-windows-tests PRIVATE -Wl,--disable-high-entropy-va)

    add_executable(cfb-windows-hardening-tests EXCLUDE_FROM_ALL tests/windows_hardening_tests.cpp gpu/shim/cfb_dual_code.cpp)
    target_include_directories(cfb-windows-hardening-tests PRIVATE gpu/shim gpu/third_party/xbyak tests)
    target_compile_definitions(cfb-windows-hardening-tests PRIVATE CFB_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    target_compile_definitions(cfb-windows-hardening-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
    set_target_properties(cfb-windows-hardening-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_options(cfb-windows-hardening-tests PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(cfb-windows-hardening-tests PRIVATE onecore)
else()
    # The same requirements on the Linux backing (tools/build.sh --test).
    add_executable(cfb-memory-posix-tests EXCLUDE_FROM_ALL tests/memory_posix_tests.c)
    target_include_directories(cfb-memory-posix-tests PRIVATE src)
    target_compile_options(cfb-memory-posix-tests PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(cfb-memory-posix-tests PRIVATE ${CFB_THREAD_LIBS})

    # The POSIX hang watchdog against synthetic freezes (about a minute, headless).
    add_executable(cfb-hang-watchdog-tests EXCLUDE_FROM_ALL tests/hang_watchdog_posix_tests.c src/hang_report.c)
    target_include_directories(cfb-hang-watchdog-tests PRIVATE src)
    target_compile_definitions(cfb-hang-watchdog-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_compile_options(cfb-hang-watchdog-tests PRIVATE -Wall -Wextra -Werror -fno-omit-frame-pointer)
    target_link_libraries(cfb-hang-watchdog-tests PRIVATE SDL3::SDL3 ${CFB_THREAD_LIBS})
endif()

# Focused tests of the MOVBE and BMI1 emulation for hosts without them (tools\test.ps1); not part of the default build.
add_executable(cfb-isa-tests EXCLUDE_FROM_ALL tests/isa_tests.c src/isa_emulate.c)
target_include_directories(cfb-isa-tests PRIVATE src)
target_compile_options(cfb-isa-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the Jaguar RSQRTPS/RCPPS results on this processor (tools\test.ps1); not part of the default build.
add_executable(cfb-jaguar-recip-tests EXCLUDE_FROM_ALL tests/jaguar_recip_tests.c)
target_compile_definitions(cfb-jaguar-recip-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-jaguar-recip-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-jaguar-recip-tests PRIVATE cfb_game_patches)

# Focused tests of the AppContent add-ons in the order the game calls them (tools\test.ps1); not part of the default
# build.
add_executable(cfb-addcont-tests EXCLUDE_FROM_ALL tests/addcont_tests.c)
target_include_directories(cfb-addcont-tests PRIVATE src)
target_compile_definitions(cfb-addcont-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007
    CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-addcont-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the save-data mounts with the modes the game passes (tools\test.ps1); not part of the default build.
add_executable(cfb-savedata-tests EXCLUDE_FROM_ALL tests/savedata_tests.c)
target_include_directories(cfb-savedata-tests PRIVATE src)
target_compile_definitions(cfb-savedata-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007
    CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-savedata-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-savedata-tests PRIVATE -pthread)

# The same save code with the real file runtime, and the runtime of tests/unicorn_save_progress.py (tools\test.ps1);
# not part of the default build.
add_executable(cfb-save-progress-tests EXCLUDE_FROM_ALL tests/save_progress_tests.c src/runtime_file.c src/compat_win.c)
target_include_directories(cfb-save-progress-tests PRIVATE src)
target_compile_definitions(cfb-save-progress-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007
    CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-save-progress-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-save-progress-tests PRIVATE ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

# Focused tests of the runtime's file overlays (tools\test.ps1); not part of the default build.
add_executable(cfb-file-overlay-tests EXCLUDE_FROM_ALL tests/file_overlay_tests.c src/compat_win.c)
target_include_directories(cfb-file-overlay-tests PRIVATE src)
target_compile_definitions(cfb-file-overlay-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_compile_options(cfb-file-overlay-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-file-overlay-tests PRIVATE ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

# Focused tests of the controller prompts: setting, archives, BC3 and the Xbox set (tools\test.ps1); not part of the
# default build.
# The game process's install entry is linked with the runtime file system it registers overlays with, as in the game.
add_executable(cfb-controller-prompts-tests EXCLUDE_FROM_ALL tests/controller_prompts_tests.cpp
    launcher/controller_prompts_install.cpp src/runtime_file.c src/compat_win.c)
set_target_properties(cfb-controller-prompts-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-controller-prompts-tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(cfb-controller-prompts-tests PRIVATE src launcher)
target_compile_definitions(cfb-controller-prompts-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_link_libraries(cfb-controller-prompts-tests PRIVATE cfb_launcher_core SDL3::SDL3 ZLIB::ZLIB ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

add_executable(cfb-localization-tests EXCLUDE_FROM_ALL tests/localization_tests.cpp)
set_target_properties(cfb-localization-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-localization-tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(cfb-localization-tests PRIVATE src launcher)
target_compile_definitions(cfb-localization-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007
    CFB_SOURCE_DIR="${PROJECT_SOURCE_DIR}" CFB_TRG_SOURCE="${CFB_SOURCE_DIR_trg-launcher}")
target_link_libraries(cfb-localization-tests PRIVATE cfb_launcher_core SDL3::SDL3 ZLIB::ZLIB ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

# The pt-BR baked-text artwork (launcher/artwork_text.cpp) on the real archives when CFB_GAME_ROOT is set.
add_executable(cfb-artwork-text-tests EXCLUDE_FROM_ALL tests/artwork_text_tests.cpp)
set_target_properties(cfb-artwork-text-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-artwork-text-tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(cfb-artwork-text-tests PRIVATE src launcher)
target_compile_definitions(cfb-artwork-text-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_link_libraries(cfb-artwork-text-tests PRIVATE cfb_launcher_core SDL3::SDL3 ZLIB::ZLIB ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

add_executable(cfb-rapunzel-font-tests EXCLUDE_FROM_ALL tests/rapunzel_font_tests.cpp)
set_target_properties(cfb-rapunzel-font-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-rapunzel-font-tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(cfb-rapunzel-font-tests PRIVATE src launcher)
target_compile_definitions(cfb-rapunzel-font-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_link_libraries(cfb-rapunzel-font-tests PRIVATE cfb_launcher_core SDL3::SDL3 ZLIB::ZLIB ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

add_executable(cfb-native-text-tests EXCLUDE_FROM_ALL tests/native_text_tests.cpp)
set_target_properties(cfb-native-text-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-native-text-tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(cfb-native-text-tests PRIVATE src launcher)
target_compile_definitions(cfb-native-text-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_link_libraries(cfb-native-text-tests PRIVATE cfb_launcher_core cfb_game_patches SDL3::SDL3 ZLIB::ZLIB ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

add_executable(cfb-movie-subtitles-tests EXCLUDE_FROM_ALL tests/movie_subtitles_tests.cpp)
set_target_properties(cfb-movie-subtitles-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-movie-subtitles-tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(cfb-movie-subtitles-tests PRIVATE src launcher)
target_compile_definitions(cfb-movie-subtitles-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_link_libraries(cfb-movie-subtitles-tests PRIVATE cfb_launcher_core cfb_game_patches SDL3::SDL3 ZLIB::ZLIB ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

# Focused tests of scePthreadCancel and its cancellation points (tools\test.ps1); not part of the default build.
add_executable(cfb-thread-cancel-tests EXCLUDE_FROM_ALL tests/thread_cancel_tests.c src/runtime_thread.c src/runtime_kernel.c
    src/runtime_mutex.c src/runtime_sema.c src/runtime_eventflag.c src/compat_win.c)
target_include_directories(cfb-thread-cancel-tests PRIVATE src)
target_compile_definitions(cfb-thread-cancel-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_compile_options(cfb-thread-cancel-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-thread-cancel-tests PRIVATE ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})
target_link_options(cfb-thread-cancel-tests PRIVATE -Wl,--wrap=runtime_thread_wait_enter)
if (NOT WIN32)
    # Guest thread stacks come from the memory manager on Linux.
    target_sources(cfb-thread-cancel-tests PRIVATE src/runtime_memory.c)
endif()

# Focused test of the broken-connection handling (tools\test.ps1); not part of the default build.
add_executable(cfb-broken-pipe-tests EXCLUDE_FROM_ALL tests/broken_pipe_tests.c)
target_include_directories(cfb-broken-pipe-tests PRIVATE src)
target_compile_options(cfb-broken-pipe-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-broken-pipe-tests PRIVATE ${CFB_SOCKET_LIBS})

# Focused tests of the Videodec2 structure sizes and NV12 frame buffer layout (tools\test.ps1); not part of the default build.
add_executable(cfb-videodec-tests EXCLUDE_FROM_ALL tests/videodec_tests.cpp gpu/shadps4/core/libraries/videodec/video_utils.cpp)
set_target_properties(cfb-videodec-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-videodec-tests PRIVATE gpu/shim gpu/shadps4)
target_include_directories(cfb-videodec-tests SYSTEM PRIVATE ${CFB_FFMPEG_PREFIX}/include)
target_compile_options(cfb-videodec-tests PRIVATE -Wall -Wextra -Werror)

# pt-BR movie picture text: synthetic pictures, and the real movies decoded by the port's Videodec2 (tools\test.ps1).
add_executable(cfb-movie-overlay-tests EXCLUDE_FROM_ALL tests/movie_overlay_tests.cpp)
set_target_properties(cfb-movie-overlay-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-movie-overlay-tests PRIVATE gpu/shim gpu/shadps4 src launcher ${CMAKE_BINARY_DIR}/gpu/include)
target_compile_options(cfb-movie-overlay-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-movie-overlay-tests PRIVATE cfb_movie_overlay cfbgpu ZLIB::ZLIB)

# Focused tests of the game window's cursor visibility (tools\test.ps1); not part of the default build.
add_executable(cfb-cursor-tests EXCLUDE_FROM_ALL tests/cursor_tests.cpp)
set_target_properties(cfb-cursor-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-cursor-tests PRIVATE gpu/shim src)
target_compile_definitions(cfb-cursor-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-cursor-tests PRIVATE -Wall -Wextra -Werror)

# Nintendo Controls, Keyboard Player and Controller Assignment without SDL (tools\test.ps1 -Controllers): the face swap,
# the saved list, which player each controller takes and the telemetry lines. Not part of the default build.
add_executable(cfb-pad-logic-tests EXCLUDE_FROM_ALL tests/pad_logic_tests.c)
target_include_directories(cfb-pad-logic-tests PRIVATE src)
target_compile_options(cfb-pad-logic-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-pad-logic-tests PRIVATE cfb_keys)

# Focused tests of the gamepad input on SDL virtual joysticks: user gamecontrollerdb.txt, unmapped joystick log, layout,
# rebinding, sticks and triggers (tools\test.ps1); headless child processes. Not part of the default build.
add_executable(cfb-pad-tests EXCLUDE_FROM_ALL tests/pad_tests.c src/runtime_pad.c)
target_include_directories(cfb-pad-tests PRIVATE src)
target_compile_definitions(cfb-pad-tests PRIVATE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007
    CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-pad-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-pad-tests PRIVATE cfb_keys SDL3::SDL3 -pthread)
if (NOT WIN32)
    target_link_libraries(cfb-pad-tests PRIVATE m)
endif()

# Focused tests of the launcher window's renderer order and fallback, module pinning, open and release order, frame cap,
# minimized behavior and loop telemetry on a simulated clock (tools\test.ps1); no window, no SDL. Not part of the default
# build.
add_executable(cfb-launcher-render-tests EXCLUDE_FROM_ALL tests/launcher_render_tests.cpp)
set_target_properties(cfb-launcher-render-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-launcher-render-tests PRIVATE launcher)
target_compile_definitions(cfb-launcher-render-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-launcher-render-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the launcher window's placement per display and scale, startup stages and hang notes, the hidden
# first frame, Escape precedence, the deferred Vulkan probe and the scrolling sidebar, on Dear ImGui and TRG's launcher
# without a window (tools\test.ps1); no SDL calls, no Vulkan. Not part of the default build.
add_executable(cfb-launcher-ui-tests EXCLUDE_FROM_ALL tests/launcher_ui_tests.cpp launcher/problem_dialog.cpp
    launcher/launcher_pages.cpp launcher/controller_assignment.cpp)
set_target_properties(cfb-launcher-ui-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-launcher-ui-tests PRIVATE launcher src gpu/shim)
target_compile_definitions(cfb-launcher-ui-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-launcher-ui-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-launcher-ui-tests PRIVATE cfb_launcher_core trg_launcher)

# The real launcher on SDL's dummy video driver: its Install menu, choosers and installer, with updates refused
# (tests/update_ui_config.cpp) (tools\test.ps1). Not part of the default build.
add_executable(cfb-launcher-install-tests EXCLUDE_FROM_ALL tests/launcher_install_tests.cpp tests/update_ui_config.cpp
    src/crash_report.c src/crash_dump.c src/hang_report.c src/isa_emulate.c src/compat_win.c ${CFB_LOG_SOURCE}
    src/hang_watchdog.c ${CFB_RUNTIME_SOURCES})
set_target_properties(cfb-launcher-install-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-launcher-install-tests PRIVATE src launcher gpu/shim ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(cfb-launcher-install-tests PRIVATE CFB_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_compile_options(cfb-launcher-install-tests PRIVATE -Wall -Wextra)
set_source_files_properties(tests/launcher_install_tests.cpp PROPERTIES COMPILE_OPTIONS -Werror)
if (WIN32)
    # Windows' dialogs would open real windows: the launcher is built again with stand-ins for TRG's three calls.
    target_sources(cfb-launcher-install-tests PRIVATE launcher/launcher.cpp)
    set_source_files_properties(launcher/launcher.cpp PROPERTIES COMPILE_DEFINITIONS
        "CFB_PORT_VERSION=\"${CFB_PORT_VERSION}\";BrowseForFile=CfbTestBrowseForFile;BrowseForFolder=CfbTestBrowseForFolder;OpenInFileManager=CfbTestOpenInFileManager")
endif()
target_link_libraries(cfb-launcher-install-tests PRIVATE cfb_launcher cfbgpu cfb_startup cfb_game_patches cfb_movie_overlay
    SDL3::SDL3 Freetype::Freetype ZLIB::ZLIB ${CFB_SYSTEM_LIBS})
add_dependencies(cfb-launcher-install-tests cfb_launcher_assets)

# Focused tests of the Bug Report page on Dear ImGui and TRG's launcher without a window, against a scripted report
# service in the same process (tools\test.ps1). Not part of the default build.
add_executable(cfb-report-page-tests EXCLUDE_FROM_ALL tests/report_page_tests.cpp launcher/bug_report_page.cpp src/crash_dump.c
    src/crash_report.c ${CFB_LOG_SOURCE} src/runtime_session_log.c)
set_target_properties(cfb-report-page-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-report-page-tests PRIVATE launcher src)
target_compile_definitions(cfb-report-page-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-report-page-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-report-page-tests PRIVATE cfb_launcher_core trg_launcher cfb_startup)

# Render resolution and Skip Intro on a synthetic image of the supported executable's sites, with their settings in a
# temporary folder (tools\test.ps1); not part of the default build.
add_executable(cfb-game-patch-tests EXCLUDE_FROM_ALL tests/game_patch_tests.cpp)
set_target_properties(cfb-game-patch-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-game-patch-tests PRIVATE launcher src gpu/shim)
target_compile_definitions(cfb-game-patch-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-game-patch-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-game-patch-tests PRIVATE cfb_launcher_core cfb_game_patches)

# No Clothes: the geometry reader slot on a synthetic image and, when present, the real boot image, the identified
# clothing and outline parts, Online Play, the launcher setting and the model overlay wiring (tools\test.ps1); not part
# of the default build.
add_executable(cfb-no-clothes-tests EXCLUDE_FROM_ALL tests/no_clothes_tests.cpp)
set_target_properties(cfb-no-clothes-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-no-clothes-tests PRIVATE launcher src)
target_compile_definitions(cfb-no-clothes-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-no-clothes-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-no-clothes-tests PRIVATE cfb_launcher_core cfb_game_patches cfb_movie_overlay)

# Exit Game: the main menu's sixth row on a synthetic image and, when present, the real boot image, the label made from
# a synthetic menu atlas, the close request and the sixth row's handler with the production runtime and overlay code, in
# a temporary folder (tools\test.ps1); not part of the default build.
add_executable(cfb-exit-game-tests EXCLUDE_FROM_ALL tests/exit_game_tests.cpp launcher/exit_game_install.cpp
    src/runtime_file.c src/compat_win.c)
set_target_properties(cfb-exit-game-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-exit-game-tests PRIVATE src launcher gpu/shim)
target_compile_definitions(cfb-exit-game-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}" _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000007)
target_compile_options(cfb-exit-game-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-exit-game-tests PRIVATE cfb_launcher_core cfb_game_patches SDL3::SDL3 ZLIB::ZLIB ${CFB_CRYPTO_LIBS} ${CFB_THREAD_LIBS})

# The builds of one executable family on their real boot images, when present (tools\test.ps1); not part of the
# default build.
add_executable(cfb-build-compat-tests EXCLUDE_FROM_ALL tests/build_compat_tests.cpp)
set_target_properties(cfb-build-compat-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-build-compat-tests PRIVATE launcher src)
target_compile_definitions(cfb-build-compat-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-build-compat-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-build-compat-tests PRIVATE cfb_launcher_core cfb_game_patches)

# Focused tests of the trophies on this PC: TRP archives, keys, the store, the service behind the runtime's sceNpTrophy
# imports and the launcher's view, on synthetic packs in an isolated temporary folder (tools\test.ps1).
find_package(PNG REQUIRED)
add_executable(cfb-trophy-tests EXCLUDE_FROM_ALL tests/trophy_tests.cpp gpu/shim/cfb_png.cpp gpu/shim/cfb_trophy_toast.cpp)
set_target_properties(cfb-trophy-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-trophy-tests PRIVATE launcher src gpu/shim)
target_compile_definitions(cfb-trophy-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    CFB_TROPHY_SOURCE_DIR="${CMAKE_SOURCE_DIR}/src/trophies")
target_compile_options(cfb-trophy-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-trophy-tests PRIVATE cfb_launcher_core PNG::PNG)

# Focused tests of TRG's downloads against scripted loopback servers: timeouts, lengths and limits, redirects, statuses,
# cancellation, the temporary file and the previous file, diagnostics (tools\test.ps1); files only in a temporary folder
# outside the repository, nothing beyond 127.0.0.x. Not part of the default build. WinHTTP on Windows, curl on Linux,
# where an untrusted certificate is refused too.
add_executable(cfb-download-tests EXCLUDE_FROM_ALL tests/download_tests.cpp)
set_target_properties(cfb-download-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_definitions(cfb-download-tests PRIVATE CFB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(cfb-download-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-download-tests PRIVATE trg_core ${CFB_SOCKET_LIBS})
if (NOT WIN32)
    target_link_libraries(cfb-download-tests PRIVATE OpenSSL::SSL OpenSSL::Crypto ${CFB_THREAD_LIBS})
endif()

# Focused tests of the windowed-mode size and centring arithmetic; not part of the default build.
add_executable(cfb-window-tests EXCLUDE_FROM_ALL tests/window_fit_tests.cpp)
set_target_properties(cfb-window-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(cfb-window-tests PRIVATE src)
target_compile_options(cfb-window-tests PRIVATE -Wall -Wextra -Werror)

# Focused tests of the launcher's Online page model: connection status from the live link and the stored test, friends,
# public rooms, the private match code and Online play off holding no link; no window, no network. Not part of the
# default build.
add_executable(cfb-online-view-tests EXCLUDE_FROM_ALL tests/online_view_tests.cpp)
set_target_properties(cfb-online-view-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-online-view-tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(cfb-online-view-tests PRIVATE cfb_launcher_core)
# Matching2 ("A"), the DGRAM_P2P socket and the online score boards as the game calls them, against a loopback
# development lobby (tools\test.ps1 starts one); no game, no window.
add_executable(cfb-online-hle-tests EXCLUDE_FROM_ALL tests/online_hle_tests.cpp src/runtime_matching2.cpp src/runtime_p2p.cpp
    src/runtime_score.cpp)
target_include_directories(cfb-online-hle-tests PRIVATE src launcher)
set_target_properties(cfb-online-hle-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-online-hle-tests PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(cfb-online-hle-tests PRIVATE _WIN32_WINNT=0x0A00)
target_link_libraries(cfb-online-hle-tests PRIVATE cfb_net cfb_game_patches)

# The in-game Online overlay's model: the Invite Friend shortcut, the friend picker and the invitation prompt against a
# scripted service; no window, no network.
add_executable(cfb-online-menu-tests EXCLUDE_FROM_ALL tests/online_menu_tests.cpp)
target_include_directories(cfb-online-menu-tests PRIVATE src)
set_target_properties(cfb-online-menu-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-online-menu-tests PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(cfb-online-menu-tests PRIVATE _WIN32_WINNT=0x0A00)
target_link_libraries(cfb-online-menu-tests PRIVATE cfb_net)

get_property(cfb_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS cfb_targets)
    if (target MATCHES "^cfb-.*-tests$" AND NOT target STREQUAL "cfb-log-tests")
        target_sources(${target} PRIVATE tests/support/unbuffered_output.c)
    endif()
endforeach()
