#include "menu_probe.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "interface_probe.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

enum {
    kTaskManager = 0xb3ce08, kTaskNodes = 256, kTaskName = 32,
    kGameFlags = 0xb3cce8, kTables = 0xb5e0f8, kOptionRows = 0x593fc0, kSaveMenuClass = 0x83a730,
    kFreshTicks = 2, kTriggerTicks = 90, kSettleTicks = 3, kAnswerFrames = 2, kAnswerTicks = 2, kSounds = 4, kPairs = 48,
    kUp = 0x10, kDown = 0x40,
};
static const uint64_t kLongestTransitionNs = 5000000000ull;

enum {
    TASK_OPTIONS, TASK_SAVE, TASK_YES_NO, TASK_LIST, TASK_PAUSE, TASK_GAME_OVER, TASK_PANEL_OVER, TASK_PUZZLE_MENU,
    TASK_RANKING, TASK_PUZZLE_RANKING, TASK_RESULT, TASK_RAPUNZEL_TITLE, TASK_PANEL, TASK_MATCH_STOP, TASKS
};
static const char *const kTaskNames[TASKS] = {
    "ConfigMenuFB", "SaveLoadMenu", "Yes/No List Box", "Default List Box", "PauseMenu", "rapunzel_game_over",
    "pzl_panel_gm_over", "rpzl_menu", "rpzl_ranking", "puzzle ranking", "rapunzel_result", "rapunzel_title", "pzl_panel",
    "adhoc matching stop",
};
static const char *const kScreenNames[CFB_SCREENS] = {
    "unknown", "title", "main_menu", "mode_select", "online_menu", "title_submenu", "options", "pause", "save_load",
    "yes_no_dialog", "list_box", "puzzle_menu", "rapunzel_title", "game_over", "results", "ranking", "loading",
    "saving", "preparing", "online_room", "story", "babel", "colosseum", "versus", "puzzle",
};

/* How a list treats a step past its end; LIST_WRAPS also passes over disabled rows, LIST_EDGE ignores repeats and
 * LIST_UNUSED takes no direction. */
enum { LIST_WRAPS, LIST_RING, LIST_WRAPS_ON_PRESS, LIST_COMPONENT, LIST_EDGE, LIST_UNUSED };

typedef struct {
    int valid, kind, blocked;
    int unproven;                  /* a step without a move cannot be judged */
    int single, dpad_only, scrolls; /* scrolls: a held direction is changing the selection by itself */
    int32_t index, count, most;    /* count 0: unknown; most: the larger count it may have, or 0 */
    uint32_t flags, next, prev, page;
} Cursor;

typedef struct {
    int pending, repeat, device, sounded;
    uint32_t screen, bit, frame;
    uint64_t ns, sound_ns, tick;
    Cursor before;
} Step;

typedef struct {
    uint32_t visits, unanswered_sounds, free_moves;
    uint32_t changes, variant; /* the latest selection change and its submenu */
    int32_t previous, current;
} ScreenStats;

typedef struct {
    uint32_t from, to, count, timed, via_loading, interrupted, automatic;
    int32_t from_cursor, to_cursor;
    double last_ms, longest_ms, auto_ms, load_ms;
} Pair;

static struct {
    CfbMenuProbe probe;
    int active, seen;
    uint32_t screen, variant;
    uint64_t screen_tick;
    Cursor cursor;
    struct { int valid, count, cursor; uint32_t screen, table; uint64_t tick; } title;
    struct { int valid; uint64_t tick; } title_screen;
    Step step, moved; /* moved: the latest step that moved, for a second move it must not make */
    uint64_t scroll_tick;
    struct { uint32_t frame; uint64_t ns; } sounds[kSounds];
    unsigned sound_count;
    struct { int valid; CfbActionPoint at; uint64_t tick; } trigger;
    struct { int valid, timed, loading; uint32_t from; int32_t cursor; CfbActionPoint at; uint64_t tick, load_ns; } leaving;
    struct { int valid, timed, loading; uint32_t from, to; int32_t from_cursor, to_cursor;
             CfbActionPoint first, last; uint64_t first_tick, tick, load_ns; } arrival;
    CfbMenuCounters counters[CFB_SCREENS][CFB_UI_INPUTS + 1];
    ScreenStats screens[CFB_SCREENS];
    Pair pairs[kPairs];
    unsigned pair_count, pair_overflow;
    uint64_t unreadable_tasks;
    uint64_t task[TASKS], task_tick; /* the found tasks' user objects */
} m;

const char *cfb_menu_screen_name(uint32_t screen) { return kScreenNames[screen < CFB_SCREENS ? screen : 0]; }

const char *const *cfb_menu_screen_names(void) { return kScreenNames; }

void cfb_menu_probe_start(const CfbMenuProbe *probe) {
    memset(&m, 0, sizeof(m));
    if (!probe || !probe->read) return;
    m.probe = *probe;
    m.active = 1;
}

