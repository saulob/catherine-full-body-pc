#include "gameplay_probe.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "game_timing.h"

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const CfbProbeSites kSites[] = {
    {"CUSA14836-1.00", 0xd45740, 0x195210, 0x195230, {0x199310, 0x19e9c0, 0x234e70, 0x234f80}, {17, 20, 14, 16},
     0xb5dcf0, 0xb55540, 0x833490},
};
enum { kUpdateCallsStep = 0x23, kStepManagerLea = 0x1b, kStepToUpdate = 0x19e7c0 };

const CfbProbeSites *cfb_probe_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* +0x17c = 0; +0x178 = esi; ret; 15 nops; +0x17c += 1; ret; 9 nops */
static const short kHelpers[] = {
    0xc7, 0x87, 0x7c, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x89, 0xb7, 0x78, 0x01, 0x00, 0x00, 0xc3,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x87,
    0x7c, 0x01, 0x00, 0x00, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
};
/* The character update: prologue, the stack guard, then the action-step loop's caller. */
static const short kUpdate[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec,
    0x18, 0x4c, 0x8b, 0x2d, ANY, ANY, ANY, ANY, 0x49, 0x89, 0xfe, 0x49, 0x8b, 0x45, 0x00, 0x48,
    0x89, 0x45, 0xd0, 0xe8, ANY, ANY, ANY, ANY, 0x41, 0xb7, 0x01, 0x84, 0xc0, 0x74, 0x20,
};
/* The action step: prologue with its 0xc78-byte frame, the stack guard and the puzzle manager. */
static const short kStep[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec,
    0x78, 0x0c, 0x00, 0x00, 0x48, 0x8b, 0x05, ANY, ANY, ANY, ANY, 0x4c, 0x8d, 0x25, ANY, ANY,
    ANY, ANY, 0x4c, 0x8d, 0x3d, ANY, ANY, ANY, ANY, 0x49, 0x89, 0xfd, 0x49, 0x89, 0xf6, 0x48,
    0x8b, 0x00, 0x49, 0x83, 0xc7, 0x10, 0x48, 0x89, 0x45, 0xd0,
};
/* push rbp; mov rbp, rsp; push r15; push r14; push r12; push rbx; mov rbx, rdi */
static const uint8_t kDonePrologue[14] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x89, 0xfb};
/* push rbp; mov rbp, rsp; push r15; push r14; push rbx; push rax; mov rbx, rdi; mov r14d, esi */
static const uint8_t kLengthPrologue[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
                                            0x53, 0x50, 0x48, 0x89, 0xfb, 0x41, 0x89, 0xf6};

static const CfbLocator kLocators[] = {
    {"probe: action helpers", kHelpers, COUNT(kHelpers)},
    {"probe: character update", kUpdate, COUNT(kUpdate)},
    {"probe: action step", kStep, COUNT(kStep)},
};

const CfbLocator *cfb_probe_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

static int fail(char *error, size_t size, const char *what) {
    if (error && size) snprintf(error, size, "%s", what);
    return 0;
}

static int unique_at(const uint8_t *image, uint64_t size, uint64_t start, const CfbLocator *locator) {
    uint64_t first = 0;
    return cfb_pattern_at(image, size, start, locator->pattern, locator->count) &&
           cfb_pattern_count(image, size, locator->pattern, locator->count, 2, &first) == 1 && first == start;
}

