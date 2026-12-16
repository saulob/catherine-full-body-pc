#define _GNU_SOURCE
#include "no_clothes_scenes.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "game_patch.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define COUNT(a) (sizeof(a) / sizeof(*(a)))

/* Scene ids from the game's own scene table; the parameters are the structures the game passes to its scene
 * transition function (0xdf170). */
enum {
    kSceneTitle = 2,
    kSceneStageSelect = 17,
    kSceneEventView = 24,
    kSceneTransitionRva = 0xdf170,
    kSceneCategoryRva = 0xb3cd38,
    kTaskUpdateRva = 0x3f22f0,
    kTaskUpdateHookBytes = 17,
    kTitleTaskActiveRva = 0x390040,
    kMenuConfirmRva = 0x38a132,
    kMenuConfirmBytes = 15,
    kMenuReturnRva = 0x38a1f8,
    kMenuConfirmResumeRva = 0x38a141,
    kMenuLabelRva = 0x99785e,
    kEventExitArgsRva = 0xaabe9,
    kEventExitArgsBytes = 14
};

#define TITLE_ENTRY \
    {"Estágios", "Tela de título — Catherine, Katherine, Rin e Vincent", kSceneTitle, 0, {0}, 2, 0}
#define SELECT_ENTRY                                                                                  \
    {"Estágios", "Seleção de personagem e estágio do multiplayer — Coliseu local", kSceneStageSelect, \
     0x30, {1}, 2, 5}
#define EVENT_ENTRY(ev, sub, text)                                                                     \
    {"Cinematics (Eventos)", text, kSceneEventView, 6,                                                 \
     {(uint8_t)(ev), (uint8_t)((ev) >> 8), (uint8_t)(sub), (uint8_t)((sub) >> 8), 1, 0}, 8, 0}

typedef struct {
    const char *section;
    const char *label;
    int scene;
    uint32_t length;
    uint8_t params[48];
    int delay;
    uint32_t pre_global;
} Entry;

static const Entry kEntries[] = {
    TITLE_ENTRY,
    SELECT_ENTRY,
    EVENT_ENTRY(1, 11, "Evento e001/011 — Catherine"),
    EVENT_ENTRY(13, 10, "Evento e013/010 — Catherine e Katherine"),
    EVENT_ENTRY(24, 11, "Evento e024/011 — Catherine e Rin"),
    EVENT_ENTRY(25, 10, "Evento e025/010 — Catherine e Katherine"),
    EVENT_ENTRY(30, 10, "Evento e030/010 — Catherine"),
    EVENT_ENTRY(41, 10, "Evento e041/010 — Catherine e Katherine"),
    EVENT_ENTRY(43, 10, "Evento e043/010 — Catherine e Katherine"),
    EVENT_ENTRY(44, 30, "Evento e044/030 — Catherine e Katherine"),
    EVENT_ENTRY(380, 40, "Evento e380/040 — Catherine, Katherine e Rin"),
    EVENT_ENTRY(390, 20, "Evento e390/020 — Rin"),
    EVENT_ENTRY(390, 30, "Evento e390/030 — Rin"),
    EVENT_ENTRY(360, 30, "Evento e360/030 — Catherine, Katherine e Rin"),
};

static const uint8_t kTaskUpdateBytes[38] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x18,
    0x4c, 0x8d, 0x25, 0x38, 0x34, 0x95, 0x00, 0xc5, 0xfa, 0x11, 0x45, 0xc4, 0x41, 0x80, 0x8c, 0x24,
    0xa0, 0x1d, 0x00, 0x00, 0x01,
};

typedef void (CFB_GUEST_ABI *TaskUpdate)(float);
typedef void (CFB_GUEST_ABI *SceneTransition)(int, const void *, int, int);

static const uint8_t kTrampoline[] = {0xff, 0x25, 0, 0, 0, 0};

