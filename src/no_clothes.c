#include "no_clothes.h"

#include <stdio.h>
#include <string.h>

#define ANY CFB_ANY
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

enum {
    TABLE_READ_AT = 0x38,
    GEOMETRY_TYPE = 4,
    GEOMETRY_FLAGS_AT = 0x20,
    GEOMETRY_ATTRIBUTES_AT = 0x30,
    GEOMETRY_VERTICES_AT = 0x34,
    GEOMETRY_MATERIAL_AT = 0x60,
    MATERIAL_NAME_TEXT_AT = 0x90 + 8,
    GEOMETRY_HIDDEN = 0x20,
    LOG_LINES = 64
};

static const CfbNoClothesSites kSites[] = {
    {"CUSA14836-1.00", 0xa9dc90, 0x65ebdf, 0x3c6d20, 0x3c6b10, 0x3c570f, 0x3c7122, 0x3c725f, 0x3c525a, 0x3d0970,
     0x3fb7b0},
};

const CfbNoClothesSites *cfb_no_clothes_sites(const char *build) {
    for (size_t i = 0; build && i < COUNT(kSites); ++i)
        if (!strcmp(build, kSites[i].build)) return &kSites[i];
    return NULL;
}

/* Clothing geometries of the models the launcher substitutes or leaves in place: Vincent's boxers, bandage and their
 * drawstring and outline hulls (normal models), the clothing, hat, apron, shoes and outline hulls of the body models
 * from Patch.cpk served for the other characters (Catherine, Erica, Orlando and Rin), the separate clothing,
 * bandage, shoe, chain, outline and embedded bracelet meshes of the title and main menu character models. */
static const CfbNoClothesPart kParts[] = {
    {"pant", 344, 0x112, "Vincent nightmare"},
    {"pant2", 171, 0x112, "Vincent nightmare"},
    {"pant", 603, 0x112, "Vincent apartment"},
    {"pant ura", 622, 0x112, "Vincent apartment"},
    {"houtai", 172, 0x112, "Vincent bandage"},
    {"vinc_s_line_1_1", 44, 0x112, "Vincent apartment"},
    {"vinc_body_line", 3175, 0x112, "Vincent nightmare outline"},
    {"vinc_body_line_1", 171, 0x112, "Vincent nightmare outline"},
    {"vinc_s_line_1_1_1", 11519, 0x112, "Vincent apartment outline"},
    {"vinc_s_line_1_1_1", 11398, 0x112, "Vincent apartment outline"},
    {"40_bra", 1257, 0x112, "Catherine clothing"},
    {"40_body_o", 6920, 0x112, "Catherine outline"},
    {"epron", 771, 0x112, "Erica apron"},
    {"body_red", 1075, 0x112, "Erica clothing"},
    {"body_40_outline", 7355, 0x112, "Erica outline"},
    {"body_a", 294, 0x112, "Orlando hat"},
    {"body_b", 280, 0x112, "Orlando hat"},
    {"body_a:1", 294, 0x112, "Orlando hat"},
    {"body_b:1", 280, 0x112, "Orlando hat"},
    {"orlando_hat_outline", 574, 0x112, "Orlando hat outline"},
    {"rin_body_40", 2466, 0x112, "Rin clothing"},
    {"rin_enamel_40", 526, 0x112, "Rin shoes"},
    {"rin_body40_outline", 7613, 0x112, "Rin outline"},
    {"vinc_body_line_1", 3346, 0x112, "Vincent title outline"},
    {"wire", 694, 0x112, "Vincent title bandages"},
    {"rin_body", 2938, 0x112, "Rin title clothing"},
    {"rin_enamel", 800, 0x112, "Rin title shoes"},
    {"rin_body_outline", 8422, 0x112, "Rin title outline"},
    {"body_bMt", 2815, 0x112, "Katherine title clothing"},
    {"body_lace", 162, 0x112, "Katherine title lace"},
    {"body_lace:1", 588, 0x112, "Katherine title lace"},
    {"body_outlineMt:1", 7979, 0x112, "Katherine title outline"},
    {"body_3", 67, 0x112, "Catherine title chains"},
    {"body_4", 28, 0x112, "Catherine title chains"},
    {"rin_metal_br", 396, 0x112, "Rin title bracelet"},
    {"rin_glass_br", 154, 0x112, "Rin title bracelet"},
    {"rin_black_br", 49, 0x112, "Rin title bracelet"},
    {"rin_light_br", 198, 0x112, "Rin title bracelet"},
    {"bracelet_bure_outline", 445, 0x112, "Rin title bracelet outline"},
    {"rin_glass_br_1", 154, 0x112, "Rin title bracelet"},
    {"body_aMt", 5673, 0x112, "Catherine title body"},
    {"body_nail", 222, 0x112, "Catherine title nails"},
    {"body_outlineMt", 5532, 0x112, "Catherine title outline"},
    {"body_outline", 5385, 0x112, "Katherine title outline"},
    {"body_aMt", 1748, 0x112, "Catherine select clothing"},
    {"body_bMt", 958, 0x112, "Catherine select clothing"},
    {"body_cMt", 222, 0x112, "Catherine select nails"},
    {"catherine_innerMt", 179, 0x112, "Catherine select underwear"},
    {"body_1", 119, 0x112, "Katherine select clothing"},
    {"body_2", 28, 0x112, "Katherine select clothing"},
    {"body_aMt", 1680, 0x112, "Catherine puzzle clothing"},
    {"body_bMt", 950, 0x112, "Catherine puzzle clothing"},
    {"body_lace", 72, 0x112, "Catherine puzzle lace"},
    {"body_lace:1", 179, 0x112, "Catherine puzzle lace"},
    {"body_aMt", 42, 0x112, "Catherine puzzle clothing"},
    {"body_outlineMt", 2383, 0x112, "Catherine puzzle outline"},
    {"body_1", 579, 0x112, "Katherine puzzle clothing"},
    {"body", 1561, 0x112, "Katherine puzzle clothing"},
    {"rin_body", 3664, 0x112, "Rin puzzle clothing"},
    {"rin_body_outline", 9211, 0x112, "Rin puzzle outline"},
};

