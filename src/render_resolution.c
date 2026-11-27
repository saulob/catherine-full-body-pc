#include "render_resolution.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define ANY CFB_ANY

const CfbResolution cfb_resolutions[CFB_RESOLUTION_COUNT] = {
    {"native", "Native (1920x1080)", 1920, 1080}, {"480p", "480p (854x480)", 854, 480},
    {"720p", "720p (1280x720)", 1280, 720},       {"1440p", "1440p (2560x1440)", 2560, 1440},
    {"1800p", "1800p (3200x1800)", 3200, 1800},   {"4K", "4K (3840x2160)", 3840, 2160},
};

int cfb_resolution_find(const char *key) {
    for (int i = 0; key && i < CFB_RESOLUTION_COUNT; ++i)
        if (!strcmp(key, cfb_resolutions[i].key)) return i;
    return -1;
}

int cfb_resolution_index(const char *key) {
    const int index = cfb_resolution_find(key);
    return index < 0 ? 0 : index;
}

static const CfbResolutionSites kSites[] = {
    {"CUSA14836-1.00", 0xe17a0, 0x5acd60, 0x40a84d, 0x413df0, 0x415c32, 0x4024c3, 0x970158, 0x40cf00, 0x40bb0e,
     0x417df0, 0xba3e90},
};