static int probe_task_thunk(const uint8_t *thunk, const uint8_t *image) {
    static const uint8_t head[] = {0x48, 0x8d, 0x64, 0x24, 0x80, 0x9c, 0xf0, 0x48, 0x83, 0x05};
    static const uint8_t keep[] = {0x48, 0x89, 0x3d};
    static const uint8_t restore[] = {0x48, 0x8d, 0xa4, 0x24, 0x80, 0x00, 0x00, 0x00};
    static const uint8_t jump[] = {0xff, 0x25, 0, 0, 0, 0};
    if (!thunk || memcmp(thunk, head, sizeof(head)) != 0 || thunk[14] != 1 ||
        memcmp(thunk + 15, keep, sizeof(keep)) != 0 || thunk[22] != 0x9d ||
        memcmp(thunk + 23, restore, sizeof(restore)) != 0 ||
        memcmp(thunk + 31, kTaskUpdateBytes, kTaskUpdateHookBytes) != 0 ||
        memcmp(thunk + 48, jump, sizeof(jump)) != 0)
        return 0;
    uint64_t back = 0;
    memcpy(&back, thunk + 54, sizeof(back));
    return back == (uint64_t)(uintptr_t)(image + kTaskUpdateRva + kTaskUpdateHookBytes);
}

static atomic_int g_installed, g_enabled, g_pending_valid, g_busy;
static atomic_flag g_request_lock = ATOMIC_FLAG_INIT;
static volatile uint8_t g_title_menu_exit;
static volatile uint8_t g_event_return_title;
static Entry g_pending;
static uint8_t *g_image;
static TaskUpdate g_task_update;

typedef bool (CFB_GUEST_ABI *TitleTaskActive)(void);

size_t cfb_no_clothes_scene_count(void) { return COUNT(kEntries); }

const char *cfb_no_clothes_scene_section(size_t index) {
    return index < COUNT(kEntries) ? kEntries[index].section : NULL;
}

const char *cfb_no_clothes_scene_label(size_t index) {
    return index < COUNT(kEntries) ? kEntries[index].label : NULL;
}

int cfb_no_clothes_scene_build(size_t index, CfbNoClothesSceneRequest *out) {
    if (!out || index >= COUNT(kEntries)) return 0;
    const Entry *entry = &kEntries[index];
    memset(out, 0, sizeof(*out));
    out->scene = entry->scene;
    out->length = entry->length;
    memcpy(out->params, entry->params, sizeof(out->params));
    out->delay = entry->delay;
    out->pre_global = entry->pre_global;
    return 1;
}

static void lock_requests(void) {
    while (atomic_flag_test_and_set_explicit(&g_request_lock, memory_order_acquire)) {
    }
}

static void unlock_requests(void) { atomic_flag_clear_explicit(&g_request_lock, memory_order_release); }

int cfb_no_clothes_scene_request(size_t index) {
    if (index >= COUNT(kEntries) || !atomic_load_explicit(&g_installed, memory_order_acquire) ||
        !atomic_load_explicit(&g_enabled, memory_order_acquire))
        return 0;
    lock_requests();
    g_pending = kEntries[index];
    atomic_store_explicit(&g_pending_valid, 1, memory_order_release);
    unlock_requests();
    return 1;
}

int cfb_no_clothes_scenes_pending(void) {
    return atomic_load_explicit(&g_pending_valid, memory_order_acquire) ? 1 : 0;
}

int cfb_no_clothes_scenes_take_pending(CfbNoClothesSceneRequest *out) {
    if (!out) return 0;
    lock_requests();
    const int valid = atomic_exchange_explicit(&g_pending_valid, 0, memory_order_acq_rel);
    const Entry entry = g_pending;
    unlock_requests();
    if (!valid) return 0;
    memset(out, 0, sizeof(*out));
    out->scene = entry.scene;
    out->length = entry.length;
    memcpy(out->params, entry.params, sizeof(out->params));
    out->delay = entry.delay;
    out->pre_global = entry.pre_global;
    return 1;
}

