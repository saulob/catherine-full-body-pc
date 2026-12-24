# The launcher: TRG Launcher (fetched by tools\build.ps1, built from its copy patched with gpu/patches/trg-launcher)
# in a window of its own that is closed before the loader creates the game window.
set(TRG_DIR ${CFB_SOURCE_DIR_trg-launcher})
set(IMGUI_DIR ${PROJECT_SOURCE_DIR}/gpu/third_party/imgui)

# TRG's settings file, platform helpers and HTTPS downloads do not need Dear ImGui.
add_library(trg_core STATIC ${TRG_DIR}/src/settings.cpp ${TRG_DIR}/src/platform.cpp ${TRG_DIR}/src/download.cpp)
target_include_directories(trg_core PUBLIC ${TRG_DIR}/include)
target_compile_definitions(trg_core PRIVATE _CRT_SECURE_NO_WARNINGS)
if (WIN32)
    target_link_libraries(trg_core PRIVATE shell32 ole32 comdlg32 winhttp)
else()
    target_link_libraries(trg_core PRIVATE Threads::Threads)
endif()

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
    crash_session.cpp ${CFB_CRYPTO_SOURCE} dlc_content.cpp exit_game_art.cpp game_translation.cpp no_clothes_models.cpp overlay_modules.cpp prompt_archive.cpp prompt_texture.cpp
    title_screen_art.cpp artwork_text.cpp rapunzel_font.cpp
    localization/ui_text.cpp localization/pt_br_ui_text.cpp
    file_browser.cpp game_files.cpp game_install.cpp game_profile.cpp header_art.cpp incident_report.cpp install_source.cpp online_client.cpp
    online_settings.cpp online_view.cpp options.cpp pad_capture.cpp page_icons.cpp paths.cpp pkg_extract.cpp
    report_history.cpp report_json.cpp report_pending.cpp report_scrubber.cpp session_diagnostics.cpp settings.cpp
    game_process.cpp trophy_content.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_data.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_key.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_pack.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_runtime.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_service.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trophy_store.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_view.cpp ${PROJECT_SOURCE_DIR}/src/trophies/trp_archive.cpp
    ${PROJECT_SOURCE_DIR}/src/trophies/trophy_pt_br.cpp ${CMAKE_BINARY_DIR}/generated/trophy_pt_br_table.cpp)
# The pt-BR trophy names and details (localization/pt-BR/trophies.tsv) as a string.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/localization/pt-BR/trophies.tsv)
file(READ ${PROJECT_SOURCE_DIR}/localization/pt-BR/trophies.tsv CFB_PT_BR_TROPHIES)
configure_file(${PROJECT_SOURCE_DIR}/src/trophies/trophy_pt_br_table.cpp.in ${CMAKE_BINARY_DIR}/generated/trophy_pt_br_table.cpp
               @ONLY)
target_include_directories(cfb_launcher_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src)
# Hashes and ciphers: Windows CNG or OpenSSL. The report history's access list: advapi32. The game process's arguments:
# shell32. The Online page's settings, model and lobby client: cfb_net.
target_link_libraries(cfb_launcher_core PUBLIC trg_core SDL3::SDL3 cfb_keys cfb_startup cfb_game_patches cfb_net PRIVATE ZLIB::ZLIB)
if (WIN32)
    target_link_libraries(cfb_launcher_core PRIVATE bcrypt advapi32 shell32)
else()
    target_link_libraries(cfb_launcher_core PRIVATE OpenSSL::Crypto Threads::Threads ${CMAKE_DL_LIBS})
endif()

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