int cfb_probe_check(const uint8_t *image, uint64_t size, const CfbProbeSites *s, char *error, size_t error_size) {
    if (!s) return fail(error, error_size, "not a supported game build");
    const CfbTimingSites *timing = cfb_timing_sites(s->build);
    CfbPatchSet unused;
    /* The completion and length routines, the counter helpers and the frame timing are the timing sites. */
    if (!timing || timing->action_done != s->entries[CFB_PROBE_DONE] ||
        timing->action_length != s->entries[CFB_PROBE_LENGTH] || timing->action_counter != s->action_reset ||
        !cfb_timing_plan(image, size, timing, 0, &unused, error, error_size))
        return error && *error ? 0 : fail(error, error_size, "probe: timing sites");
    if (s->action_tick != s->action_reset + 0x20 || !unique_at(image, size, s->action_reset, &kLocators[0]))
        return fail(error, error_size, kLocators[0].name);
    const uint64_t update = s->entries[CFB_PROBE_UPDATE], step = s->entries[CFB_PROBE_STEP];
    if (!unique_at(image, size, update, &kLocators[1]) ||
        cfb_rel32_target(image, size, update + kUpdateCallsStep, 5) != kStepToUpdate)
        return fail(error, error_size, kLocators[1].name);
    if (!unique_at(image, size, step, &kLocators[2]) ||
        cfb_rel32_target(image, size, step + kStepManagerLea, 7) != s->puzzle_manager)
        return fail(error, error_size, kLocators[2].name);
    if (s->player_table >= size || s->player_vtable >= size)
        return fail(error, error_size, "probe: player sites outside the image");
    if (memcmp(image + s->entries[CFB_PROBE_DONE], kDonePrologue, sizeof(kDonePrologue)) ||
        memcmp(image + s->entries[CFB_PROBE_LENGTH], kLengthPrologue, sizeof(kLengthPrologue)) ||
        s->prologue[CFB_PROBE_DONE] != sizeof(kDonePrologue) || s->prologue[CFB_PROBE_LENGTH] != sizeof(kLengthPrologue) ||
        s->prologue[CFB_PROBE_UPDATE] != 17 || s->prologue[CFB_PROBE_STEP] != 20)
        return fail(error, error_size, "probe: entry prologues");
    return 1;
}

/* Thunk: [calls qword][last rdi qword] lock add qword [calls], 1; mov [last], rdi; <prologue>; jmp [rip]; <return>.
 * The prologues hold no rip-relative operand or branch, nothing branches into them, and the stub touches only the
 * flags, which are dead at a call. */
enum { kThunkCode = 16 };

uint64_t cfb_probe_thunk_code(uint64_t block_address, int entry) {
    return block_address + (uint64_t)entry * CFB_PROBE_THUNK_BYTES + kThunkCode;
}

static void put32(uint8_t *at, int64_t value) {
    const int32_t v = (int32_t)value;
    memcpy(at, &v, 4);
}

int cfb_probe_build_thunks(uint8_t *block, uint64_t block_address, const uint8_t *image, const CfbProbeSites *s) {
    memset(block, 0xcc, CFB_PROBE_BLOCK_BYTES);
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        uint8_t *thunk = block + e * CFB_PROBE_THUNK_BYTES;
        const uint64_t base = block_address + (uint64_t)e * CFB_PROBE_THUNK_BYTES;
        memset(thunk, 0, kThunkCode);
        uint8_t *code = thunk + kThunkCode;
        size_t at = 0;
        static const uint8_t add_calls[4] = {0xf0, 0x48, 0x83, 0x05}, keep_rdi[3] = {0x48, 0x89, 0x3d};
        memcpy(code + at, add_calls, 4);
        put32(code + at + 4, (int64_t)base - (int64_t)(base + kThunkCode + at + 9));
        code[at + 8] = 1;
        at += 9;
        memcpy(code + at, keep_rdi, 3);
        put32(code + at + 3, (int64_t)(base + 8) - (int64_t)(base + kThunkCode + at + 7));
        at += 7;
        const uint8_t length = s->prologue[e];
        memcpy(code + at, image + s->entries[e], length);
        at += length;
        static const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
        memcpy(code + at, jump, 6);
        const uint64_t back = (uint64_t)(uintptr_t)(image + s->entries[e] + length);
        memcpy(code + at + 6, &back, 8);
        at += 14;
        if (kThunkCode + at > CFB_PROBE_THUNK_BYTES) return 0;
    }
    return 1;
}

static void trampoline(uint8_t bytes[14], uint64_t target) {
    static const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(bytes, jump, 6);
    memcpy(bytes + 6, &target, 8);
}

int cfb_probe_plan(const uint8_t *image, uint64_t size, const CfbProbeSites *s, const CfbProbeHooks *hooks,
                   CfbPatchSet *out, char *error, size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!hooks || !hooks->action_reset || !hooks->action_tick || !hooks->block_address)
        return fail(error, error_size, "probe: no hooks");
    if (!cfb_probe_check(image, size, s, error, error_size)) return 0;
    CfbPatchSet set = {0};
    uint8_t jump[14];
    trampoline(jump, hooks->action_reset);
    if (!cfb_patch_add(&set, "probe: action reset", s->action_reset, image + s->action_reset, jump, 14, error, error_size))
        return 0;
    trampoline(jump, hooks->action_tick);
    if (!cfb_patch_add(&set, "probe: action tick", s->action_tick, image + s->action_tick, jump, 14, error, error_size))
        return 0;
    static const char *const names[CFB_PROBE_ENTRIES] = {"probe: character update calls", "probe: action step calls",
                                                         "probe: completion check calls", "probe: motion length calls"};
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        trampoline(jump, cfb_probe_thunk_code(hooks->block_address, e));
        if (!cfb_patch_add(&set, names[e], s->entries[e], image + s->entries[e], jump, 14, error, error_size)) return 0;
    }
    if (!cfb_patch_check(image, size, &set, error, error_size)) return 0;
    *out = set;
    return 1;
}

