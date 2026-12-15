/* Interface timing for TIMING VALIDATION: the menu pad repeat, the shared tween and the counted interface animations,
 * each as its drawn property shows it (scale, alpha, visibility, progress), timed from the observation thunks at any
 * engine rate, so a 30 FPS session records the baseline the higher rates are compared with. */
#ifndef CFB_INTERFACE_PROBE_H
#define CFB_INTERFACE_PROBE_H

#include <stddef.h>
#include <stdint.h>

#include "game_timing.h"
#include "menu_probe.h"
#include "timing_validation.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The samples' condition: a stored sample of another schema measured something else and is never compared. The
 * entries whose measurement changed since carry their own revision, so only their stored groups are discarded:
 * REVISED for menu input, the Autoplay slides and the dialog's automatic close, SCREENS for those keyed by the
 * screens they ran between. */
#define CFB_UI_SCHEMA 2u
#define CFB_UI_SCHEMA_REVISED 3u
#define CFB_UI_SCHEMA_SCREENS 4u

/* The metrics, as the samples' action: stable, also in the stored baseline. */
enum {
    CFB_UI_METRIC_PAD_DELAY = 1, CFB_UI_METRIC_PAD_INTERVAL = 2,
    CFB_UI_METRIC_TWEEN = 0x10, /* + the caller's index among the tween's eleven callers */
    CFB_UI_METRIC_TWEEN_OTHER = 0x1f,
    CFB_UI_METRIC_DIALOG_INPUT = 0x20, CFB_UI_METRIC_DIALOG_OPEN = 0x21, CFB_UI_METRIC_DIALOG_CLOSE = 0x22,
    CFB_UI_METRIC_DIALOG_AUTO_CLOSE = 0x23, CFB_UI_METRIC_POPUP_OPEN = 0x24,
    CFB_UI_METRIC_AUTOPLAY_PULSE = 0x30, CFB_UI_METRIC_AUTOPLAY_BLINK = 0x31, CFB_UI_METRIC_AUTOPLAY_SLIDE_IN = 0x32,
    CFB_UI_METRIC_AUTOPLAY_SLIDE_OUT = 0x33, CFB_UI_METRIC_AUTOPLAY_BANNER = 0x34, CFB_UI_METRIC_TUTORIAL = 0x35,
    CFB_UI_METRIC_FADE_IN = 0x40, CFB_UI_METRIC_FADE_OUT = 0x41, CFB_UI_METRIC_OPTIONS_PULSE = 0x42,
    CFB_UI_METRIC_OPTIONS_GLOW = 0x43, CFB_UI_METRIC_TITLE_INTRO = 0x44, CFB_UI_METRIC_TITLE_EXIT = 0x45,
    CFB_UI_METRIC_SAVING = 0x46, CFB_UI_METRIC_SAVE_ROW = 0x47,
    CFB_UI_METRIC_TRANSITION = 0x50,
    CFB_UI_METRIC_MAP_WALK = 0x60,
};

/* The pad repeat samples' variant: where the held direction came from. */
enum { CFB_UI_INPUT_DPAD = 0, CFB_UI_INPUT_STICK = 1, CFB_UI_INPUT_KEYBOARD = 2, CFB_UI_INPUTS = 3 };
/* runtime_pad_take_direction_sources: the pad's direction bits (0x10..0x80) once per source, shifted by it. */
enum { CFB_PAD_SOURCE_DPAD = 0, CFB_PAD_SOURCE_STICK = 8, CFB_PAD_SOURCE_KEYBOARD = 16, CFB_PAD_SOURCE_SCRIPT = 24 };

/* The system sounds the menus play: the cursor's marks a cursor that moved. */
enum { CFB_UI_SOUND_DECIDE = 0xbb9, CFB_UI_SOUND_CURSOR = 0xbba, CFB_UI_SOUND_CANCEL = 0xbbb, CFB_UI_SOUND_PAGE = 0xbd3 };

typedef struct {
    uint64_t base; /* guest address of image offset 0 */
    CfbTimingRead read;
    void *context;
    uint64_t (*now_ns)(void);
    uint64_t (*rendered_frames)(void); /* may be NULL */
    /* NULL: cfb_validation_record and cfb_validation_reject */
    CfbSampleReason (*record)(const CfbActionSample *sample);
    void (*reject)(CfbTimingBehavior behavior, CfbSampleReason reason);
    uint64_t framework;                 /* guest address of the framework (its frame count at +0xc), or 0 */
    uint64_t (*logic_ticks)(void);      /* the interface's 30 Hz ticks so far; NULL: one an engine frame */
    uint32_t (*direction_sources)(void); /* NULL: a direction in the pad's buttons is the D-pad's, else the stick's */
    const char *(*activity)(void);       /* the online menu tracking's screen token; NULL: none */
} CfbInterfaceProbe;

/* Starts measuring (NULL stops) and gives TIMING VALIDATION the named interface behaviors. */
void cfb_interface_probe_start(const CfbInterfaceProbe *probe);
/* The CfbUiObserver the loader registers. */
CFB_GUEST_ABI void cfb_interface_observed(uint64_t object, uint32_t kind, uint64_t detail);
/* Samples recorded and rejected since the start, for the reports. */
void cfb_interface_probe_counts(uint64_t *recorded, uint64_t *rejected);
/* The periodic lines for what was observed since the previous call, one per group with activity; one caller thread. */
size_t cfb_interface_probe_report(double seconds, char *out, size_t size);
/* The named behaviors the final report lists. */
const CfbNamedTiming *cfb_interface_catalog(size_t *count);
/* What the session showed of a catalog entry, for the final report: the CfbNamedActivityFn it registers. */
void cfb_interface_probe_activity(size_t entry, CfbNamedActivity *out);
/* The final report's menu navigation section. */
size_t cfb_interface_probe_navigation(char *out, size_t size);
/* The title menu routine ran: the online tracking's name of its table (or NULL), rows and cursor. */
void cfb_interface_title_menu(const char *token, uint32_t table, int count, int cursor);

#ifdef __cplusplus
}
#endif

#endif