const CfbResolutionSites *cfb_resolution_sites(const char *build) {
    for (size_t i = 0; build && i < sizeof(kSites) / sizeof(*kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* The full-size equivalents of the targets that follow the render size (15 full, 3 at half and 16 at quarter size: 16.75)
 * at 8 bytes a pixel, with room for tile padding. */
#define TARGET_BYTES_PER_PIXEL 160u
#define HEAP_STEP (UINT64_C(2) << 20)
#define MAX_SIDE 8192

uint64_t cfb_resolution_heap_growth(int width, int height) {
    if (width <= 0 || height <= 0 || width > MAX_SIDE || height > MAX_SIDE) return 0;
    const uint64_t pixels = (uint64_t)width * (uint64_t)height;
    const uint64_t native = (uint64_t)CFB_NATIVE_WIDTH * CFB_NATIVE_HEIGHT;
    if (pixels <= native) return 0;
    const uint64_t bytes = (pixels - native) * TARGET_BYTES_PER_PIXEL;
    return (bytes + HEAP_STEP - 1) / HEAP_STEP * HEAP_STEP;
}

/* Copies the start-up settings, then fills the rest of the engine's start-up block. */
static const short kConfigLoad[] = {
    0xbe, 0x98, 0x00, 0x00, 0x00, 0x48, 0x89, 0xdf, 0x49, 0x8b, 0x06, 0x48, 0x89, 0x45, 0xe8, 0xe8, ANY,  ANY,
    ANY,  ANY,  0xc5, 0xfc, 0x10, 0x05, ANY,  ANY,  ANY,  ANY,  0x48, 0x8d, 0x0d, ANY,  ANY,  ANY,  ANY,  0x48,
    0x8d, 0x15, ANY,  ANY,  ANY,  ANY,  0x48, 0xb8, 0x00, 0x00, 0x00, 0x04, 0x1e, 0x00, 0x00, 0x00,
};
enum { kConfigLoadAt = 20, kConfigLoadLength = 8 };

static const uint32_t kConfig[8] = {0, CFB_NATIVE_WIDTH, CFB_NATIVE_HEIGHT, 32, 30, 0, 0x40000000u, 0x02000000u};
enum { kConfigWidth = 4, kConfigHeight = 8 };

static const short kReflection[] = {
    0x4c, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,  0xbf, 0x80, 0x07, 0x00, 0x00, 0xbe, 0x38, 0x04, 0x00, 0x00, 0xba,
    0x0c, 0xc7, 0xfa, 0x00, 0x31, 0xc9, 0x48, 0x89, 0x83, 0xa8, 0x16, 0x00, 0x00, 0xe8, ANY,  ANY,  ANY,  ANY,
};
enum { kReflectionNameEnd = 7, kReflectionWidth = 8, kReflectionHeight = 13, kReflectionCall = 31 };
static const char kReflectionName[] = "reflectionMap";

/* rbx = the GPU heap size, then sceKernelAllocateDirectMemory. */
static const short kHeapReader[] = {
    0x4c, 0x8b, 0x35, ANY,  ANY,  ANY,  ANY,  0x48, 0x8d, 0x0d, ANY,  ANY,  ANY,  ANY,  0x49, 0x8b, 0x06,
    0x48, 0x89, 0x45, 0xe8, 0x48, 0xc7, 0x45, 0xe0, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x19, 0xe8,
};
enum { kHeapReaderAt = 7 };

/* The system heap: all direct memory less the GPU heap and 1 MiB. */
static const short kSystemHeapReader[] = {
    0xe8, ANY,  ANY,  ANY,  ANY,  0x48, 0x89, 0xc3, 0x48, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,
    0x4c, 0x8d, 0x0d, ANY,  ANY,  ANY,  ANY,  0x31, 0xff, 0xb9, 0x00, 0x00, 0x20, 0x00, 0x45,
    0x31, 0xc0, 0x4c, 0x89, 0xf6, 0x48, 0x2b, 0x18, 0x48, 0x81, 0xc3, 0x00, 0x00, 0xf0, 0xff,
};
enum { kSystemHeapReaderAt = 8 };

static const uint64_t kHeapSize = UINT64_C(0x80000000);

/* mov eax, [graphics + 0x50]; ret and the same for +0x54; the safe area query after them tells them from an unused
 * pair of the same getters. */
static const short kScreenGetters[] = {
    0x48, 0x8d, 0x05, ANY,  ANY,  ANY,  ANY,  0x8b, 0x40, 0x50, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x8d,
    0x05, ANY,  ANY,  ANY,  ANY,  0x8b, 0x40, 0x54, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x8d, 0x05, ANY,
    ANY,  ANY,  ANY,  0x48, 0x8d, 0x15, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x2c, 0x88, 0x94, 0x1c, 0x00, 0x00,
};
enum { kWidthGetter = 0, kHeightGetter = 16, kSafeAreaGraphics = 39, kGetterLength = 11 };

/* The frame's shader constants: (1.0, 0.5), then width * 0.5 and height * 0.5 from the graphics globals. */
static const short kFrameScreen[] = {
    0x4c, 0x8d, 0x25, ANY,  ANY,  ANY,  ANY,  0x89, 0xfb, 0x4d, 0x8b, 0xb4, 0x24, 0x08, 0x01, 0x00, 0x00, 0x4c,
    0x89, 0xf7, 0xe8, ANY,  ANY,  ANY,  ANY,  0x48, 0xb8, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x00, 0x3f, 0x41,
    0xc7, 0x86, 0x14, 0x03, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x41, 0xc7, 0x86, 0x78, 0x05, 0x00, 0x00, 0xff,
    0xff, 0xff, 0xff, 0xc5, 0xfa, 0x10, 0x0d, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x10, 0x15, ANY,  ANY,  ANY,
    ANY,  0x4c, 0x8d, 0x3d, ANY,  ANY,  ANY,  ANY,  0x48, 0x63, 0xdb, 0x49, 0x89, 0x46, 0x10, 0x41, 0x8b, 0x44,
    0x24, 0x50, 0xc4, 0xe1, 0xfa, 0x2a, 0xc0, 0xc5, 0xfa, 0x59, 0xc1, 0xc4, 0xc1, 0x7a, 0x11, 0x46, 0x18, 0x41,
    0x8b, 0x44, 0x24, 0x54, 0xc4, 0xe1, 0xe2, 0x2a, 0xc0, 0xc5, 0xfa, 0x59, 0xc1, 0xc4, 0xc1, 0x7a, 0x11, 0x46,
    0x1c,
};
enum { kFrameHalfScale = 57, kFrameWidth = 87, kFrameHeight = 107, kFrameLoadLength = 5 };

/* The whole target-bind screen size: (1.0, 0.5), the half size, the size and its reciprocal, the dirty bit. */
static const short kScreenSetter[] = {
    0xc5, 0xfa, 0x10, 0x15, ANY,  ANY,  ANY,  ANY,  0x48, 0xb8, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x00, 0x3f,
    0x48, 0x89, 0x47, 0x10, 0xc5, 0xfa, 0x59, 0xda, 0xc5, 0xf2, 0x59, 0xd2, 0xc5, 0xfa, 0x11, 0x5f, 0x18, 0xc5,
    0xfa, 0x10, 0x1d, ANY,  ANY,  ANY,  ANY,  0xc5, 0xfa, 0x11, 0x57, 0x1c, 0xc5, 0xfa, 0x11, 0x87, 0x60, 0x03,
    0x00, 0x00, 0xc5, 0xfa, 0x11, 0x8f, 0x64, 0x03, 0x00, 0x00, 0xc5, 0xe2, 0x5e, 0xc0, 0xc5, 0xe2, 0x5e, 0xc9,
    0xc5, 0xfa, 0x11, 0x87, 0x68, 0x03, 0x00, 0x00, 0xc5, 0xfa, 0x11, 0x8f, 0x6c, 0x03, 0x00, 0x00, 0x80, 0x8f,
    0x14, 0x03, 0x00, 0x00, 0x01, 0xc3,
};
enum { kSetterHalfScale = 0, kSetterOne = 35, kSetterJumpLength = 14 };

#define COUNT(a) (sizeof(a) / sizeof(*(a)))

static const CfbLocator kLocators[] = {
    {"start-up settings copy", kConfigLoad, COUNT(kConfigLoad)},
    {"reflectionMap target", kReflection, COUNT(kReflection)},
    {"GPU heap allocation", kHeapReader, COUNT(kHeapReader)},
    {"system heap allocation", kSystemHeapReader, COUNT(kSystemHeapReader)},
    {"screen size getters", kScreenGetters, COUNT(kScreenGetters)},
    {"frame 2D half size", kFrameScreen, COUNT(kFrameScreen)},
    {"target-bind screen size", kScreenSetter, COUNT(kScreenSetter)},
};

const CfbLocator *cfb_resolution_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

static int fail(char *error, size_t size, const char *what) {
    if (error && size) snprintf(error, size, "%s", what);
    return 0;
}

static int anchored(const uint8_t *image, uint64_t size, uint64_t start, const short *pattern, size_t count) {
    uint64_t first = 0;
    return start <= size && cfb_pattern_at(image, size, start, pattern, count) &&
           cfb_pattern_count(image, size, pattern, count, 2, &first) == 1 && first == start;
}

static int valid_target(const CfbResolution *target) {
    for (int i = 0; i < CFB_RESOLUTION_COUNT; ++i)
        if (target == &cfb_resolutions[i]) return 1;
    return 0;
}

static int float_at(const uint8_t *image, uint64_t size, uint64_t at, float expected) {
    float value;
    if (at == UINT64_MAX || at > size || size - at < sizeof(value)) return 0;
    memcpy(&value, image + at, sizeof(value));
    return value == expected;
}

/* The 2D layer's screen: the getters answer the canvas, and the frame and target-bind half sizes come from it. */
static int plan_ui_canvas(const uint8_t *image, uint64_t size, const CfbResolutionSites *sites, uint64_t screen_setter,
                          CfbPatchSet *set, char *error, size_t error_size) {
    if (!screen_setter) return fail(error, error_size, "no UI canvas routine");
    if (!anchored(image, size, sites->screen_getters, kScreenGetters, COUNT(kScreenGetters)) ||
        cfb_rel32_target(image, size, sites->screen_getters + kWidthGetter, 7) != sites->graphics ||
        cfb_rel32_target(image, size, sites->screen_getters + kHeightGetter, 7) != sites->graphics ||
        cfb_rel32_target(image, size, sites->screen_getters + kSafeAreaGraphics, 7) != sites->graphics)
        return fail(error, error_size, "the screen size getters differ");
    if (!anchored(image, size, sites->frame_screen, kFrameScreen, COUNT(kFrameScreen)) ||
        cfb_rel32_target(image, size, sites->frame_screen, 7) != sites->graphics ||
        !float_at(image, size, cfb_rel32_target(image, size, sites->frame_screen + kFrameHalfScale, 8), 0.5f))
        return fail(error, error_size, "the frame's 2D half size differs");
    if (!anchored(image, size, sites->screen_setter, kScreenSetter, COUNT(kScreenSetter)) ||
        !float_at(image, size, cfb_rel32_target(image, size, sites->screen_setter + kSetterHalfScale, 8), 0.5f) ||
        !float_at(image, size, cfb_rel32_target(image, size, sites->screen_setter + kSetterOne, 8), 1.0f))
        return fail(error, error_size, "the target-bind screen size differs");

    uint8_t width_getter[kGetterLength] = {0xb8, 0, 0, 0, 0, 0xc3, 0x0f, 0x1f, 0x44, 0x00, 0x00}; /* mov eax, n; ret */
    uint8_t height_getter[kGetterLength];
    const uint32_t ui_width = CFB_UI_WIDTH, ui_height = CFB_UI_HEIGHT;
    memcpy(width_getter + 1, &ui_width, 4);
    memcpy(height_getter, width_getter, sizeof(height_getter));
    memcpy(height_getter + 1, &ui_height, 4);
    uint8_t frame_width[kFrameLoadLength] = {0xb8}, frame_height[kFrameLoadLength] = {0xb8};
    memcpy(frame_width + 1, &ui_width, 4);
    memcpy(frame_height + 1, &ui_height, 4);
    uint8_t jump[kSetterJumpLength] = {0xff, 0x25, 0, 0, 0, 0}; /* jmp [rip]; the address follows */
    memcpy(jump + 6, &screen_setter, 8);

    const uint64_t getters = sites->screen_getters, frame = sites->frame_screen;
    return cfb_patch_add(set, "screen width getter", getters + kWidthGetter, image + getters + kWidthGetter,
                         width_getter, kGetterLength, error, error_size) &&
           cfb_patch_add(set, "screen height getter", getters + kHeightGetter, image + getters + kHeightGetter,
                         height_getter, kGetterLength, error, error_size) &&
           cfb_patch_add(set, "frame 2D half width", frame + kFrameWidth, image + frame + kFrameWidth, frame_width,
                         kFrameLoadLength, error, error_size) &&
           cfb_patch_add(set, "frame 2D half height", frame + kFrameHeight, image + frame + kFrameHeight, frame_height,
                         kFrameLoadLength, error, error_size) &&
           cfb_patch_add(set, "target-bind screen size", sites->screen_setter, image + sites->screen_setter, jump,
                         kSetterJumpLength, error, error_size);
}

int cfb_resolution_plan(const uint8_t *image, uint64_t size, const CfbResolutionSites *sites,
                        const CfbResolution *target, uint64_t screen_setter, CfbPatchSet *out, char *error,
                        size_t error_size) {
    memset(out, 0, sizeof(*out));
    if (!target || !valid_target(target)) return fail(error, error_size, "not a listed render resolution");
    if (target->width == CFB_NATIVE_WIDTH && target->height == CFB_NATIVE_HEIGHT) return 1;
    if (!sites) return fail(error, error_size, "not a supported game build");
    if (sites->config_load < kConfigLoadAt ||
        !anchored(image, size, sites->config_load - kConfigLoadAt, kConfigLoad, COUNT(kConfigLoad)))
        return fail(error, error_size, "the start-up settings copy differs");
    if (cfb_rel32_target(image, size, sites->config_load, kConfigLoadLength) != sites->config)
        return fail(error, error_size, "the start-up settings are not where they are copied from");
    if (sites->config > size || size - sites->config < sizeof(kConfig) ||
        memcmp(image + sites->config, kConfig, sizeof(kConfig)))
        return fail(error, error_size, "the start-up settings are not 1920x1080 at 30 frames a second");
    if (!anchored(image, size, sites->reflection, kReflection, COUNT(kReflection)))
        return fail(error, error_size, "the reflection target differs");
    const uint64_t name = cfb_rel32_target(image, size, sites->reflection, kReflectionNameEnd);
    if (name == UINT64_MAX || size - name < sizeof(kReflectionName) ||
        memcmp(image + name, kReflectionName, sizeof(kReflectionName)))
        return fail(error, error_size, "the reflection target is not reflectionMap");
    if (cfb_rel32_target(image, size, sites->reflection + kReflectionCall, 5) != sites->create_target)
        return fail(error, error_size, "the reflection target is not made by the render target constructor");
    if (sites->heap_reader < kHeapReaderAt ||
        !anchored(image, size, sites->heap_reader - kHeapReaderAt, kHeapReader, COUNT(kHeapReader)) ||
        cfb_rel32_target(image, size, sites->heap_reader, 7) != sites->heap)
        return fail(error, error_size, "the GPU heap allocation differs");
    if (sites->system_heap_reader < kSystemHeapReaderAt ||
        !anchored(image, size, sites->system_heap_reader - kSystemHeapReaderAt, kSystemHeapReader,
                  COUNT(kSystemHeapReader)) ||
        cfb_rel32_target(image, size, sites->system_heap_reader, 7) != sites->heap)
        return fail(error, error_size, "the system heap allocation differs");
    uint64_t heap;
    if (sites->heap > size || size - sites->heap < sizeof(heap)) return fail(error, error_size, "the GPU heap differs");
    memcpy(&heap, image + sites->heap, sizeof(heap));
    if (heap != kHeapSize) return fail(error, error_size, "the GPU heap is not 2 GiB");

    const uint32_t width = (uint32_t)target->width, height = (uint32_t)target->height;
    const uint32_t native_width = CFB_NATIVE_WIDTH, native_height = CFB_NATIVE_HEIGHT;
    CfbPatchSet set = {0};
    int ok = cfb_patch_add(&set, "render width", sites->config + kConfigWidth, &native_width, &width, 4, error,
                           error_size) &&
             cfb_patch_add(&set, "render height", sites->config + kConfigHeight, &native_height, &height, 4, error,
                           error_size) &&
             cfb_patch_add(&set, "reflection width", sites->reflection + kReflectionWidth, &native_width, &width, 4,
                           error, error_size) &&
             cfb_patch_add(&set, "reflection height", sites->reflection + kReflectionHeight, &native_height, &height,
                           4, error, error_size);
    const uint64_t grown = kHeapSize + cfb_resolution_heap_growth(target->width, target->height);
    if (ok && grown != kHeapSize)
        ok = cfb_patch_add(&set, "GPU heap size", sites->heap, &kHeapSize, &grown, sizeof(grown), error, error_size);
    if (!ok || !plan_ui_canvas(image, size, sites, screen_setter, &set, error, error_size) ||
        !cfb_patch_check(image, size, &set, error, error_size))
        return 0;
    *out = set;
    return 1;
}

#define UI_LOGGED_SIZES 16

static int canvas_width, canvas_height; /* the render size; 0 when off */
static CfbUiLog canvas_log;
static _Atomic uint32_t logged_sizes[UI_LOGGED_SIZES];

void cfb_ui_canvas_start(int render_width, int render_height, CfbUiLog log) {
    const int on = render_width > 0 && render_height > 0 && render_width <= MAX_SIDE && render_height <= MAX_SIDE;
    canvas_width = on ? render_width : 0;
    canvas_height = on ? render_height : 0;
    canvas_log = log;
    for (size_t i = 0; i < UI_LOGGED_SIZES; ++i) atomic_store(&logged_sizes[i], 0);
}

int cfb_ui_half_size(float width, float height, float half[2]) {
    const int canvas = canvas_width && width == (float)canvas_width && height == (float)canvas_height;
    half[0] = (canvas ? (float)CFB_UI_WIDTH : width) * 0.5f;
    half[1] = (canvas ? (float)CFB_UI_HEIGHT : height) * 0.5f;
    return canvas;
}

/* DEBUG_SAULO: each distinct target size once, for the next gameplay test. */
static void log_target(float width, float height, int canvas) {
    if (!canvas_log || width < 1.0f || height < 1.0f || width > MAX_SIDE || height > MAX_SIDE) return;
    const uint32_t key = (uint32_t)width << 16 | (uint32_t)height;
    for (size_t i = 0; i < UI_LOGGED_SIZES; ++i) {
        uint32_t seen = atomic_load(&logged_sizes[i]);
        if (seen == key) return;
        if (!seen && atomic_compare_exchange_strong(&logged_sizes[i], &seen, key)) {
            char line[160];
            snprintf(line, sizeof(line), "DEBUG_SAULO UI: target %ux%u, viewport %ux%u, 2D drawn %s", (unsigned)width,
                     (unsigned)height, (unsigned)width, (unsigned)height,
                     canvas ? "from the 1920x1080 canvas" : "in its own pixels");
            canvas_log(line);
            return;
        }
        if (seen == key) return;
    }
}

CFB_GUEST_ABI void cfb_ui_screen_size(uint8_t *constants, float width, float height) {
    static const float scale[2] = {1.0f, 0.5f};
    float half[2], size[4] = {width, height, 1.0f / width, 1.0f / height};
    const int canvas = cfb_ui_half_size(width, height, half);
    memcpy(constants + CFB_SCREEN_SCALE, scale, sizeof(scale));
    memcpy(constants + CFB_SCREEN_HALF, half, sizeof(half));
    memcpy(constants + CFB_SCREEN_SIZE, size, sizeof(size));
    constants[CFB_SCREEN_DIRTY] |= 1;
    log_target(width, height, canvas);
}