/* ---- Measurements: the hooks write on the game thread, the report reads on the vblank thread. ---- */

typedef struct {
    uint32_t action, state, state2, frames, ticks, counter;
    float ms, anim_start, anim_end;
    int32_t cell_start[3], cell_end[3];
    int anim_valid;
} CfbProbeAction;

typedef struct {
    uint32_t action, count, frames, ticks, counter;
    double ms, cells, anim;
    uint32_t anim_count;
} CfbProbeKind;

typedef struct {
    uint64_t object;
    uint64_t vtable;
    int32_t id;
    uint32_t ticks, resets;
} CfbProbeCharacter;

enum { kKinds = 8, kExamples = 3, kCharacters = 8, kCallers = 4 };

static struct {
    CfbProbeContext ctx;
    atomic_int active;
    atomic_flag lock;
    uint64_t entry_last[CFB_PROBE_ENTRIES];
    uint32_t frame_last;
    uint64_t loops_last[3];
    /* window */
    CfbProbeCharacter characters[kCharacters];
    int character_count;
    uint32_t callers[kCallers];
    int caller_count;
    uint32_t ticks, primary_ticks, resets, primary_resets, overflow;
    CfbProbeKind kinds[kKinds];
    int kind_count;
    CfbProbeAction examples[kExamples];
    int example_count;
    /* the primary character's open action */
    int open;
    uint64_t open_object;
    CfbProbeAction current;
    uint32_t start_frame;
    float start_time;
} g;

static void lock(void) {
    while (atomic_flag_test_and_set_explicit(&g.lock, memory_order_acquire)) {
    }
}
static void unlock(void) { atomic_flag_clear_explicit(&g.lock, memory_order_release); }

static int read_at(uint64_t address, void *out, size_t size) {
    return address && g.ctx.read && g.ctx.read(address, out, size, g.ctx.read_context);
}

static void clear_window(void) {
    memset(g.characters, 0, sizeof(g.characters));
    g.character_count = 0;
    memset(g.callers, 0, sizeof(g.callers));
    g.caller_count = 0;
    g.ticks = g.primary_ticks = g.resets = g.primary_resets = g.overflow = 0;
    memset(g.kinds, 0, sizeof(g.kinds));
    g.kind_count = 0;
    g.example_count = 0;
}

static void engine_now(uint32_t *frame, float *seconds) {
    *frame = 0;
    *seconds = 0.0f;
    read_at(g.ctx.base + g.ctx.sites->framework + 0xc, frame, 4);
    read_at(g.ctx.base + g.ctx.sites->framework + 4, seconds, 4);
}

void cfb_probe_start(const CfbProbeContext *context) {
    atomic_store_explicit(&g.active, 0, memory_order_release);
    lock();
    g.ctx = *context;
    memset(g.entry_last, 0, sizeof(g.entry_last));
    memset(g.loops_last, 0, sizeof(g.loops_last));
    clear_window();
    g.open = 0;
    float unused;
    engine_now(&g.frame_last, &unused);
    unlock();
    atomic_store_explicit(&g.active, 1, memory_order_release);
}

int cfb_probe_active(void) { return atomic_load_explicit(&g.active, memory_order_acquire); }

void cfb_probe_stop(void) { atomic_store_explicit(&g.active, 0, memory_order_release); }

/* The puzzle character class and its player id (+0xe0: 0 for player 1); its object need not be the manager's. */
static int classify(uint64_t object, uint64_t *vtable, int32_t *id) {
    *vtable = 0;
    *id = -1;
    return read_at(object, vtable, 8) && read_at(object + 0xe0, id, 4);
}

static int is_primary(uint64_t vtable, int32_t id) {
    return vtable == g.ctx.base + g.ctx.sites->player_vtable && id == 0;
}

