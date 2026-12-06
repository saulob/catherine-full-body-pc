/* Interface between the loader/runtime and the video core (shadPS4-derived, gpu/shim/cfbgpu.cpp). */
#ifndef CFBGPU_H
#define CFBGPU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const char *title;          /* window title */
    const char *serial;         /* CUSA id, names the pipeline cache */
    const char *user_dir;       /* user folder: the pipeline cache lives in its cache folder */
    const char *settings_file;  /* cfb.ini */
    uint32_t sdk_version;       /* from the eboot's procparam */
    uint32_t psf_attributes;    /* param.sfo ATTRIBUTE */
    int32_t width, height;      /* initial window size */
} CfbGpuConfig;
/* 1 when a video core is linked in, 0 for the stub. */
int cfbgpu_available(void);
/* Registers kernel event queues (needed with or without graphics). */
void cfbgpu_register_kernel(void);
/* The video core's import symbols alone, once: no service thread, window or device. */
void cfbgpu_register_symbols(void);
/* Creates window, Vulkan device, presenter and GPU command processor; 0 on success. */
int cfbgpu_init(const CfbGpuConfig *config);
/* Function for an imported NID ("NID#lib"), or 0 when the video core does not provide it. */
uintptr_t cfbgpu_resolve(const char *scoped_nid);
/* Called first by the loader's fault handler: 1 when a GPU page-tracking fault was handled. */
int cfbgpu_handle_fault(void *context, void *address);
void cfbgpu_dump_guest_writes(void *context);
/* Fatal fault: marks the pipeline cache when the faulting thread is a pipeline warm-up thread. */
void cfbgpu_note_fatal_fault(void);
/* Number of symbols registered by the video core (diagnostics). */
unsigned cfbgpu_symbol_count(void);
/* The game window's HWND on Windows; NULL before cfbgpu_init. */
void *cfbgpu_native_window(void);
/* Exit Game: asks the window thread to close the window the way the player's own close does (the log, the online
 * session and the process end are the same), once no save data is mounted. 1 for the first request, 0 for later ones or
 * without a window. */
int cfbgpu_request_close(void);
/* Frames presented so far, read without locks (the hang watchdog). */
uint64_t cfbgpu_presented_frames(void);
/* VideoOut vblanks so far: the guest clock keeps running when the engine stops. */
uint64_t cfbgpu_vblank_count(void);
/* The engine rate the patched game runs at, set before the guest starts: 30 keeps the original 60 Hz vblank, 60 to 240
 * set the vblank to that rate (the game then flips every vblank). */
void cfbgpu_set_engine_rate(int engine_hz);
uint64_t cfbgpu_rendered_frames(void);
void cfbgpu_timing_summary(char *out, size_t size, int engine_target);
/* Keyboard text entry and list selection drawn by the video core; begin returns 0 without a window.
 * text poll: 0 typing, 1 confirmed, 2 cancelled. choice poll: -1 open, -2 cancelled, else the index. */
int cfbgpu_text_input_begin(const char *initial_utf8, const char *prompt_utf8);
int cfbgpu_text_input_poll(char *out_utf8, uint64_t size);
int cfbgpu_choice_begin(const char *title, const char *const *items, const char *const *images, int count, int focus);
int cfbgpu_choice_poll(void);
/* The choice list reads PS4 pad button bits from this callback every frame while it is open. */
void cfbgpu_choice_set_input(uint32_t (*buttons)(void));
/* 1 while a game dialog is open: the game's pad input should be held neutral. */
int cfbgpu_ui_captures_input(void);
/* A trophy just earned, for the in-game notice (a TrophyNoticeSink, src/trophies/trophy_runtime.h): returns at once,
 * the icon is read on a thread of its own. Nothing is shown when Trophy notifications is off. */
void cfbgpu_trophy_notice(int id, int grade, const char *name_utf8, const char *icon_path_utf8);
/* The engine's own frame state (src/engine_probe.h), read without locks by the present thread every vblank and by the
 * readouts. `sample` returns 0 when it cannot be read; it must never block or fault. */
typedef struct {
    uint32_t frame_count, flags, buffer;
    int labels_valid;
    uint32_t labels[2];
    uint64_t label_addresses[2];
} CfbGpuEngineSample;
void cfbgpu_set_engine_probe(int (*sample)(CfbGpuEngineSample *out));
typedef struct CfbGpuMorphSample {
    uint64_t descriptor, vertices, written_bytes, binding;
} CfbGpuMorphSample;
int cfbgpu_note_native_morph(const CfbGpuMorphSample *sample);
/* Above 30 FPS: the DEBUG_SAULO timing line the present thread logs every 10 seconds. */
void cfbgpu_set_timing_report(int (*report)(double seconds, char *line, size_t size));
#ifdef __cplusplus
}
#endif
#endif