static int consume_scene_request(void) {
    if (atomic_exchange_explicit(&g_busy, 1, memory_order_acq_rel)) return 0;
    if (g_event_return_title) {
        CfbNoClothesSceneRequest dropped;
        if (cfb_no_clothes_scenes_take_pending(&dropped))
            printf("No Clothes: F9 scene %d ignored while an event is playing\n", dropped.scene);
        atomic_store_explicit(&g_busy, 0, memory_order_release);
        return 0;
    }
    int consumed = 0;
    CfbNoClothesSceneRequest request;
    if (cfb_no_clothes_scenes_take_pending(&request) && g_image) {
        if (request.pre_global) {
            const uint32_t value = request.pre_global;
            memcpy(g_image + kSceneCategoryRva, &value, sizeof(value));
        }
        const SceneTransition transition = (SceneTransition)(uintptr_t)(g_image + kSceneTransitionRva);
        printf("No Clothes: F9 scene %d (%u bytes, delay %d)\n", request.scene, request.length, request.delay);
        g_event_return_title = request.scene == kSceneEventView ? 1 : 0;
        transition(request.scene, request.length ? (const void *)request.params : NULL, (int)request.length,
                   request.delay);
        consumed = 1;
    }
    atomic_store_explicit(&g_busy, 0, memory_order_release);
    return consumed;
}

int cfb_no_clothes_scene_menu_take(void) {
    if (!atomic_load_explicit(&g_installed, memory_order_acquire) ||
        !atomic_load_explicit(&g_enabled, memory_order_acquire) ||
        !atomic_load_explicit(&g_pending_valid, memory_order_acquire))
        return 0;
    if (!consume_scene_request()) return 0;
    g_title_menu_exit = 1;
    return 1;
}

static CFB_GUEST_ABI void task_update_hook(float delta) {
    g_task_update(delta);
    if (!atomic_load_explicit(&g_pending_valid, memory_order_acquire)) return;
    // The title scene runs a GFD fiber; its menu hook exits that fiber before the scene task is destroyed.
    if (g_image && ((TitleTaskActive)(uintptr_t)(g_image + kTitleTaskActiveRva))()) return;
    consume_scene_request();
}

static uint8_t *executable_page(void) {
#ifdef _WIN32
    return (uint8_t *)VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
    void *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return page == MAP_FAILED ? NULL : (uint8_t *)page;
#endif
}

static void flush_code(const void *address, size_t size) {
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), address, size);
#else
    __builtin___clear_cache((char *)address, (char *)address + size);
#endif
}

static uint8_t *build_menu_return_stub(uint8_t *image) {
    uint8_t *page = executable_page();
    if (!page) return NULL;
    uint8_t *p = page;
    const uint64_t flag = (uint64_t)(uintptr_t)&g_title_menu_exit;
    const uint64_t ret = (uint64_t)(uintptr_t)(image + kMenuReturnRva);
    const uint64_t label = (uint64_t)(uintptr_t)(image + kMenuLabelRva);
    const uint64_t resume = (uint64_t)(uintptr_t)(image + kMenuConfirmResumeRva);
    const uint8_t head[] = {0x48, 0xb8};
    const uint8_t body[] = {0x80, 0x38, 0x00, 0x0f, 0x84, 0x15, 0x00, 0x00, 0x00, 0xc6,
                            0x00, 0x00, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x49, 0xbb};
    const uint8_t jump_r11[] = {0x41, 0xff, 0xe3};
    const uint8_t label_sequence[] = {0x0f, 0xb7, 0x00, 0x3d, 0xff, 0xff, 0x00, 0x00, 0x49, 0xbb};
    memcpy(p, head, sizeof(head));
    memcpy(p + 2, &flag, 8);
    p += 10;
    memcpy(p, body, sizeof(body));
    p += sizeof(body);
    memcpy(p, &ret, 8);
    p += 8;
    memcpy(p, jump_r11, sizeof(jump_r11));
    p += sizeof(jump_r11);
    if ((size_t)(p - page) != 40) return NULL;
    memcpy(p, head, sizeof(head));
    memcpy(p + 2, &label, 8);
    p += 10;
    memcpy(p, label_sequence, sizeof(label_sequence));
    p += sizeof(label_sequence);
    memcpy(p, &resume, 8);
    p += 8;
    memcpy(p, jump_r11, sizeof(jump_r11));
    p += sizeof(jump_r11);
    flush_code(page, (size_t)(p - page));
    return page;
}

