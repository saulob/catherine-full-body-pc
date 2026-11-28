# The launcher: TRG Launcher (fetched by tools\build.ps1, built from its copy patched with gpu/patches/trg-launcher)
# in a window of its own that is closed before the loader creates the game window.
set(TRG_DIR ${CFB_SOURCE_DIR_trg-launcher})
set(IMGUI_DIR ${PROJECT_SOURCE_DIR}/gpu/third_party/imgui)

# TRG's settings file, platform helpers and HTTPS downloads do not need Dear ImGui.
add_library(trg_core STATIC ${TRG_DIR}/src/settings.cpp ${TRG_DIR}/src/platform.cpp ${TRG_DIR}/src/download.cpp)
target_include_directories(trg_core PUBLIC ${TRG_DIR}/include)
target_compile_definitions(trg_core PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(trg_core PRIVATE shell32 ole32 comdlg32 winhttp)

# The launcher draws with the Dear ImGui compiled into the video core library.
add_library(trg_launcher STATIC ${TRG_DIR}/src/launcher.cpp ${TRG_DIR}/src/headers.cpp)
target_include_directories(trg_launcher PUBLIC ${IMGUI_DIR})
target_compile_definitions(trg_launcher PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(trg_launcher PUBLIC trg_core cfbgpu)

# Written for C++17: in C++20 and later u8string() is a different type.
set_target_properties(trg_core trg_launcher PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_library(cfb_imgui_sdl STATIC ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
target_include_directories(cfb_imgui_sdl PUBLIC ${IMGUI_DIR})
target_link_libraries(cfb_imgui_sdl PUBLIC SDL3::SDL3)

# Game files (check, PKG unpacking, install, boot image), the settings file and the Display options: no window needed
# (tests link only this).
add_library(cfb_launcher_core STATIC boot_image.cpp build_diagnostics.cpp controller_prompts.cpp cpk_info.cpp
    crash_session.cpp crypto_win.cpp dlc_content.cpp prompt_archive.cpp prompt_texture.cpp
    file_browser.cpp game_files.cpp game_install.cpp game_profile.cpp incident_report.cpp options.cpp pad_capture.cpp
    page_icons.cpp paths.cpp pkg_extract.cpp report_history.cpp report_json.cpp report_pending.cpp report_scrubber.cpp
    session_diagnostics.cpp settings.cpp game_process.cpp trophy_content.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_data.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_key.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_pack.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_runtime.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_service.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_store.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_view.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trp_archive.cpp)
target_include_directories(cfb_launcher_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src)
# Hashes and ciphers: Windows CNG. The report history's access list: advapi32. The game process's arguments: shell32.
target_link_libraries(cfb_launcher_core PUBLIC trg_core SDL3::SDL3 cfb_keys cfb_startup cfb_game_patches PRIVATE ZLIB::ZLIB bcrypt advapi32 shell32)
# The bug report service (server/reports): an https:// origin, set only once its Worker is deployed. Empty, or anything
# that is not one, leaves online reports off: the launcher then never sends a report anywhere.
set(CFB_REPORT_SERVICE_URL "" CACHE STRING "https:// origin of the Catherine bug report Worker; empty disables online reports")
target_compile_definitions(cfb_launcher_core PRIVATE CFB_REPORT_SERVICE_URL="${CFB_REPORT_SERVICE_URL}")

# The sidebar's page icons (assets/launcher/icons/*.svg) as a table of byte arrays, page_icons.cpp.
file(GLOB CFB_PAGE_ICONS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/assets/launcher/icons/*.svg)
list(SORT CFB_PAGE_ICONS)
set(CFB_PAGE_ICON_LIST ${CMAKE_BINARY_DIR}/generated/page_icons.txt)
file(CONFIGURE OUTPUT ${CFB_PAGE_ICON_LIST} CONTENT "${CFB_PAGE_ICONS}")
set(CFB_PAGE_ICON_SOURCE ${CMAKE_BINARY_DIR}/generated/page_icon_data.cpp)
add_custom_command(OUTPUT ${CFB_PAGE_ICON_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${CFB_PAGE_ICON_LIST} -DOUTPUT=${CFB_PAGE_ICON_SOURCE} -DSYMBOL=kPageIconFiles
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    DEPENDS ${CFB_PAGE_ICON_LIST} ${CFB_PAGE_ICONS} ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    COMMENT "Embedding the page icons")
target_sources(cfb_launcher_core PRIVATE ${CFB_PAGE_ICON_SOURCE})

# The Xbox controller prompt set (tools/prompts/build_xbox_prompts.py), controller_prompts.cpp.
set(CFB_PROMPT_PACK ${PROJECT_SOURCE_DIR}/assets/controller_prompts/xbox-prompts.cfbp)
set(CFB_PROMPT_LIST ${CMAKE_BINARY_DIR}/generated/controller_prompts.txt)
file(CONFIGURE OUTPUT ${CFB_PROMPT_LIST} CONTENT "${CFB_PROMPT_PACK}")
set(CFB_PROMPT_SOURCE ${CMAKE_BINARY_DIR}/generated/controller_prompt_data.cpp)
add_custom_command(OUTPUT ${CFB_PROMPT_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${CFB_PROMPT_LIST} -DOUTPUT=${CFB_PROMPT_SOURCE} -DSYMBOL=kControllerPromptFiles
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    DEPENDS ${CFB_PROMPT_LIST} ${CFB_PROMPT_PACK} ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    COMMENT "Embedding the controller prompt set")
target_sources(cfb_launcher_core PRIVATE ${CFB_PROMPT_SOURCE})

add_library(cfb_launcher STATIC bug_report_page.cpp controller_prompts_install.cpp gpu_probe_process.cpp host.cpp
    launcher.cpp launcher_pages.cpp
    package_browser.cpp problem_dialog.cpp shift_key.cpp trophy_page.cpp)
target_compile_definitions(cfb_launcher PRIVATE CFB_PORT_VERSION="${CFB_PORT_VERSION}")
target_include_directories(cfb_launcher PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim)
target_link_libraries(cfb_launcher PUBLIC cfb_launcher_core trg_launcher cfb_imgui_sdl)

set_target_properties(cfb_launcher_core cfb_launcher PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb_launcher_core PRIVATE -Wall -Wextra)
target_compile_options(cfb_launcher PRIVATE -Wall -Wextra)