const CfbNoClothesPart *cfb_no_clothes_parts(size_t *count) {
    *count = COUNT(kParts);
    return kParts;
}

int cfb_no_clothes_identify(const char *material, uint32_t vertices, uint32_t attributes) {
    for (size_t i = 0; material && i < COUNT(kParts); ++i)
        if (kParts[i].vertices == vertices && kParts[i].attributes == attributes && !strcmp(kParts[i].material, material))
            return (int)i;
    return -1;
}

/* The setter: flag 0x20 of +0x20 set when the argument is false. */
static const short kSetVisible[] = {0x8b, 0x47, 0x20, 0x89, 0xc1, 0x83, 0xe0, 0xdf, 0x83, 0xc9, 0x20,
                                    0x40, 0x84, 0xf6, 0x0f, 0x44, 0xc1, 0x89, 0x47, 0x20, 0xc3};
static const short kReadPrologue[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53};
/* mov [r12 + 0x60], rbx; add rbx, 0xd8; mov rdi, rbx; call; or byte [r12 + 0x20], 2 */
static const short kMaterialStore[] = {0x49, 0x89, 0x5c, 0x24, 0x60, 0x48, 0x81, 0xc3, 0xd8, 0x00, 0x00, 0x00, 0x48,
                                       0x89, 0xdf, 0xe8, ANY,  ANY,  ANY,  ANY,  0x41, 0x80, 0x4c, 0x24, 0x20, 0x02};
static const short kAuthoredHidden[] = {0x41, 0x80, 0x4c, 0x24, 0x20, 0x20};
/* mov eax, [r14 + 0x20]; test al, 0x20; jz; or byte [rbx + 0x20], 0x20 */
static const short kCloneHidden[] = {0x41, 0x8b, 0x46, 0x20, 0xa8, 0x20, 0x0f, 0x84, ANY,
                                     ANY,  ANY,  ANY,  0x80, 0x4b, 0x20, 0x20};
/* mov [rbx + 0x30], r15d; mov [rbx + 0x48], r14d; mov [rbx + 0x34], r12d */
static const short kCounts[] = {0x44, 0x89, 0x7b, 0x30, 0x44, 0x89, 0x73, 0x48, 0x44, 0x89, 0x63, 0x34};
/* mov rdi, [r12 + rbx*8]; mov rsi, r14; mov edx, r13d; add rdi, 0x90 */
static const short kMaterialName[] = {0x49, 0x8b, 0x3c, 0xdc, 0x4c, 0x89, 0xf6, 0x44, 0x89,
                                      0xea, 0x48, 0x81, 0xc7, 0x90, 0x00, 0x00, 0x00};