uint32_t cfb_menu_probe_screen(void) { return m.screen; }

static int read_at(uint64_t address, void *out, size_t size) {
    return address && m.probe.read(address, out, size, m.probe.context);
}

static uint64_t read_u64(uint64_t address) {
    uint64_t value = 0;
    return read_at(address, &value, sizeof(value)) ? value : 0;
}

static int32_t read_i32(uint64_t address) {
    int32_t value = 0;
    return read_at(address, &value, sizeof(value)) ? value : 0;
}

static uint8_t read_u8(uint64_t address) {
    uint8_t value = 0;
    return read_at(address, &value, sizeof(value)) ? value : 0;
}

/* The task list as the game's own lookup by name walks it; each found task's user object. */
static void find_tasks(uint64_t *object) {
    memset(object, 0, TASKS * sizeof(*object));
    const uint64_t manager = read_u64(m.probe.base + kTaskManager);
    if (!manager) {
        ++m.unreadable_tasks;
        return;
    }
    uint64_t node = read_u64(manager + 0x18);
    for (int i = 0; node && i < kTaskNodes; ++i, node = read_u64(node + 0x30)) {
        const uint64_t holder = read_u64(node + 0x18);
        const uint64_t task = holder ? read_u64(holder + 8) : 0;
        char name[kTaskName];
        if (!task || !read_at(task + 0x18, name, sizeof(name))) continue;
        name[kTaskName - 1] = 0;
        for (int k = 0; k < TASKS; ++k)
            if (!strcmp(name, kTaskNames[k])) object[k] = read_u64(task + 0x10);
    }
}

static int title_fresh(uint64_t tick) { return m.title.valid && tick - m.title.tick <= kFreshTicks; }

static uint32_t activity_screen(const char *token, int puzzle) {
    static const struct { const char *token; uint32_t screen; int in_puzzle; } kTokens[] = {
        {"loading", CFB_SCREEN_LOADING, 0}, {"saving", CFB_SCREEN_SAVING, 0}, {"results", CFB_SCREEN_RESULT, 0},
        {"story", CFB_SCREEN_STORY, 1}, {"babel", CFB_SCREEN_BABEL, 1}, {"colosseum", CFB_SCREEN_COLOSSEUM, 1},
        {"ranking", CFB_SCREEN_RANKING, 1}, {"waiting", CFB_SCREEN_ONLINE_ROOM, 1},
        {"preparing", CFB_SCREEN_PREPARING, 1}, {"versus_", CFB_SCREEN_VERSUS, 1},
    };
    for (size_t i = 0; token && i < COUNT(kTokens); ++i) {
        const size_t length = strlen(kTokens[i].token);
        const int prefix = kTokens[i].token[length - 1] == '_';
        if (prefix ? strncmp(token, kTokens[i].token, length) : strcmp(token, kTokens[i].token)) continue;
        return puzzle && kTokens[i].in_puzzle ? CFB_SCREEN_PUZZLE : kTokens[i].screen;
    }
    return puzzle ? CFB_SCREEN_PUZZLE : CFB_SCREEN_UNKNOWN;
}

static uint32_t identify(const uint64_t *object, uint64_t tick, uint32_t *variant) {
    *variant = 0;
    if (object[TASK_YES_NO]) return CFB_SCREEN_YES_NO;
    if (object[TASK_OPTIONS]) {
        /* The page and its category tab. */
        *variant = (uint32_t)read_i32(object[TASK_OPTIONS] + 4) |
                   (uint32_t)read_i32(object[TASK_OPTIONS] + 8) << 8;
        return CFB_SCREEN_OPTIONS;
    }
    if (object[TASK_SAVE]) return CFB_SCREEN_SAVE_LOAD;
    if (object[TASK_LIST]) return CFB_SCREEN_LIST_BOX;
    /* The pause task outlives the menu: state 3 is the menu shown. */
    if (object[TASK_PAUSE] && read_u8(object[TASK_PAUSE] + 0x34c) == 3) {
        *variant = read_u8(object[TASK_PAUSE] + 0x340);
        return CFB_SCREEN_PAUSE;
    }
    if (object[TASK_GAME_OVER] || object[TASK_PANEL_OVER]) return CFB_SCREEN_GAME_OVER;
    if (object[TASK_PUZZLE_MENU]) return CFB_SCREEN_PUZZLE_MENU;
    if (object[TASK_RANKING]) {
        /* The initial being entered. */
        *variant = read_u8(object[TASK_RANKING] + 0x48);
        return CFB_SCREEN_RANKING;
    }
    if (object[TASK_PUZZLE_RANKING]) return CFB_SCREEN_RANKING;
    if (object[TASK_RESULT]) return CFB_SCREEN_RESULT;
    if (object[TASK_RAPUNZEL_TITLE]) return CFB_SCREEN_RAPUNZEL_TITLE;
    if (title_fresh(tick)) {
        *variant = m.title.table;
        return m.title.screen;
    }
    if (m.title_screen.valid && tick - m.title_screen.tick <= kFreshTicks) return CFB_SCREEN_TITLE;
    return activity_screen(m.probe.activity ? m.probe.activity() : NULL, object[TASK_PANEL] != 0);
}

