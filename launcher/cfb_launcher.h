/* The launcher, called by the loader before the guest and the game window exist. */
#ifndef CFB_LAUNCHER_H
#define CFB_LAUNCHER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 when the graphics system can run the game. Otherwise 0, with what is wrong and what to do about it in the buffers. */
typedef int (*CfbGraphicsCheck)(char *cause, size_t cause_size, char *advice, size_t advice_size);

typedef struct {
    const char *app0;          /* prepared game folder (/app0) */
    const char *image_dir;     /* folder with boot.bin and image.json */
    const char *user_dir;      /* user data; cfb.ini lives here unless settings_file is set */
    const char *settings_file; /* NULL: <user_dir>/cfb.ini */
    const char *logs_dir;      /* NULL when unknown */
    int skip_once;             /* --cfb-skip-launcher: do not show it unless the game files are not ready */
    int force_show;            /* --launcher: show it even when "Show this launcher" is off, like holding Shift */
    CfbGraphicsCheck check_graphics; /* NULL: Play does not check; see cfb_check_vulkan */
    const char *session_log;   /* this run's log, NULL without one: the previous session is the one before it */
    const char *launcher_renderer; /* --launcher-renderer: "auto" or "software"; NULL is "auto". Only the launcher's own
                                    * windows of this run; never saved */
    int game_process;              /* Windows: with Allow overlay programs on, Play starts the game as a process of its own */
} CfbLauncherConfig;

/* 1 when `value` is a --launcher-renderer value. */
int cfb_launcher_renderer_known(const char *value);

/* NULL asks for the default, which is relative to the executable (launcher/paths.h). */
typedef struct {
    const char *boot;
    const char *app0;
    const char *user_dir;
    const char *logs_dir;
} CfbPathRequest;

typedef struct {
    char boot[4096];
    char app0[4096];
    char image_dir[4096];
    char user_dir[4096];
    char logs_dir[4096];
    char error[512]; /* why the paths cannot be used, when it is known (CFB_GAME_BUILD) */
} CfbPaths;

/* 0 when the executable's folder is unknown, a path does not fit or CFB_GAME_BUILD cannot be used. */
int cfb_resolve_paths(const CfbPathRequest *request, CfbPaths *paths);

/* 1 when the settings file keeps the logs of normal sessions (detailed_logging; 1 by default). */
int cfb_detailed_logging(const char *settings_file);

/* The PS4 system language for the saved Text language (text_language): 1 (English US) by default. */
int cfb_text_language(const char *settings_file);
/* 1 when the saved Text language is Portuguese (Brazil) (pt-BR). */
int cfb_text_language_is_pt_br(const char *settings_file);

/* The cfb_resolutions index of the saved Render resolution (render_resolution): 0 (Native) by default. */
int cfb_render_resolution(const char *settings_file);

/* 1 when Skip Intro is on (skip_intro; off by default). */
int cfb_skip_intro(const char *settings_file);
/* 1 when Remove Cutscene Borders is on (remove_cutscene_borders; off by default). */
int cfb_remove_cutscene_borders(const char *settings_file);
/* 1 when No Clothes is on (no_clothes; off by default). */
int cfb_no_clothes_setting(const char *settings_file);

/* The label of the saved Frame rate (frame_rate): 30 FPS (Original) by default or for an unknown value. */
const char *cfb_frame_rate_label(const char *settings_file);
/* The saved Frame rate in frames a second: 30 by default, 0 for Unlimited. */
int cfb_frame_rate_requested(const char *settings_file);
/* The engine rate the saved Frame rate asks for: 30 for the original, 60 to 240 for the whole engine at that rate around
 * the 30 Hz authored timing, 0 for a choice that cannot start the game (Unlimited). */
int cfb_frame_rate_engine_hz(const char *settings_file);

/* 1 when Enable DLC Content is on (enable_dlc_content; off by default) and the boot image's build has the verified
 * built-in content; logs the decision. */
int cfb_dlc_content(const char *settings_file, const char *image_dir);

/* Resolves the Controller prompts setting (controller_prompts) against the connected controller and, for Xbox prompts,
 * serves the game's prompt art and words from verified in-memory archive overlays. Before the guest starts only; the
 * original files are used whenever any replacement cannot be verified. `build_label` is NULL for an unsupported
 * build. 1 when Xbox prompts are installed. */