/* The track-0 time of the character's motion: model +0x20, its GFD object +0x468, controller +0x70. */
static int animation_time(uint64_t character, float *time) {
    uint64_t model = 0, gfd = 0, controller = 0, set = 0;
    uint16_t mask = 0, bit = 0, index = 0;
    if (!read_at(character + 0x20, &model, 8) || !model || !read_at(model + 0x468, &gfd, 8) || !gfd ||
        !read_at(gfd + 0x70, &controller, 8) || !controller || !read_at(controller + 0x64, &mask, 2) ||
        !read_at(controller + 0x66, &bit, 2) || bit >= 16 || !((mask >> bit) & 1) || !read_at(controller + 8, &set, 8) ||
        !set || !read_at(controller + (uint64_t)bit * 16 + 0x24, &index, 2))
        return 0;
    return read_at(set + (uint64_t)index * 32 + 4, time, 4);
}

static void cell_of(uint64_t character, int32_t cell[3]) {
    if (!read_at(character + 0xf0, cell, 12)) memset(cell, 0, 12);
}

static CfbProbeCharacter *note_character(uint64_t object, uint64_t vtable, int32_t id) {
    for (int i = 0; i < g.character_count; ++i)
        if (g.characters[i].object == object) return &g.characters[i];
    if (g.character_count == kCharacters) {
        g.overflow++;
        return NULL;
    }
    CfbProbeCharacter *c = &g.characters[g.character_count++];
    c->object = object;
    c->vtable = vtable;
    c->id = id;
    return c;
}

static int in_image(uint64_t address) { return address >= g.ctx.base && address - g.ctx.base < 0x20000000u; }

static void note_caller(uint64_t return_address) {
    if (!in_image(return_address)) return;
    const uint64_t offset = return_address - g.ctx.base;
    for (int i = 0; i < g.caller_count; ++i)
        if (g.callers[i] == (uint32_t)offset) return;
    if (g.caller_count < kCallers) g.callers[g.caller_count++] = (uint32_t)offset;
}

static void close_action(uint64_t object) {
    if (!g.open || g.open_object != object) {
        g.open = 0;
        return;
    }
    g.open = 0;
    CfbProbeAction a = g.current;
    uint32_t frame;
    float now;
    engine_now(&frame, &now);
    a.frames = frame - g.start_frame;
    a.ms = (now - g.start_time) * 1000.0f;
    if (!read_at(object + 0x17c, &a.counter, 4)) a.counter = 0;
    cell_of(object, a.cell_end);
    a.anim_valid = a.anim_valid && animation_time(object, &a.anim_end);
    if (a.frames > 100000u || !(a.ms >= 0.0f)) return;
    int k = 0;
    while (k < g.kind_count && g.kinds[k].action != a.action) ++k;
    if (k == g.kind_count && g.kind_count < kKinds) g.kinds[g.kind_count++].action = a.action;
    if (k < g.kind_count) {
        CfbProbeKind *kind = &g.kinds[k];
        kind->count++;
        kind->frames += a.frames;
        kind->ticks += a.ticks;
        kind->counter += a.counter;
        kind->ms += a.ms;
        int moved = 0;
        for (int i = 0; i < 3; ++i)
            moved += a.cell_end[i] > a.cell_start[i] ? a.cell_end[i] - a.cell_start[i] : a.cell_start[i] - a.cell_end[i];
        kind->cells += moved;
        if (a.anim_valid && a.anim_end >= a.anim_start) {
            kind->anim += a.anim_end - a.anim_start;
            kind->anim_count++;
        }
    }
    if (g.example_count < kExamples) g.examples[g.example_count++] = a;
}

static void open_action(uint64_t object, uint32_t action) {
    g.open = 1;
    g.open_object = object;
    memset(&g.current, 0, sizeof(g.current));
    g.current.action = action;
    read_at(object + 0x18c, &g.current.state, 4);
    read_at(object + 0x190, &g.current.state2, 4);
    engine_now(&g.start_frame, &g.start_time);
    cell_of(object, g.current.cell_start);
    g.current.anim_valid = animation_time(object, &g.current.anim_start);
}

/* noinline: the return address is the guest caller's, since the guest reaches these through a jump. */
__attribute__((noinline)) CFB_GUEST_ABI void cfb_probe_action_reset(uint8_t *character, uint32_t action) {
    if (cfb_probe_active()) {
        const uint64_t object = (uint64_t)(uintptr_t)character, caller = (uint64_t)(uintptr_t)__builtin_return_address(0);
        lock();
        uint64_t vtable;
        int32_t id;
        classify(object, &vtable, &id);
        CfbProbeCharacter *c = note_character(object, vtable, id);
        if (c) c->resets++;
        note_caller(caller);
        g.resets++;
        if (is_primary(vtable, id)) {
            g.primary_resets++;
            close_action(object);
            open_action(object, action);
        }
        unlock();
    }
    uint32_t zero = 0;
    memcpy(character + 0x17c, &zero, 4);
    memcpy(character + 0x178, &action, 4);
}