/* The game's generic cursor: flags (1 wraps, 2 not on a repeat), index +8, rows +0x18, direction masks +0x1c on. */
static void read_component(uint64_t at, Cursor *c) {
    uint32_t words[11];
    if (!at || !read_at(at, words, sizeof(words))) return;
    c->kind = LIST_COMPONENT;
    c->flags = words[0];
    c->index = (int32_t)words[2];
    c->count = (int32_t)words[6];
    c->next = words[7];
    c->prev = words[8];
    c->page = words[9] | words[10];
    c->valid = c->count > 0 && c->count <= 1000 && c->index >= 0 && c->index < c->count;
}

/* The rows of a category the page shows: each category's records, and per page whether a record is hidden. */
static int32_t option_rows(int32_t page, int32_t category) {
    static const struct { uint8_t first, count; } kCategories[] = {{0, 2}, {2, 2}, {4, 3}, {7, 5}, {12, 1}};
    if (category < 0 || category >= (int32_t)COUNT(kCategories) || page < 0 || page > 6) return 0;
    int32_t rows = 0;
    for (int i = 0; i < kCategories[category].count; ++i) {
        uint8_t state;
        const uint64_t record = (uint64_t)(kCategories[category].first + i) * 0x14;
        if (!read_at(m.probe.base + kOptionRows + record + 0xc + (uint32_t)page, &state, 1)) return 0;
        rows += state != 2;
    }
    return rows;
}

static void read_options(uint64_t at, Cursor *c) {
    c->kind = LIST_RING;
    c->count = option_rows(read_i32(at + 4), read_i32(at + 8));
    c->valid = read_at(at + 0x10, &c->index, 4) && c->index >= 0 && c->index < (c->count ? c->count : 1000);
    c->blocked = read_i32(at + 0xc) != 4;
}

static void read_pause(uint64_t at, int stopping, Cursor *c) {
    const uint8_t state = read_u8(at + 0x340);
    c->blocked = read_u8(at + 0x34d) != 1;
    c->unproven = stopping || read_u8(at + 0x10) != 0; /* only player 0's pad is observed */
    if (state) {
        /* Its three later states: two choices, moved by a press only. */
        if (state > 3) return;
        c->kind = LIST_EDGE;
        c->count = 2;
        c->valid = read_at(at + (state == 1 ? 0x344 : 0x348), &c->index, 4) && c->index >= 0 && c->index <= 1;
        return;
    }
    /* Four rows without the mode byte and with the game's flag 0x202; five otherwise. */
    const uint8_t mode = read_u8(at + 0x11);
    const uint64_t flags_at = read_u64(m.probe.base + kGameFlags);
    uint32_t flags = 0;
    const int known = mode || (flags_at && read_at(flags_at + 0x9858, &flags, 4));
    c->kind = LIST_WRAPS_ON_PRESS;
    c->index = read_u8(at + 0x18);
    c->count = !known || (!mode && (flags & 4)) ? 4 : 5;
    c->most = known ? 0 : 5;
    c->valid = c->index < (known ? c->count : 5);
}

/* The list box's widget: a ring over its items, on the D-pad's repeat word; `skips`: a Yes/No list, which passes a
 * disabled item once. */
static void read_list(uint64_t at, int skips, Cursor *c) {
    const uint64_t widget = read_u64(at + 0x18);
    if (!widget) return;
    const int32_t index = (int32_t)((uint32_t)read_i32(widget + 0x28) + (uint32_t)read_i32(widget + 0x2c));
    const int32_t count = read_i32(widget + 0x58);
    if (count <= 0 || count > 1000 || index < 0 || index >= count) return;
    c->kind = skips && read_u8(at + 0x46) ? LIST_WRAPS : LIST_RING;
    c->index = index;
    c->count = count;
    c->valid = 1;
    c->dpad_only = 1;
    c->blocked = read_i32(at + 8) != 1 || !(read_u8(widget + 0x10) & 1) || (read_u8(at + 0xc) & 4) != 0;
    c->unproven = read_i32(at + 0x10) != 0;
    if (c->kind != LIST_WRAPS) return;
    int32_t enabled = 0;
    uint64_t node = read_u64(widget + 0x48);
    for (int32_t i = 0; node && i < count; ++i, node = read_u64(node + 0x30))
        enabled += read_i32(read_u64(node + 0x18) + 0xc) != 0;
    c->single = enabled == 1;
}