int cfb_controller_prompts_install(const char *settings_file, const char *app0, const char *build_label);
/* The prompt style that start chose: 1 Xbox, 0 PlayStation. */
int cfb_controller_prompts_xbox(void);

/* Exit Game's label (launcher/exit_game_art.h): composes it from the player's own English menu atlas and serves the
 * title scene model of the text language with it through a verified in-memory overlay of data/Model.cpk, which also
 * carries the pt-BR artwork; with `label` 0 only that artwork is composed. Before the guest starts only; a file that is
 * not the supported game's drops the module reading it. 1 when the label is installed. */
int cfb_exit_game_art_install(const char *settings_file, const char *app0, int label);

/* 1 once the launcher wrote unsupported-build diagnostics to this run's log: the log is then kept. */
int cfb_launcher_keep_log(void);

/* Who provides an import ("NID#library") in the host runtime, for the unsupported-build diagnostics. The loader sets
 * read-only lookups before the launcher runs; without them host coverage is reported as not evaluated. symbol gives
 * the name src/import_names.inc records for an import of the supported build, NULL for any other. */
enum { CFB_IMPORT_NONE, CFB_IMPORT_HOST, CFB_IMPORT_VIDEO_CORE };
typedef int (*CfbImportProvider)(const char *name, int is_data);
typedef const char *(*CfbImportSymbol)(const char *name);
void cfb_set_import_registry(CfbImportProvider provider, CfbImportSymbol symbol);

/* The folder holding this run's log: the log_file's parent when one is given, else logs_dir. 0 when
 * neither yields a path. */
int cfb_logs_directory(const char *logs_dir, const char *log_file, char *out, size_t size);

/* An CfbGraphicsCheck: 1 when Vulkan can run the renderer. Otherwise logs why and returns 0. It asks again on every call
 * until it succeeds, so a driver installed meanwhile is found. */
int cfb_check_vulkan(char *cause, size_t cause_size, char *advice, size_t advice_size);

/* Builds boot.bin and image.json in `out` from the prepared game folder `app0` (UTF-8 paths). 0 on success; otherwise 1
 * and the reason in `error`. */
int cfb_build_boot_image(const char *app0, const char *out, char *error, size_t error_size);

typedef struct {
    const char *label;
    const char *key; /* the build's executable family, which keys its verified patch sites */
    const char *folder; /* "CUSA14836-1.00" */
} CfbGameBuild;

/* The supported game build a boot image folder was built from (its image.json); 0 when it is not one. */
int cfb_game_build(const char *image_dir, CfbGameBuild *build);
int cfb_game_image_fingerprint(const void *image, size_t size, char out[65]);

/* The one readiness check (launcher/game_files.h): 1 when the prepared game and its boot image are a supported,
 * complete installation; otherwise 0 and the reason in `detail`. */
int cfb_check_game(const char *app0, const char *image_dir, char *detail, size_t detail_size);

/* Developer/diagnostic CLI: installs `package` into the folders of `app0` and `image_dir` (the same installer the
 * launcher runs). 0 on success; otherwise 1 and a message in `detail`. */
int cfb_install_game(const char *package, const char *app0, const char *image_dir, char *detail, size_t detail_size);

typedef enum {
    CFB_LAUNCHER_PLAY = 0,
    CFB_LAUNCHER_QUIT = 1,
    CFB_LAUNCHER_BLOCKED = 2,
    CFB_LAUNCHER_GAME_STARTED = 3 /* game_process: the game process exists, suspended; this process ends */
} CfbLauncherResult;

/* Resumes the game process Play created (CFB_LAUNCHER_GAME_STARTED). 0 when there is none or it could not start; it is
 * ended then. */
int cfb_resume_game_process(void);

/* Shows the launcher when its rules say so (game files not ready, "Show this launcher" on, or Shift held) and returns
 * once the player pressed Play or quit. Returns CFB_LAUNCHER_PLAY at once when it is not shown.
 * While check_graphics fails, Play is refused: the launcher says why and stays open. A launcher that is not shown
 * explains in a window of its own and returns CFB_LAUNCHER_BLOCKED.
 * With game_process and Allow overlay programs on, Play creates the game process instead and returns
 * CFB_LAUNCHER_GAME_STARTED; when it cannot be created, the launcher stays open with the reason. */
CfbLauncherResult cfb_launcher_run(const CfbLauncherConfig *config);

#ifdef __cplusplus
}
#endif

#endif