static uint8_t *build_event_return_stub(uint8_t *image) {
    uint8_t *page = executable_page();
    if (!page) return NULL;
    const uint64_t flag = (uint64_t)(uintptr_t)&g_event_return_title;
    const uint64_t resume = (uint64_t)(uintptr_t)(image + kEventExitArgsRva + kEventExitArgsBytes);
    const uint8_t lower[] = {0x41, 0x80, 0x3a, 0x00, 0x74, 0x14, 0x41, 0xc6, 0x02, 0x00, 0xbf,
                             0x02, 0x00, 0x00, 0x00, 0x31, 0xf6, 0x31, 0xd2, 0xb9, 0x02, 0x00,
                             0x00, 0x00, 0xeb, 0x0e, 0xbf, 0x0b, 0x00, 0x00, 0x00, 0x31, 0xf6,
                             0x31, 0xd2, 0xb9, 0x05, 0x00, 0x00, 0x00};
    memcpy(page, "\x49\xba", 2);
    memcpy(page + 2, &flag, sizeof(flag));
    memcpy(page + 10, lower, sizeof(lower));
    memcpy(page + 50, "\x49\xbb", 2);
    memcpy(page + 52, &resume, sizeof(resume));
    memcpy(page + 60, "\x41\xff\xe3", 3);
    flush_code(page, 63);
    return page;
}

int cfb_no_clothes_scenes_install(uint8_t *image, uint64_t size, const char *build, int online) {
    static const uint8_t menu_confirm[kMenuConfirmBytes] = {0x48, 0x8d, 0x05, 0x25, 0xd7, 0x60, 0x00, 0x0f,
                                                            0xb7, 0x00, 0x3d, 0xff, 0xff, 0x00, 0x00};
    static const uint8_t event_exit_args[kEventExitArgsBytes] = {
        0xbf, 0x0b, 0x00, 0x00, 0x00, 0x31, 0xf6, 0x31, 0xd2, 0xb9, 0x05, 0x00, 0x00, 0x00};
    if (online || !image || !build || strcmp(build, "CUSA14836-1.00") != 0 ||
        size < (uint64_t)kTaskUpdateRva + 0x80 || size < (uint64_t)kSceneCategoryRva + sizeof(uint32_t) ||
        size < (uint64_t)kMenuConfirmRva + kMenuConfirmBytes ||
        size < (uint64_t)kEventExitArgsRva + kEventExitArgsBytes)
        return 0;
    if (atomic_load_explicit(&g_installed, memory_order_acquire)) return 1;
    if (memcmp(image + kMenuConfirmRva, menu_confirm, sizeof(menu_confirm)) != 0) return 0;
    if (memcmp(image + kEventExitArgsRva, event_exit_args, sizeof(event_exit_args)) != 0) return 0;
    uint8_t *page = NULL;
    size_t patch_size = kTaskUpdateHookBytes;
    if (memcmp(image + kTaskUpdateRva, kTaskUpdateBytes, sizeof(kTaskUpdateBytes)) == 0) {
        page = executable_page();
        if (!page) return 0;
        memcpy(page, image + kTaskUpdateRva, kTaskUpdateHookBytes);
        const uint64_t resume = (uint64_t)(uintptr_t)(image + kTaskUpdateRva + kTaskUpdateHookBytes);
        const uint8_t jump[] = {0xff, 0x25, 0, 0, 0, 0};
        memcpy(page + kTaskUpdateHookBytes, jump, sizeof(jump));
        memcpy(page + kTaskUpdateHookBytes + sizeof(jump), &resume, sizeof(resume));
        g_task_update = (TaskUpdate)(void *)page;
    } else if (memcmp(image + kTaskUpdateRva, kTrampoline, sizeof(kTrampoline)) == 0) {
        uint64_t target = 0;
        memcpy(&target, image + kTaskUpdateRva + sizeof(kTrampoline), sizeof(target));
        if (!target || !probe_task_thunk((const uint8_t *)(uintptr_t)target, image)) {
            printf("No Clothes: F9 task scheduler hook differs\n");
            return 0;
        }
        g_task_update = (TaskUpdate)(uintptr_t)target;
        patch_size = 14;
    } else {
        printf("No Clothes: F9 task scheduler prologue differs\n");
        return 0;
    }
    uint8_t *menu_page = build_menu_return_stub(image);
    if (!menu_page) {
        printf("No Clothes: F9 menu return unavailable\n");
        return 0;
    }
    uint8_t *event_page = build_event_return_stub(image);
    if (!event_page) {
        printf("No Clothes: F9 event return unavailable\n");
        return 0;
    }
    uint8_t replacement[kTaskUpdateHookBytes];
    memset(replacement, 0x90, sizeof(replacement));
    const uint64_t hook = (uint64_t)(uintptr_t)&task_update_hook;
    replacement[0] = 0x49;
    replacement[1] = 0xbb;
    memcpy(replacement + 2, &hook, sizeof(hook));
    replacement[10] = 0x41;
    replacement[11] = 0xff;
    replacement[12] = 0xe3;
    uint8_t menu_replacement[kMenuConfirmBytes];
    memset(menu_replacement, 0x90, sizeof(menu_replacement));
    menu_replacement[0] = 0xff;
    menu_replacement[1] = 0x25;
    memset(menu_replacement + 2, 0, 4);
    const uint64_t menu_stub = (uint64_t)(uintptr_t)menu_page;
    memcpy(menu_replacement + 6, &menu_stub, sizeof(menu_stub));
    uint8_t event_replacement[kEventExitArgsBytes];
    memset(event_replacement, 0, sizeof(event_replacement));
    event_replacement[0] = 0xff;
    event_replacement[1] = 0x25;
    memset(event_replacement + 2, 0, 4);
    const uint64_t event_stub = (uint64_t)(uintptr_t)event_page;
    memcpy(event_replacement + 6, &event_stub, sizeof(event_stub));
    CfbPatchSet set = {0};
    char error[256] = "";
    if (!cfb_patch_add(&set, "No Clothes F9 scene list", kTaskUpdateRva, image + kTaskUpdateRva, replacement,
                       patch_size, error, sizeof(error)) ||
        !cfb_patch_add(&set, "No Clothes F9 menu return", kMenuConfirmRva, image + kMenuConfirmRva, menu_replacement,
                       sizeof(menu_replacement), error, sizeof(error)) ||
        !cfb_patch_add(&set, "No Clothes F9 event return", kEventExitArgsRva, image + kEventExitArgsRva,
                       event_replacement, sizeof(event_replacement), error, sizeof(error)) ||
        !cfb_patch_apply(image, size, &set, error, sizeof(error))) {
        printf("No Clothes: F9 scene list unavailable (%s)\n", error[0] ? error : "patch refused");
        return 0;
    }
    if (page) flush_code(page, 64);
    flush_code(image + kTaskUpdateRva, patch_size);
    flush_code(image + kMenuConfirmRva, sizeof(menu_replacement));
    flush_code(image + kEventExitArgsRva, sizeof(event_replacement));
    g_image = image;
    atomic_store_explicit(&g_installed, 1, memory_order_release);
    atomic_store_explicit(&g_enabled, 1, memory_order_release);
    return 1;
}

int cfb_no_clothes_scenes_installed(void) {
    return atomic_load_explicit(&g_installed, memory_order_acquire) ? 1 : 0;
}

int cfb_no_clothes_scenes_enabled(void) {
    return atomic_load_explicit(&g_installed, memory_order_acquire) &&
                   atomic_load_explicit(&g_enabled, memory_order_acquire)
               ? 1
               : 0;
}

void cfb_no_clothes_scenes_set_enabled(int enabled) {
    atomic_store_explicit(&g_enabled, enabled != 0, memory_order_release);
}

void cfb_no_clothes_scenes_reset(void) {
    atomic_store_explicit(&g_installed, 0, memory_order_release);
    atomic_store_explicit(&g_enabled, 0, memory_order_release);
    atomic_store_explicit(&g_pending_valid, 0, memory_order_release);
    atomic_store_explicit(&g_busy, 0, memory_order_release);
    atomic_flag_clear_explicit(&g_request_lock, memory_order_release);
    g_title_menu_exit = 0;
    g_event_return_title = 0;
    g_image = NULL;
    g_task_update = NULL;
}