/* Twenty slots, five shown: the scroll and the shown row. A held repeat stops at the ends; left and right page. */
static void read_save(uint64_t at, Cursor *c) {
    if (read_u64(at) != m.probe.base + kSaveMenuClass) return;
    const uint8_t scroll = read_u8(at + 0xb74), row = read_u8(at + 0xa0c);
    if (scroll > 15 || row > 4) return;
    c->kind = LIST_WRAPS_ON_PRESS;
    c->index = scroll + row;
    c->count = 20;
    c->page = 0xa0;
    c->valid = 1;
    for (int i = 0; i < 5; ++i) {
        const uint8_t shown = read_u8(at + 0x618 + (uint64_t)i * 0xa0);
        if (shown != 0 && shown != 2 && shown != 6) c->blocked = 1; /* a row is still animating */
    }
    if (read_u8(at + 0xb40) == 3) c->blocked = 1; /* its own dialog holds the input */
    c->unproven = read_u8(at + 0x10) != 7 || read_u8(at + 0x11) != 1;
}

/* The ranking's name entry: up and down turn the initial through the alphabet; half a second held, on its own. */
static void read_initials(uint64_t at, Cursor *c) {
    int16_t position;
    if (!read_at(at + 0x48, &position, 2) || position < 0 || position > 4) return;
    c->dpad_only = 1;
    c->next = kUp;
    c->prev = kDown;
    c->blocked = read_i32(at + 0x1c) != 6;
    if (position == 4) {
        c->kind = LIST_UNUSED;
        c->valid = 1;
        return;
    }
    uint64_t table = read_u64(read_u64(read_u64(m.probe.base + kTables) + 0x420) + 0x70);
    for (int i = 0; table && i < 2; ++i) table += (uint64_t)(uint32_t)read_i32(table + 4) + 0x10;
    const int32_t length = table ? read_i32(table) : 0;
    if (length < 3 || length > 129) return;
    c->kind = LIST_RING;
    c->index = (int8_t)read_u8(at + 0x44 + (uint32_t)position);
    c->count = length - 1;
    c->valid = c->index >= 0 && c->index < c->count;
    c->scrolls = (read_u8(at + 0x38) & 3) != 0;
}

static Cursor read_cursor(const uint64_t *object, uint32_t screen, uint64_t tick) {
    Cursor c = {0};
    c.next = kDown;
    c.prev = kUp;
    switch (screen) {
    case CFB_SCREEN_MAIN_MENU:
    case CFB_SCREEN_MODE_SELECT:
    case CFB_SCREEN_ONLINE_MENU:
    case CFB_SCREEN_TITLE_MENU:
        if (!title_fresh(tick) || m.title.cursor < 0) break;
        c.kind = LIST_WRAPS_ON_PRESS;
        c.index = m.title.cursor;
        c.count = m.title.count;
        c.valid = 1;
        break;
    case CFB_SCREEN_OPTIONS: read_options(object[TASK_OPTIONS], &c); break;
    case CFB_SCREEN_PAUSE: read_pause(object[TASK_PAUSE], object[TASK_MATCH_STOP] != 0, &c); break;
    case CFB_SCREEN_YES_NO: read_list(object[TASK_YES_NO], 1, &c); break;
    case CFB_SCREEN_LIST_BOX: read_list(object[TASK_LIST], 0, &c); break;
    case CFB_SCREEN_SAVE_LOAD: read_save(object[TASK_SAVE], &c); break;
    case CFB_SCREEN_RANKING:
        if (object[TASK_RANKING]) read_initials(object[TASK_RANKING], &c);
        break;
    case CFB_SCREEN_PUZZLE_MENU: read_component(object[TASK_PUZZLE_MENU] + 4, &c); break;
    case CFB_SCREEN_RAPUNZEL_TITLE: read_component(object[TASK_RAPUNZEL_TITLE] + 0x330, &c); break;
    case CFB_SCREEN_GAME_OVER:
        read_component(object[TASK_GAME_OVER] ? object[TASK_GAME_OVER] + 4 : object[TASK_PANEL_OVER] + 0x4c, &c);
        break;
    default: break;
    }
    return c;
}

static int menu_screen(uint32_t screen) { return screen != CFB_SCREEN_LOADING && screen != CFB_SCREEN_PUZZLE; }

static int known_screen(uint32_t screen) { return screen != CFB_SCREEN_UNKNOWN && screen != CFB_SCREEN_LOADING; }

static CfbMenuCounters *counters_of(const Step *s) { return &m.counters[s->screen][s->device]; }

static void add_latency(CfbMenuCounters *n, const Step *s, uint64_t now) {
    const uint64_t answer = s->sounded ? s->sound_ns : now;
    const double ms = answer > s->ns ? (double)(answer - s->ns) * 1e-6 : 0.0;
    ++n->latencies;
    n->latency_sum_ms += ms;
    if (ms > n->latency_max_ms) n->latency_max_ms = ms;
}

static int wraps(const Cursor *c, int repeat) {
    switch (c->kind) {
    case LIST_WRAPS:
    case LIST_RING: return 1;
    case LIST_WRAPS_ON_PRESS: return !repeat;
    case LIST_COMPONENT: return (c->flags & 1) && !((c->flags & 2) && repeat);
    default: return 0;
    }
}

