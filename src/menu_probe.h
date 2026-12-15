/* Which menu is on screen, what its cursor does after each direction step and how long one screen takes to become
 * the next. Read only; the interface probe calls it under its own lock. */
#ifndef CFB_MENU_PROBE_H
#define CFB_MENU_PROBE_H

#include <stddef.h>
#include <stdint.h>

#include "game_timing.h"
#include "timing_validation.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Also in stored transition samples: append only. */
enum {
    CFB_SCREEN_UNKNOWN, CFB_SCREEN_TITLE, CFB_SCREEN_MAIN_MENU, CFB_SCREEN_MODE_SELECT, CFB_SCREEN_ONLINE_MENU,
    CFB_SCREEN_TITLE_MENU, CFB_SCREEN_OPTIONS, CFB_SCREEN_PAUSE, CFB_SCREEN_SAVE_LOAD, CFB_SCREEN_YES_NO,
    CFB_SCREEN_LIST_BOX, CFB_SCREEN_PUZZLE_MENU, CFB_SCREEN_RAPUNZEL_TITLE, CFB_SCREEN_GAME_OVER, CFB_SCREEN_RESULT,
    CFB_SCREEN_RANKING, CFB_SCREEN_LOADING, CFB_SCREEN_SAVING, CFB_SCREEN_PREPARING, CFB_SCREEN_ONLINE_ROOM,
    CFB_SCREEN_STORY, CFB_SCREEN_BABEL, CFB_SCREEN_COLOSSEUM, CFB_SCREEN_VERSUS, CFB_SCREEN_PUZZLE, CFB_SCREENS
};

typedef struct {
    uint64_t base; /* guest address of image offset 0 */
    CfbTimingRead read;
    void *context;
    const char *(*activity)(void); /* the online menu tracking's screen token; NULL: none */
    /* A screen reached from a confirm or cancel: the press and the arrival, `ticks` 30 Hz updates apart. */
    void (*transition)(uint32_t from, uint32_t to, const CfbActionPoint *first, const CfbActionPoint *last,
                       uint32_t ticks);
} CfbMenuProbe;

/* The pad module's player 0 once per engine frame. */
typedef struct {
    CfbActionPoint at;
    uint64_t tick, produced_ns; /* 30 Hz ticks; when the observed states were produced, in frame `produced` */
    uint32_t produced;
    uint32_t confirm; /* newly pressed buttons that can leave a screen */
    uint32_t step;    /* the direction bit pressed or repeated, or 0 */
    int repeat, device; /* device: CFB_UI_INPUT_*, or CFB_UI_INPUTS when unattributed */
} CfbMenuInput;

/* Per device, what became of its direction steps on menu screens. */
typedef struct {
    uint32_t steps, repeats;
    uint32_t moves, wrapped, skipped, paged;           /* confirmed by the selection itself */
    uint32_t limit, transition, menu_state, sideways;  /* legitimately without a move */
    uint32_t unexplained;                              /* no move and no proven reason: never an approval */
    uint32_t unverified;                               /* no move and the menu's limit or state not proven */
    uint32_t held_moves;                               /* a held direction changing the selection on its own */
    uint32_t unobserved, unobserved_sounded;           /* the screen's selection cannot be read */
    uint32_t silent, sound_only;                       /* a move without its sound, a sound without a move */
    uint32_t doubled, opposite, jumped;                /* defects */
    uint32_t repeat_moves, repeat_blocked, repeat_defects;
    uint32_t latencies;
    double latency_sum_ms, latency_max_ms;
} CfbMenuCounters;

const char *cfb_menu_screen_name(uint32_t screen);
const char *const *cfb_menu_screen_names(void);

void cfb_menu_probe_start(const CfbMenuProbe *probe); /* NULL stops */
void cfb_menu_probe_observe(const CfbMenuInput *input);
void cfb_menu_probe_cursor_sound(uint32_t frame, uint64_t now_ns);
/* The title menu routine's call: its table, rows and cursor, and the online tracking's name for the table. */
void cfb_menu_probe_title_menu(const char *token, uint32_t table, int count, int cursor, uint64_t tick);
void cfb_menu_probe_title_screen(uint64_t tick);
uint32_t cfb_menu_probe_screen(void);
void cfb_menu_probe_totals(int device, CfbMenuCounters *out);
size_t cfb_menu_probe_report(char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif
