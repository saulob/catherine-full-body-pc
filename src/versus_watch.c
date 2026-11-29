#include "versus_watch.h"

#include <stdatomic.h>
#include <string.h>

#define CFB_RESULT_LATCHES 0x300u

static atomic_uint_fast64_t g_manager;
static atomic_uint_fast64_t g_player_table;
static atomic_uint_fast64_t g_player_vtable;
static CfbVersusRead g_read;
static CfbVersusWrite g_write;
static void *g_context;

void cfb_versus_watch_start(uint64_t manager, uint64_t player_table, uint64_t player_vtable, CfbVersusRead read,
                            CfbVersusWrite write, void *context) {
    atomic_store_explicit(&g_manager, 0, memory_order_release);
    g_read = read;
    g_write = write;
    g_context = context;
    atomic_store_explicit(&g_player_table, player_table, memory_order_release);
    atomic_store_explicit(&g_player_vtable, player_vtable, memory_order_release);
    atomic_store_explicit(&g_manager, read ? manager : 0, memory_order_release);
}

void cfb_versus_watch_stop(void) { atomic_store_explicit(&g_manager, 0, memory_order_release); }

static int read_bytes(uint64_t address, void *out, size_t size) {
    return address && g_read && g_read(address, out, size, g_context);
}

static int read_u64(uint64_t address, uint64_t *out) {
    *out = 0;
    return read_bytes(address, out, sizeof(*out));
}

static int read_u32(uint64_t address, uint32_t *out) {
    *out = 0;
    return address && g_read && g_read(address, out, sizeof(*out), g_context);
}

static int read_u8(uint64_t address, uint8_t *out) {
    *out = 0;
    return address && g_read && g_read(address, out, sizeof(*out), g_context);
}

/* 0x27dd80: the animation timer at owner +0x118 is done once it has started (bit 2) and both of its phases cleared. */
static int timer_done(uint8_t flags) { return (flags & 4) && !(flags & 1) && !(flags & 2); }

int cfb_versus_sample(CfbVersusSample *out) {
    const uint64_t manager_at = atomic_load_explicit(&g_manager, memory_order_acquire);
    const uint64_t player_table = atomic_load_explicit(&g_player_table, memory_order_acquire);
    const uint64_t player_vtable = atomic_load_explicit(&g_player_vtable, memory_order_acquire);
    memset(out, 0, sizeof(*out));
    out->state = -1;
    if (!manager_at) return 0;
    uint64_t manager, stage, handle, owner, controller;
    if (!read_u64(manager_at, &manager) || !read_u64(manager + 0x668, &stage)) return 1;
    out->stage = 1;
    out->stage_address = stage;
    if (!read_u32(stage + 0x18, &out->stage_id) || !read_u32(stage + 0x1c, &out->floor) ||
        !read_u32(stage + 0x48, &out->result_bits))
        return 1;
    uint32_t player_no = 0;
    if (read_u32(stage + 0x514, &player_no)) out->my_player = player_no == 0 ? 0 : 1;
    if (!read_u64(stage + 0xf8, &handle) || !read_u64(handle + 0x10, &owner) || !owner) return 1;
    uint32_t flags;
    if (read_u32(owner + 0x2df0, &flags)) out->gameover_sync = (flags & 0x10) != 0;
    uint8_t timer;
    if (read_u8(owner + 0x118, &timer)) out->gameover_done = (uint8_t)timer_done(timer);
    if (!read_u64(owner + 0x6a28, &controller)) return 1;
    if (controller) {
        static const uint32_t panel_flags[3] = {0x94, 0x3b58, 0x5918};
        int32_t state;
        uint8_t panels = 0;
        for (int i = 0; i < 3; ++i) {
            uint8_t bits;
            if (!read_u8(controller + panel_flags[i], &bits)) return 1;
            if (bits & 3) panels |= (uint8_t)(1u << i);
        }
        if (!read_bytes(controller + 0x1c, &state, 4)) return 1;
        out->controller = controller;
        out->state = state;
        out->panels = panels;
    }
    for (int i = 0; i < 2; ++i) {
        uint64_t player = 0, vtable = 0;
        uint32_t action = 0, counter = 0, win = 0;
        if (player_table) read_u64(player_table + 8 * i, &player);
        if (!player) read_u64(manager + 0x88 + 8 * i, &player);
        if (!player) continue;
        if (!read_u64(player, &vtable) || (player_vtable && vtable != player_vtable)) continue;
        if (!read_u32(player + 0x178, &action) || !read_u32(player + 0x17c, &counter) ||
            !read_u32(player + 0x5f0, &win))
            continue;
        ++out->players;
        out->win[i] = win != 0;
        if (action || counter) out->playing = 1;
    }
    return 1;
}

int cfb_versus_publish_result(uint32_t bits) {
    const uint64_t manager_at = atomic_load_explicit(&g_manager, memory_order_acquire);
    if (!manager_at || !g_write) return 0;
    uint64_t manager, stage;
    uint32_t current = 0;
    if (!read_u64(manager_at, &manager) || !read_u64(manager + 0x668, &stage) || !stage) return 0;
    if (!read_u32(stage + 0x48, &current)) return 0;
    bits &= CFB_RESULT_LATCHES;
    if (!bits || (current & bits) == bits) return 0;
    return g_write(stage + 0x48, &bits, sizeof(bits), g_context);
}