/* The selection went from the step's cursor to `index`. */
static void answer_move(Step *s, int32_t index, uint64_t now, uint64_t tick) {
    CfbMenuCounters *n = counters_of(s);
    const Cursor *c = &s->before;
    const int sign = s->bit & c->next ? 1 : s->bit & c->prev ? -1 : 0, page = (s->bit & c->page) != 0;
    const int32_t delta = index - c->index;
    const int at_end = sign > 0 ? c->count > 0 && c->index >= c->count - 1 : c->index == 0;
    int defect = 0;
    if (!sign && !page) {
        ++n->opposite;
        defect = 1;
    } else if (c->kind == LIST_EDGE && s->repeat) {
        ++n->jumped;
        defect = 1;
    } else if (sign && delta == sign) {
        ++n->moves;
    } else if (page) {
        ++n->moves;
        ++n->paged;
    } else if (delta * sign < 0 && wraps(c, s->repeat) && (at_end || (c->kind == LIST_WRAPS && delta != -sign))) {
        ++n->moves;
        ++n->wrapped;
    } else if (delta * sign > 0 && c->kind == LIST_WRAPS) {
        ++n->moves;
        ++n->skipped; /* disabled rows */
    } else {
        ++*(delta * sign < 0 ? &n->opposite : &n->jumped);
        defect = 1;
    }
    if (!s->sounded) ++n->silent;
    if (s->repeat) ++*(defect ? &n->repeat_defects : &n->repeat_moves);
    if (!defect) add_latency(n, s, now);
    s->pending = 0;
    m.moved = *s;
    m.moved.tick = tick;
    m.moved.pending = 1;
}

static void answer_none(Step *s, int left_screen) {
    CfbMenuCounters *n = counters_of(s);
    const Cursor *c = &s->before;
    const int sign = s->bit & c->next ? 1 : s->bit & c->prev ? -1 : 0;
    const int most = c->most ? c->most : c->count;
    const int at_end = sign < 0 ? c->index == 0 : sign > 0 && c->count > 0 && c->index >= most - 1;
    const int wrapping = wraps(c, s->repeat);
    int legitimate = 1;
    if (c->kind == LIST_UNUSED || (!sign && !(s->bit & c->page))) ++n->sideways;
    else if (left_screen) ++n->transition;
    else if (c->blocked) ++n->menu_state;
    else if ((c->dpad_only && s->device == CFB_UI_INPUT_STICK) || (c->kind == LIST_EDGE && s->repeat)) ++n->sideways;
    else if (c->single || c->count == 1 || (at_end && !wrapping)) ++n->limit;
    else {
        /* An unknown count, or one that may end here, is no proof either way. */
        const int open = c->unproven || !c->count || (sign > 0 && !wrapping && c->index >= c->count - 1);
        ++*(open ? &n->unverified : &n->unexplained);
        legitimate = 0;
    }
    if (s->sounded) ++n->sound_only;
    if (s->repeat && legitimate) ++n->repeat_blocked;
    s->pending = 0;
}

static void answer_unobserved(Step *s) {
    CfbMenuCounters *n = counters_of(s);
    ++n->unobserved;
    n->unobserved_sounded += (uint32_t)s->sounded;
    s->pending = 0;
}

static void settle(Step *s, int left_screen) {
    if (!s->pending) return;
    if (s->before.valid) answer_none(s, left_screen);
    else answer_unobserved(s);
}

void cfb_menu_probe_cursor_sound(uint32_t frame, uint64_t now_ns) {
    if (!m.active) return;
    Step *s = &m.step;
    if (s->pending && !s->sounded && frame - s->frame <= 1u) {
        s->sounded = 1;
        s->sound_ns = now_ns;
        return;
    }
    if (m.sound_count == kSounds) {
        ++m.screens[m.screen].unanswered_sounds;
        memmove(m.sounds, m.sounds + 1, sizeof(m.sounds[0]) * (kSounds - 1));
        --m.sound_count;
    }
    m.sounds[m.sound_count].frame = frame;
    m.sounds[m.sound_count++].ns = now_ns;
}

static void claim_sound(Step *s) {
    for (unsigned i = 0; i < m.sound_count; ++i) {
        if (m.sounds[i].frame - s->frame > 1u) continue;
        s->sounded = 1;
        s->sound_ns = m.sounds[i].ns;
        m.sounds[i] = m.sounds[--m.sound_count];
        return;
    }
}

static void expire_sounds(uint32_t frame) {
    for (unsigned i = 0; i < m.sound_count;) {
        if (frame - m.sounds[i].frame > kAnswerFrames && frame - m.sounds[i].frame < 0x80000000u) {
            ++m.screens[m.screen].unanswered_sounds;
            m.sounds[i] = m.sounds[--m.sound_count];
        } else {
            ++i;
        }
    }
}

/* A held direction scrolling on its own: one change a 30 Hz update, with its sound. */
static void answer_scroll(const CfbMenuInput *in) {
    CfbMenuCounters *n = counters_of(&m.moved);
    if (m.scroll_tick == in->tick + 1) {
        ++n->doubled;
        ++n->repeat_defects;
    } else {
        ++n->held_moves;
    }
    for (unsigned i = 0; i < m.sound_count; ++i) {
        if (in->at.frame - m.sounds[i].frame > 1u) continue;
        m.sounds[i] = m.sounds[--m.sound_count];
        break;
    }
}

static Pair *pair_of(uint32_t from, uint32_t to) {
    for (unsigned i = 0; i < m.pair_count; ++i)
        if (m.pairs[i].from == from && m.pairs[i].to == to) return &m.pairs[i];
    if (m.pair_count == kPairs) {
        ++m.pair_overflow;
        return NULL;
    }
    Pair *p = &m.pairs[m.pair_count++];
    p->from = from;
    p->to = to;
    return p;
}

/* The arrived screen held, or was left again before it did. */
static void finish_arrival(int interrupted) {
    m.arrival.valid = 0;
    Pair *p = pair_of(m.arrival.from, m.arrival.to);
    if (!p) return;
    ++p->count;
    p->from_cursor = m.arrival.from_cursor;
    p->to_cursor = m.arrival.to_cursor;
    p->via_loading += (uint32_t)m.arrival.loading;
    if (interrupted) {
        ++p->interrupted;
        return;
    }
    const uint64_t ns = m.arrival.last.ns - m.arrival.first.ns;
    if (m.arrival.load_ns) p->load_ms = (double)(m.arrival.last.ns - m.arrival.load_ns) * 1e-6;
    /* Without a press only the tasks change: nothing tells an animation from disk or shader time. */
    if (!m.arrival.timed) {
        ++p->automatic;
        p->auto_ms = (double)ns * 1e-6;
        return;
    }
    ++p->timed;
    p->last_ms = (double)ns * 1e-6;
    if (p->last_ms > p->longest_ms) p->longest_ms = p->last_ms;
    printf("Menu transition: %s -> %s %.1f ms%s\n", cfb_menu_screen_name(p->from), cfb_menu_screen_name(p->to),
           p->last_ms, m.arrival.loading ? " through a load" : "");
    /* A load's length is the disk's, not the interface's. */
    if (!m.arrival.loading && ns <= kLongestTransitionNs && m.probe.transition)
        m.probe.transition(m.arrival.from, m.arrival.to, &m.arrival.first, &m.arrival.last,
                           (uint32_t)(m.arrival.tick - m.arrival.first_tick));
}

static void change_screen(const CfbMenuInput *in, uint32_t screen, const Cursor *cursor) {
    const uint32_t from = m.screen;
    const int32_t from_cursor = m.cursor.valid ? m.cursor.index : -1;
    if (m.arrival.valid) finish_arrival(1);
    ++m.screens[screen].visits;
    if (known_screen(from) && !m.leaving.valid) {
        const int timed = m.trigger.valid;
        m.leaving.valid = 1;
        m.leaving.timed = timed;
        m.leaving.loading = 0;
        m.leaving.load_ns = 0;
        m.leaving.from = from;
        m.leaving.cursor = from_cursor;
        m.leaving.at = timed ? m.trigger.at : in->at;
        m.leaving.tick = timed ? m.trigger.tick : in->tick;
        m.trigger.valid = 0;
    }
    if (screen == CFB_SCREEN_LOADING) {
        m.leaving.loading = 1;
        if (!m.leaving.load_ns) m.leaving.load_ns = in->at.ns;
    }
    if (!known_screen(screen) || !m.leaving.valid) return;
    m.leaving.valid = 0;
    if (screen == m.leaving.from) return;
    m.arrival.valid = 1;
    m.arrival.timed = m.leaving.timed;
    m.arrival.loading = m.leaving.loading;
    m.arrival.load_ns = m.leaving.load_ns;
    m.arrival.from = m.leaving.from;
    m.arrival.to = screen;
    m.arrival.from_cursor = m.leaving.cursor;
    m.arrival.to_cursor = cursor->valid ? cursor->index : -1;
    m.arrival.first = m.leaving.at;
    m.arrival.last = in->at;
    m.arrival.first_tick = m.leaving.tick;
    m.arrival.tick = in->tick;
}

void cfb_menu_probe_observe(const CfbMenuInput *in) {
    if (!m.active) return;
    const uint64_t *object = m.task;
    uint32_t variant;
    if (m.trigger.valid && in->tick - m.trigger.tick > kTriggerTicks) m.trigger.valid = 0;
    /* Every frame while a press may be changing the screen, so the arrival is not a tick late. */
    if (!m.seen || in->tick != m.task_tick || m.trigger.valid || m.leaving.valid) {
        find_tasks(m.task);
        m.task_tick = in->tick;
    }
    const uint32_t screen = identify(object, in->tick, &variant);
    const Cursor cursor = read_cursor(object, screen, in->tick);
    if (in->confirm) {
        m.trigger.valid = 1;
        m.trigger.at = in->at;
        m.trigger.tick = in->tick;
    }
    const int entered = !m.seen || screen != m.screen;
    const int moved_list = entered || variant != m.variant;
    if (m.arrival.valid && !entered && in->tick - m.arrival.tick >= kSettleTicks) finish_arrival(0);
    Step *pending = &m.step;
    const int changed = !moved_list && cursor.valid && m.cursor.valid && cursor.index != m.cursor.index;
    if (moved_list) {
        settle(pending, 1);
        m.moved.pending = 0;
    }
    if (entered) {
        change_screen(in, screen, &cursor);
        m.screen_tick = in->tick;
    }
    if (in->step && menu_screen(screen)) {
        settle(pending, 0);
        memset(pending, 0, sizeof(*pending));
        pending->pending = 1;
        pending->screen = screen;
        pending->bit = in->step;
        pending->repeat = in->repeat;
        pending->device = in->device;
        pending->frame = in->produced;
        pending->ns = in->produced_ns;
        pending->tick = in->tick;
        /* The list may have answered before this observation, or answer after it. */
        pending->before = moved_list || !m.cursor.valid ? cursor : m.cursor;
        claim_sound(pending);
        CfbMenuCounters *n = counters_of(pending);
        ++n->steps;
        n->repeats += (uint32_t)in->repeat;
    }
    if (changed) {
        ScreenStats *seen = &m.screens[screen];
        ++seen->changes;
        seen->variant = variant;
        seen->previous = m.cursor.index;
        seen->current = cursor.index;
        if (pending->pending && pending->before.valid) {
            answer_move(pending, cursor.index, in->at.ns, in->tick);
        } else if (cursor.scrolls && m.moved.screen == screen) {
            answer_scroll(in);
        } else if (m.moved.pending && in->tick - m.moved.tick <= 1) {
            CfbMenuCounters *n = counters_of(&m.moved);
            ++n->doubled;
            n->repeat_defects += (uint32_t)m.moved.repeat;
            m.moved.pending = 0;
        } else if (in->tick - m.screen_tick > kSettleTicks) {
            ++m.screens[screen].free_moves;
        }
        if (cursor.scrolls) m.scroll_tick = in->tick + 1;
    } else if (pending->pending && in->at.frame - pending->frame > kAnswerFrames &&
               in->tick - pending->tick >= kAnswerTicks) {
        settle(pending, 0);
    }
    expire_sounds(in->at.frame);
    m.seen = 1;
    m.screen = screen;
    m.variant = variant;
    m.cursor = cursor;
}

void cfb_menu_probe_title_menu(const char *token, uint32_t table, int count, int cursor, uint64_t tick) {
    if (!m.active) return;
    m.title.valid = 1;
    m.title.tick = tick;
    m.title.table = table;
    m.title.count = count;
    m.title.cursor = cursor;
    m.title.screen = !token ? CFB_SCREEN_TITLE_MENU
        : !strcmp(token, "main_menu") ? CFB_SCREEN_MAIN_MENU
        : !strcmp(token, "mode_select") ? CFB_SCREEN_MODE_SELECT
        : !strcmp(token, "online_menu") ? CFB_SCREEN_ONLINE_MENU
                                        : CFB_SCREEN_TITLE_MENU;
}

void cfb_menu_probe_title_screen(uint64_t tick) {
    m.title_screen.valid = 1;
    m.title_screen.tick = tick;
}

static void add(CfbMenuCounters *to, const CfbMenuCounters *n) {
    to->steps += n->steps;
    to->repeats += n->repeats;
    to->moves += n->moves;
    to->wrapped += n->wrapped;
    to->skipped += n->skipped;
    to->paged += n->paged;
    to->limit += n->limit;
    to->transition += n->transition;
    to->menu_state += n->menu_state;
    to->sideways += n->sideways;
    to->unexplained += n->unexplained;
    to->unverified += n->unverified;
    to->held_moves += n->held_moves;
    to->unobserved += n->unobserved;
    to->unobserved_sounded += n->unobserved_sounded;
    to->silent += n->silent;
    to->sound_only += n->sound_only;
    to->doubled += n->doubled;
    to->opposite += n->opposite;
    to->jumped += n->jumped;
    to->repeat_moves += n->repeat_moves;
    to->repeat_blocked += n->repeat_blocked;
    to->repeat_defects += n->repeat_defects;
    to->latencies += n->latencies;
    to->latency_sum_ms += n->latency_sum_ms;
    if (n->latency_max_ms > to->latency_max_ms) to->latency_max_ms = n->latency_max_ms;
}