__attribute__((noinline)) CFB_GUEST_ABI void cfb_probe_action_tick(uint8_t *character) {
    uint32_t counter;
    memcpy(&counter, character + 0x17c, 4);
    counter++;
    memcpy(character + 0x17c, &counter, 4);
    if (!cfb_probe_active()) return;
    const uint64_t object = (uint64_t)(uintptr_t)character, caller = (uint64_t)(uintptr_t)__builtin_return_address(0);
    lock();
    uint64_t vtable;
    int32_t id;
    classify(object, &vtable, &id);
    CfbProbeCharacter *c = note_character(object, vtable, id);
    if (c) c->ticks++;
    note_caller(caller);
    g.ticks++;
    if (is_primary(vtable, id)) {
        g.primary_ticks++;
        if (g.open && g.open_object == object) g.current.ticks++;
    }
    unlock();
}

static uint64_t entry_calls(int entry) {
    uint64_t calls = 0;
    if (g.ctx.block) memcpy(&calls, g.ctx.block + entry * CFB_PROBE_THUNK_BYTES, 8);
    return calls;
}

static uint64_t entry_last_rdi(int entry) {
    uint64_t rdi = 0;
    if (g.ctx.block) memcpy(&rdi, g.ctx.block + entry * CFB_PROBE_THUNK_BYTES + 8, 8);
    return rdi;
}

#define APPEND(...)                                                                         \
    do {                                                                                    \
        if (at < size) {                                                                    \
            const int n_ = snprintf(out + at, size - at, __VA_ARGS__);                      \
            if (n_ > 0) at = at + (size_t)n_ < size ? at + (size_t)n_ : size - 1;           \
        }                                                                                   \
    } while (0)

/* What the manager's slot +0x88 holds, beside the object the action path really steps. */
static void append_manager(char *out, size_t size, size_t *at_io, uint64_t stepped) {
    size_t at = *at_io;
    uint64_t manager = 0, stage = 0, slot = 0, vtable = 0;
    uint32_t stage_floor[2] = {0, 0};
    int32_t id = -1;
    if (!read_at(g.ctx.base + g.ctx.sites->puzzle_manager, &manager, 8)) APPEND("puzzle manager unreadable");
    else if (!manager) APPEND("no puzzle manager");
    else if (!read_at(manager + 0x668, &stage, 8) || !stage || !read_at(stage + 0x18, stage_floor, 8)) APPEND("no stage");
    else {
        APPEND("stage %u floor %u; manager slot +0x88 ", stage_floor[0], stage_floor[1]);
        if (!read_at(manager + 0x88, &slot, 8) || !slot) APPEND("empty");
        else {
            classify(slot, &vtable, &id);
            APPEND("0x%llx (class image+0x%llx, id %d, %s the stepped object)", (unsigned long long)slot,
                   (unsigned long long)(vtable - g.ctx.base), id, slot == stepped ? "is" : "is not");
        }
    }
    *at_io = at;
}