static const short kStringText[] = {0x48, 0x89, 0xf8, 0x48, 0x8b, 0x78, 0x08};
static const short kTypeName[] = {'g', 'e', 'o', 'm', 'e', 't', 'r', 'y', 0};

static const CfbLocator kLocators[] = {
    {"geometry visibility setter", kSetVisible, COUNT(kSetVisible)},
    {"geometry reader material", kMaterialStore, COUNT(kMaterialStore)},
    {"geometry clone hidden flag", kCloneHidden, COUNT(kCloneHidden)},
};

const CfbLocator *cfb_no_clothes_locators(size_t *count) {
    *count = COUNT(kLocators);
    return kLocators;
}

typedef struct {
    const char *what;
    uint32_t offset;
    const short *pattern;
    size_t count;
} Site;

static int check_code(const uint8_t *image, uint64_t size, const CfbNoClothesSites *s, char *error, size_t error_size) {
    const Site sites[] = {
        {"visibility setter", s->set_visible, kSetVisible, COUNT(kSetVisible)},
        {"geometry reader", s->read, kReadPrologue, COUNT(kReadPrologue)},
        {"reader material", s->material_store, kMaterialStore, COUNT(kMaterialStore)},
        {"authored hidden flag", s->authored_hidden, kAuthoredHidden, COUNT(kAuthoredHidden)},
        {"clone hidden flag", s->clone_hidden, kCloneHidden, COUNT(kCloneHidden)},
        {"vertex counts", s->counts, kCounts, COUNT(kCounts)},
        {"material name", s->material_name, kMaterialName, COUNT(kMaterialName)},
        {"name text", s->string_text, kStringText, COUNT(kStringText)},
        {"type name", s->type_name, kTypeName, COUNT(kTypeName)},
    };
    for (size_t i = 0; i < COUNT(sites); ++i) {
        if (!cfb_pattern_at(image, size, sites[i].offset, sites[i].pattern, sites[i].count)) {
            snprintf(error, error_size, "the %s differs at 0x%x", sites[i].what, sites[i].offset);
            return 0;
        }
    }
    return 1;
}

static int read_slot(const uint8_t *image, uint64_t size, uint64_t offset, uint64_t *value) {
    if (offset > size || size - offset < 8) return 0;
    memcpy(value, image + offset, 8);
    return 1;
}

typedef void *(CFB_GUEST_ABI *GeometryRead)(void *reader);

static uintptr_t original_read;
static int installed, enabled, online;
static uint32_t counts_hidden, counts_kept, counts_incompatible, log_lines;

int cfb_no_clothes_install(uint8_t *image, uint64_t size, const CfbNoClothesSites *sites, uint64_t handler,
                           char *error, size_t error_size) {
    if (!sites) {
        snprintf(error, error_size, "this game version is not supported");
        return 0;
    }
    if (!image || !handler || !check_code(image, size, sites, error, error_size)) return 0;
    const uint64_t base = (uint64_t)(uintptr_t)image;
    const uint64_t read_at = (uint64_t)sites->table + TABLE_READ_AT;
    uint64_t name = 0, read = 0;
    if (!read_slot(image, size, sites->table, &name) || !read_slot(image, size, read_at, &read) ||
        name != base + sites->type_name || read != base + sites->read) {
        snprintf(error, error_size, "the relocated geometry table differs at 0x%x", sites->table);
        return 0;
    }
    __atomic_store_n(&original_read, (uintptr_t)read, __ATOMIC_RELEASE);
    memcpy(image + read_at, &handler, 8);
    __atomic_store_n(&installed, 1, __ATOMIC_RELEASE);
    return 1;
}