void cfb_menu_probe_totals(int device, CfbMenuCounters *out) {
    memset(out, 0, sizeof(*out));
    if (device < 0 || device > CFB_UI_INPUTS) return;
    for (uint32_t screen = 0; screen < CFB_SCREENS; ++screen) add(out, &m.counters[screen][device]);
}

static size_t put(char *out, size_t size, size_t at, const char *format, ...) {
    if (at + 1 >= size) return at;
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(out + at, size - at, format, args);
    va_end(args);
    return n < 0 ? at : at + (size_t)n >= size ? size - 1 : at + (size_t)n;
}

size_t cfb_menu_probe_report(char *out, size_t size) {
    static const char *const kDevices[CFB_UI_INPUTS + 1] = {"D-pad", "analog stick", "keyboard", "unattributed input"};
    if (!out || !size) return 0;
    out[0] = 0;
    if (!m.active) return 0;
    size_t at = put(out, size, 0, "MENU NAVIGATION\nCurrent screen %s", cfb_menu_screen_name(m.screen));
    if (m.cursor.valid) at = put(out, size, at, " (submenu %u, selection %d)", m.variant, (int)m.cursor.index);
    at = put(out, size, at, " | screens entered:");
    for (uint32_t screen = 0; screen < CFB_SCREENS; ++screen)
        if (m.screens[screen].visits)
            at = put(out, size, at, " %s %u", cfb_menu_screen_name(screen), m.screens[screen].visits);
    if (m.unreadable_tasks)
        at = put(out, size, at, " | task list unreadable %llu times", (unsigned long long)m.unreadable_tasks);
    at = put(out, size, at, "\n");
    unsigned lines = 0;
    for (uint32_t screen = 0; screen < CFB_SCREENS; ++screen) {
        const ScreenStats *s = &m.screens[screen];
        for (int device = 0; device <= CFB_UI_INPUTS; ++device) {
            const CfbMenuCounters *n = &m.counters[screen][device];
            if (!n->steps) continue;
            ++lines;
            at = put(out, size, at, "[%s] %s: steps %u (repeats %u)", cfb_menu_screen_name(screen), kDevices[device],
                     n->steps, n->repeats);
            if (n->unobserved)
                at = put(out, size, at, " | selection not readable %u (with cursor sound %u): movement UNVERIFIED",
                         n->unobserved, n->unobserved_sounded);
            if (n->steps > n->unobserved) {
                at = put(out, size, at, " | moves %u (wrapped %u, skipped disabled %u, paged %u)", n->moves,
                         n->wrapped, n->skipped, n->paged);
                at = put(out, size, at,
                         " | legitimately blocked: list limit %u, screen change %u, menu busy %u, unused direction %u",
                         n->limit, n->transition, n->menu_state, n->sideways);
                at = put(out, size, at, " | unexplained %u, move without sound %u, sound without move %u",
                         n->unexplained, n->silent, n->sound_only);
                if (n->unverified)
                    at = put(out, size, at, " | UNVERIFIED blocks (limit or state not proven) %u", n->unverified);
                if (n->held_moves) at = put(out, size, at, " | held-direction changes %u", n->held_moves);
                at = put(out, size, at, " | defects: double %u, wrong direction %u, jump %u", n->doubled, n->opposite,
                         n->jumped);
            }
            at = put(out, size, at, "\n");
        }
        if (s->free_moves || s->unanswered_sounds)
            at = put(out, size, at, "[%s] moves without a step %u, cursor sounds without a step %u\n",
                     cfb_menu_screen_name(screen), s->free_moves, s->unanswered_sounds);
        if (s->changes)
            at = put(out, size, at, "[%s] submenu %u, latest selection %d -> %d, changes %u\n",
                     cfb_menu_screen_name(screen), s->variant, (int)s->previous, (int)s->current, s->changes);
    }
    if (!lines) at = put(out, size, at, "No menu direction step this session: navigation not exercised\n");
    if (!m.pair_count) at = put(out, size, at, "No screen change between known screens this session\n");
    for (unsigned i = 0; i < m.pair_count; ++i) {
        const Pair *p = &m.pairs[i];
        at = put(out, size, at, "Transition %s -> %s: %u (timed from its press %u, through a load %u, interrupted %u",
                 cfb_menu_screen_name(p->from), cfb_menu_screen_name(p->to), p->count, p->timed, p->via_loading,
                 p->interrupted);
        at = put(out, size, at, ", automatic %u", p->automatic);
        if (p->timed) at = put(out, size, at, ", last %.1f ms, longest %.1f ms", p->last_ms, p->longest_ms);
        if (p->automatic) at = put(out, size, at, ", last automatic %.1f ms (not compared)", p->auto_ms);
        if (p->via_loading) at = put(out, size, at, ", load to arrival %.1f ms", p->load_ms);
        at = put(out, size, at, ", cursor %d -> %d)\n", (int)p->from_cursor, (int)p->to_cursor);
    }
    if (m.pair_overflow) at = put(out, size, at, "Transitions not listed (limit): %u\n", m.pair_overflow);
    return at;
}