size_t cfb_probe_report(double seconds, char *out, size_t size) {
    if (!out || !size || seconds <= 0.0 || !cfb_probe_active()) return 0;
    size_t at = 0;
    out[0] = 0;
    lock();
    double calls[CFB_PROBE_ENTRIES];
    for (int e = 0; e < CFB_PROBE_ENTRIES; ++e) {
        const uint64_t now = entry_calls(e);
        calls[e] = (double)(now - g.entry_last[e]);
        g.entry_last[e] = now;
    }
    uint32_t frame;
    float unused;
    engine_now(&frame, &unused);
    const double frames = (double)(uint32_t)(frame - g.frame_last);
    g.frame_last = frame;
    uint64_t loops[3];
    cfb_timing_ticks_counts(&loops[0], &loops[1], &loops[2]);
    const double run = (double)(loops[0] - g.loops_last[0]), held = (double)(loops[1] - g.loops_last[1]);
    memcpy(g.loops_last, loops, sizeof(loops));
    int busiest = -1;
    for (int i = 0; i < g.character_count; ++i)
        if (busiest < 0 || g.characters[i].ticks + g.characters[i].resets >
                               g.characters[busiest].ticks + g.characters[busiest].resets)
            busiest = i;
    const uint64_t stepped = entry_last_rdi(CFB_PROBE_STEP);
    APPEND("DEBUG_SAULO Gameplay (%.1f s): %s; ", seconds, g.ctx.mode ? g.ctx.mode : "");
    append_manager(out, size, &at, stepped);
    APPEND("; engine %.1f frames/s; action step %.2f a frame (%.1f/s), character update %.1f/s, completion check "
           "%.1f/s, motion length %.1f/s",
           frames / seconds, frames > 0.0 ? calls[CFB_PROBE_STEP] / frames : 0.0, calls[CFB_PROBE_STEP] / seconds,
           calls[CFB_PROBE_UPDATE] / seconds, calls[CFB_PROBE_DONE] / seconds, calls[CFB_PROBE_LENGTH] / seconds);
    if (run + held > 0.0) APPEND("; 30 Hz action loops run %.1f/s, held %.1f/s", run / seconds, held / seconds);
    APPEND("; counter ticks %.1f/s (player 1 %.1f/s), action starts %.1f/s (player 1 %u)", g.ticks / seconds,
           g.primary_ticks / seconds, g.resets / seconds, g.primary_resets);
    /* The step entry keeps its last object after a stage is left and the object freed: read it only while it steps,
     * and only through a vtable inside the game image. */
    if (stepped && calls[CFB_PROBE_STEP] > 0.0) {
        uint64_t vtable;
        int32_t id;
        if (classify(stepped, &vtable, &id) && in_image(vtable))
            APPEND("; last stepped 0x%llx class image+0x%llx id %d (%s)", (unsigned long long)stepped,
                   (unsigned long long)(vtable - g.ctx.base), id, is_primary(vtable, id) ? "player 1" : "not player 1");
        else APPEND("; last stepped 0x%llx (released)", (unsigned long long)stepped);
    }
    if (busiest >= 0) {
        const CfbProbeCharacter *c = &g.characters[busiest];
        APPEND("; busiest 0x%llx class image+0x%llx id %d: %u ticks, %u starts; %d characters%s",
               (unsigned long long)c->object, (unsigned long long)(c->vtable - g.ctx.base), c->id, c->ticks, c->resets,
               g.character_count, g.overflow ? " and more" : "");
    }
    if (g.caller_count) {
        APPEND("; callers");
        for (int i = 0; i < g.caller_count; ++i) APPEND(" 0x%x", g.callers[i]);
    }
    const double entries = calls[0] + calls[1] + calls[2] + calls[3];
    if (entries == 0.0) APPEND("; no measurement: the instrumented functions did not run");
    else if (!g.primary_ticks && !g.primary_resets && g.character_count) APPEND("; player 1 not among the stepped objects");
    else if (!g.primary_ticks && !g.primary_resets) APPEND("; player 1 idle: no action ran");
    APPEND("\nDEBUG_SAULO Gameplay actions:");
    if (!g.kind_count) APPEND(" none completed");
    for (int k = 0; k < g.kind_count; ++k) {
        const CfbProbeKind *kind = &g.kinds[k];
        const double n = kind->count ? kind->count : 1;
        APPEND("%s action 0x%x x%u: %.0f ms, %.1f frames, %.1f ticks, counter %.1f, %.2f cells", k ? ";" : "",
               kind->action, kind->count, kind->ms / n, kind->frames / n, kind->ticks / n, kind->counter / n,
               kind->cells / n);
        if (kind->ms > 0.0 && kind->cells > 0.0) APPEND(" (%.2f cells/s)", kind->cells / (kind->ms / 1000.0));
        if (kind->anim_count && kind->ms > 0.0)
            APPEND(", animation %.3f s (%.2fx)", kind->anim / kind->anim_count,
                   (kind->anim / kind->anim_count) / ((kind->ms / n) / 1000.0));
    }
    for (int i = 0; i < g.example_count; ++i) {
        const CfbProbeAction *a = &g.examples[i];
        APPEND("\nDEBUG_SAULO Gameplay example: action 0x%x state 0x%x/0x%x, %u frames, %.0f ms, ticks %u, counter %u, "
               "cell (%d,%d,%d) -> (%d,%d,%d)",
               a->action, a->state, a->state2, a->frames, (double)a->ms, a->ticks, a->counter, a->cell_start[0],
               a->cell_start[1], a->cell_start[2], a->cell_end[0], a->cell_end[1], a->cell_end[2]);
        if (a->anim_valid) APPEND(", animation %.3f -> %.3f s", (double)a->anim_start, (double)a->anim_end);
        else APPEND(", animation unreadable");
    }
    clear_window();
    unlock();
    return at;
}