# Embedded Brazilian Portuguese (pt-BR) translation sheets (localization/pt-BR/sheets/*.json).
file(GLOB CFB_PT_BR_SHEETS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/localization/pt-BR/sheets/*.json)
list(SORT CFB_PT_BR_SHEETS)
set(CFB_PT_BR_LIST ${CMAKE_BINARY_DIR}/generated/pt_br_sheets.txt)
file(CONFIGURE OUTPUT ${CFB_PT_BR_LIST} CONTENT "${CFB_PT_BR_SHEETS}")
set(CFB_PT_BR_SOURCE ${CMAKE_BINARY_DIR}/generated/pt_br_sheet_data.cpp)
add_custom_command(OUTPUT ${CFB_PT_BR_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${CFB_PT_BR_LIST} -DOUTPUT=${CFB_PT_BR_SOURCE} -DSYMBOL=kPtBrSheetFiles
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    DEPENDS ${CFB_PT_BR_LIST} ${CFB_PT_BR_SHEETS} ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    COMMENT "Embedding the pt-BR translation sheets")
target_sources(cfb_launcher_core PRIVATE ${CFB_PT_BR_SOURCE})

# Embedded pt-BR artwork recipes (localization/pt-BR/artwork/*.json), artwork_text.cpp.
file(GLOB CFB_PT_BR_ARTWORK CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/localization/pt-BR/artwork/*.json)
list(SORT CFB_PT_BR_ARTWORK)
set(CFB_PT_BR_ARTWORK_LIST ${CMAKE_BINARY_DIR}/generated/pt_br_artwork.txt)
file(CONFIGURE OUTPUT ${CFB_PT_BR_ARTWORK_LIST} CONTENT "${CFB_PT_BR_ARTWORK}")
set(CFB_PT_BR_ARTWORK_SOURCE ${CMAKE_BINARY_DIR}/generated/pt_br_artwork_data.cpp)
add_custom_command(OUTPUT ${CFB_PT_BR_ARTWORK_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${CFB_PT_BR_ARTWORK_LIST} -DOUTPUT=${CFB_PT_BR_ARTWORK_SOURCE} -DSYMBOL=kPtBrArtworkFiles
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    DEPENDS ${CFB_PT_BR_ARTWORK_LIST} ${CFB_PT_BR_ARTWORK} ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    COMMENT "Embedding the pt-BR artwork recipes")
target_sources(cfb_launcher_core PRIVATE ${CFB_PT_BR_ARTWORK_SOURCE})

# Embedded No Clothes artwork replacements (assets/no_clothes/*), no_clothes_models.cpp.
set(CFB_NO_CLOTHES_ASSETS
    ${PROJECT_SOURCE_DIR}/assets/no_clothes/keitai_image003.dds.zzz1
    ${PROJECT_SOURCE_DIR}/assets/no_clothes/c99_42_gazo.dds.zzz1)
set(CFB_NO_CLOTHES_LIST ${CMAKE_BINARY_DIR}/generated/no_clothes_assets.txt)
file(CONFIGURE OUTPUT ${CFB_NO_CLOTHES_LIST} CONTENT "${CFB_NO_CLOTHES_ASSETS}")
set(CFB_NO_CLOTHES_SOURCE ${CMAKE_BINARY_DIR}/generated/no_clothes_asset_data.cpp)
add_custom_command(OUTPUT ${CFB_NO_CLOTHES_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${CFB_NO_CLOTHES_LIST} -DOUTPUT=${CFB_NO_CLOTHES_SOURCE} -DSYMBOL=kNoClothesAssetFiles
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    DEPENDS ${CFB_NO_CLOTHES_LIST} ${CFB_NO_CLOTHES_ASSETS} ${CMAKE_CURRENT_SOURCE_DIR}/embed_files.cmake
    COMMENT "Embedding the No Clothes assets")
target_sources(cfb_launcher_core PRIVATE ${CFB_NO_CLOTHES_SOURCE})

add_library(cfb_launcher STATIC bug_report_page.cpp controller_assignment.cpp controller_prompts_install.cpp exit_game_install.cpp gpu_probe_process.cpp host.cpp
    launcher.cpp launcher_pages.cpp online_page.cpp
    package_browser.cpp problem_dialog.cpp shift_key.cpp trophy_page.cpp update_config.cpp
    updater/github_release.cpp updater/json.cpp updater/sha256.cpp updater/update_controller.cpp updater/update_job.cpp
    updater/update_paths.cpp updater/update_platform.cpp updater/update_ui.cpp updater/update_zip.cpp updater/version.cpp)
target_compile_definitions(cfb_launcher PRIVATE CFB_PORT_VERSION="${CFB_PORT_VERSION}")
target_include_directories(cfb_launcher PRIVATE ${PROJECT_SOURCE_DIR}/gpu/shim)
target_link_libraries(cfb_launcher PUBLIC cfb_launcher_core trg_launcher cfb_imgui_sdl PRIVATE miniz)

# A headless stand-in for the restarted launcher: it records its arguments and exits (tests/update_helper_tests.cpp,
# and the AppImage update of tests/update_tests.cpp).
add_executable(cfb-update-restart-marker EXCLUDE_FROM_ALL ../tests/update_restart_marker.cpp)
set_target_properties(cfb-update-restart-marker PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if (WIN32)
    set_target_properties(cfb-update-restart-marker PROPERTIES WIN32_EXECUTABLE ON)
    target_link_libraries(cfb-update-restart-marker PRIVATE shell32)
    target_link_options(cfb-update-restart-marker PRIVATE -static)
endif()

if (WIN32)
    # The Windows self-update helper: copied out of the installation and run after the launcher exits, it replaces the
    # release's files; statically linked, so it needs no DLL of the release it is replacing. The AppImage is replaced
    # by the launcher itself (updater/update_platform.cpp).
    add_executable(trg-updater WIN32 updater/helper_main.cpp updater/install_transaction.cpp updater/sha256.cpp
        updater/update_job.cpp updater/update_paths.cpp updater/update_platform.cpp)
    target_include_directories(trg-updater PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(trg-updater PRIVATE shell32)
    # The linker's build id stays, as in the other ports' helpers; only the symbols go.
    target_link_options(trg-updater PRIVATE -static
        "$<$<CONFIG:Release>:-Wl,--strip-all;-Wl,--build-id;-Wl,--no-insert-timestamp>")
    set_target_properties(trg-updater PROPERTIES OUTPUT_NAME "trg-updater" CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
    target_compile_options(trg-updater PRIVATE -Wall -Wextra)
    add_dependencies(cfb_launcher trg-updater)

    # The production helper against isolated installations, a synthetic 0.1.0 to 0.1.1 package and the restart marker.
    add_executable(cfb-update-helper-tests EXCLUDE_FROM_ALL ../tests/update_helper_tests.cpp)
    target_compile_definitions(cfb-update-helper-tests PRIVATE CFB_UPDATER_EXE="$<TARGET_FILE:trg-updater>"
        CFB_MARKER_EXE="$<TARGET_FILE:cfb-update-restart-marker>" CFB_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    add_dependencies(cfb-update-helper-tests trg-updater cfb-update-restart-marker)
    set_target_properties(cfb-update-helper-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_options(cfb-update-helper-tests PRIVATE -Wall -Wextra)
endif()

# Versions, release JSON, SHA-256, ZIP safety, staging, jobs and rollback; no network.
add_executable(cfb-update-tests EXCLUDE_FROM_ALL ../tests/update_tests.cpp update_config.cpp
    updater/github_release.cpp updater/install_transaction.cpp updater/json.cpp updater/sha256.cpp
    updater/update_job.cpp updater/update_paths.cpp updater/update_platform.cpp updater/update_zip.cpp updater/version.cpp)
target_include_directories(cfb-update-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(cfb-update-tests PRIVATE CFB_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    CFB_PORT_VERSION="${CFB_PORT_VERSION}" CFB_UPDATER_SRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(cfb-update-tests PRIVATE cfb_launcher_core miniz $<$<BOOL:${WIN32}>:shell32>)
set_target_properties(cfb-update-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-update-tests PRIVATE -Wall -Wextra)
if (NOT WIN32)
    target_compile_definitions(cfb-update-tests PRIVATE CFB_MARKER_EXE="$<TARGET_FILE:cfb-update-restart-marker>")
    add_dependencies(cfb-update-tests cfb-update-restart-marker)
endif()

# Update failures against a scripted loopback HTTP server: 504, dropped connections, stalls, redirects and retries.
add_executable(cfb-update-network-tests EXCLUDE_FROM_ALL ../tests/update_network_tests.cpp
    updater/github_release.cpp updater/install_transaction.cpp updater/json.cpp updater/sha256.cpp
    updater/update_controller.cpp updater/update_job.cpp updater/update_paths.cpp updater/update_platform.cpp
    updater/update_zip.cpp updater/version.cpp)
target_include_directories(cfb-update-network-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(cfb-update-network-tests PRIVATE CFB_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(cfb-update-network-tests PRIVATE trg_core miniz)
if (WIN32)
    target_link_libraries(cfb-update-network-tests PRIVATE shell32 ws2_32)
    target_compile_definitions(cfb-update-network-tests PRIVATE CFB_UPDATER_EXE="$<TARGET_FILE:trg-updater>"
        CFB_MARKER_EXE="$<TARGET_FILE:cfb-update-restart-marker>")
    add_dependencies(cfb-update-network-tests trg-updater cfb-update-restart-marker)
endif()
set_target_properties(cfb-update-network-tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb-update-network-tests PRIVATE -Wall -Wextra)

set_target_properties(cfb_launcher_core cfb_launcher PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(cfb_launcher_core PRIVATE -Wall -Wextra)
target_compile_options(cfb_launcher PRIVATE -Wall -Wextra)