int cfb_no_clothes_uninstall(uint8_t *image, uint64_t size, const CfbNoClothesSites *sites, uint64_t handler) {
    uint64_t current = 0;
    if (!sites || !image || !read_slot(image, size, (uint64_t)sites->table + TABLE_READ_AT, &current) ||
        current != handler || !__atomic_load_n(&original_read, __ATOMIC_ACQUIRE))
        return 0;
    const uint64_t read = __atomic_load_n(&original_read, __ATOMIC_ACQUIRE);
    memcpy(image + sites->table + TABLE_READ_AT, &read, 8);
    __atomic_store_n(&installed, 0, __ATOMIC_RELEASE);
    return 1;
}

int cfb_no_clothes_installed(void) {
    return __atomic_load_n(&installed, __ATOMIC_ACQUIRE);
}

void cfb_no_clothes_set_enabled(int value) {
    __atomic_store_n(&enabled, value != 0, __ATOMIC_RELEASE);
}

int cfb_no_clothes_enabled(void) {
    return __atomic_load_n(&enabled, __ATOMIC_ACQUIRE) && !__atomic_load_n(&online, __ATOMIC_ACQUIRE);
}

void cfb_no_clothes_set_online(int value) {
    __atomic_store_n(&online, value != 0, __ATOMIC_RELEASE);
}

int cfb_no_clothes_online_locked(void) {
    return __atomic_load_n(&online, __ATOMIC_ACQUIRE);
}

void cfb_no_clothes_counts(CfbNoClothesCounts *out) {
    out->hidden = __atomic_load_n(&counts_hidden, __ATOMIC_RELAXED);
    out->kept = __atomic_load_n(&counts_kept, __ATOMIC_RELAXED);
    out->incompatible = __atomic_load_n(&counts_incompatible, __ATOMIC_RELAXED);
}

static int take_log_line(void) {
    return __atomic_fetch_add(&log_lines, 1, __ATOMIC_RELAXED) < LOG_LINES;
}

void cfb_no_clothes_inspect(uint8_t *geometry) {
    uint32_t type, attributes, vertices;
    uint8_t *material;
    memcpy(&type, geometry, 4);
    memcpy(&attributes, geometry + GEOMETRY_ATTRIBUTES_AT, 4);
    memcpy(&vertices, geometry + GEOMETRY_VERTICES_AT, 4);
    memcpy(&material, geometry + GEOMETRY_MATERIAL_AT, sizeof(material));
    if (type != GEOMETRY_TYPE || !material) return;
    const char *name;
    memcpy(&name, material + MATERIAL_NAME_TEXT_AT, sizeof(name));
    if (!name) return;
    const int part = cfb_no_clothes_identify(name, vertices, attributes);
    if (part < 0) {
        if (!strncmp(name, "pant", 4)) {
            __atomic_fetch_add(&counts_incompatible, 1, __ATOMIC_RELAXED);
            if (take_log_line())
                printf("No Clothes: kept '%.32s' (%u vertices, attributes 0x%x): not a known clothing geometry\n", name,
                       vertices, attributes);
        }
        return;
    }
    if (!cfb_no_clothes_enabled()) {
        __atomic_fetch_add(&counts_kept, 1, __ATOMIC_RELAXED);
        return;
    }
    __atomic_fetch_or((uint32_t *)(void *)(geometry + GEOMETRY_FLAGS_AT), GEOMETRY_HIDDEN, __ATOMIC_RELAXED);
    __atomic_fetch_add(&counts_hidden, 1, __ATOMIC_RELAXED);
    if (take_log_line())
        printf("No Clothes: hid '%s' of %s (%u vertices)\n", kParts[part].material, kParts[part].model, vertices);
}

CFB_GUEST_ABI void *cfb_no_clothes_read_geometry(void *reader) {
    const GeometryRead read = (GeometryRead)__atomic_load_n(&original_read, __ATOMIC_ACQUIRE);
    void *geometry = read ? read(reader) : NULL;
    if (geometry) cfb_no_clothes_inspect((uint8_t *)geometry);
    return geometry;
}

void cfb_no_clothes_reset(void) {
    __atomic_store_n(&original_read, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&installed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&enabled, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&online, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&counts_hidden, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&counts_kept, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&counts_incompatible, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&log_lines, 0, __ATOMIC_RELAXED);
}

void cfb_no_clothes_set_reader(uint64_t reader) {
    __atomic_store_n(&original_read, (uintptr_t)reader, __ATOMIC_RELEASE);
}
