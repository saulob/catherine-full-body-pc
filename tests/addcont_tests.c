/* Focused tests of the built-in add-ons (src/runtime_content.c): the production code compiled in and called through its
 * export names, in the order Catherine: Full Body does (0x6d020 and 0x6d100 of its executable). No files, no window. */
#include "runtime_content.c"
#include <stdio.h>
#include <string.h>

typedef int32_t (ABI *InitFn)(const unsigned char *, unsigned char *);
typedef int32_t (ABI *ListFn)(uint32_t, AddcontInfo *, uint32_t, uint32_t *);
typedef int32_t (ABI *MountFn)(uint32_t, const EntitlementLabel *, MountPoint *);
typedef int32_t (ABI *UnmountFn)(const MountPoint *);
typedef int32_t (ABI *ModuleFn)(uint16_t);

static char memory_files[8][64];
static size_t memory_count;
static int refuse_memory;
int runtime_file_memory(const char *guest, const uint8_t *data, uint64_t length) {
    if (refuse_memory || memory_count == 8 || length != 3 || memcmp(data, "\xef\xbb\xbf", 3)) return -1;
    snprintf(memory_files[memory_count++], sizeof(memory_files[0]), "%s", guest);
    return 0;
}
static int memory_file(const char *guest) {
    for (size_t i = 0; i < memory_count; ++i) if (!strcmp(memory_files[i], guest)) return 1;
    return 0;
}
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

static InitFn init_fn; static ListFn list_fn; static MountFn mount_fn; static UnmountFn unmount_fn;
static ModuleFn load_fn, unload_fn;

static const char *const kExpected[6] = {"DLCPLAYER0000000", "DLCCATHERINEV000", "DLCCATHERINEV001",
                                         "DLCCATHERINEV002", "DLCPERSONA5SPPLY", "DLCEROMEGANESP00"};

static EntitlementLabel label_of(const char *text) {
    EntitlementLabel label;
    memset(&label, 0, sizeof(label));
    memcpy(label.data, text, strlen(text) < 16 ? strlen(text) : 16);
    return label;
}

static void start(void) {
    unsigned char init[32] = {0}, boot[40];
    memset(boot, 0xcc, sizeof(boot));
    CHECK(load_fn(APP_CONTENT_MODULE) == 0);
    CHECK(init_fn(init, boot) == 0);
    CHECK(init_fn(init, boot) == BUSY);
}
static void stop(void) { CHECK(unload_fn(APP_CONTENT_MODULE) == 0); }

/* The game's check of one DLC.bin label: listed, mounted, "<mount>/<label>.txt" opened, unmounted. */
static int game_finds(const char *label) {
    uint32_t hits = 0;
    AddcontInfo entries[16];
    if (list_fn(0, NULL, 0, &hits) || hits > 16 || (hits && list_fn(0, entries, hits, &hits))) return 0;
    for (uint32_t i = 0; i < hits; ++i) {
        if (strcmp(entries[i].label.data, label)) continue;
        MountPoint point;
        EntitlementLabel copy = entries[i].label;
        if (mount_fn(0, &copy, &point) < 0) return 0;
        char opened[64];
        snprintf(opened, sizeof(opened), "%s/%s.txt", point.data, label);
        const int found = memory_file(opened);
        CHECK(unmount_fn(&point) == 0);
        return found;
    }
    return 0;
}

static void test_disabled(void) {
    start();
    uint32_t hits = 99;
    CHECK(list_fn(0, NULL, 0, &hits) == 0 && hits == 0);
    AddcontInfo entries[2];
    memset(entries, 0xaa, sizeof(entries));
    CHECK(list_fn(0, entries, 2, &hits) == 0 && hits == 0 && (unsigned char)entries[0].label.data[0] == 0xaa);
    CHECK(list_fn(0, NULL, 0, NULL) == PARAMETER);
    for (size_t i = 0; i < 6; ++i) {
        EntitlementLabel label = label_of(kExpected[i]);
        MountPoint point;
        CHECK(mount_fn(0, &label, &point) == NOT_FOUND);
        CHECK(!game_finds(kExpected[i]));
    }
    MountPoint none = {"/addcont0"};
    CHECK(unmount_fn(&none) == NOT_MOUNTED && unmount_fn(NULL) == PARAMETER);
    CHECK(memory_count == 0);
    stop();
}

static void test_enabled(void) {
    CHECK(runtime_content_enable_builtin() == 6);
    CHECK(runtime_content_enable_builtin() == 6 && memory_count == 6);
    for (size_t i = 0; i < 6; ++i) {
        char expected[64];
        snprintf(expected, sizeof(expected), "/addcont%zu/%s.txt", i, kExpected[i]);
        CHECK(!strcmp(memory_files[i], expected));
    }
    start();
    uint32_t hits = 0;
    CHECK(list_fn(0, NULL, 0, &hits) == 0 && hits == 6);
    AddcontInfo entries[8];
    memset(entries, 0xaa, sizeof(entries));
    CHECK(list_fn(0, entries, 2, &hits) == 0 && hits == 2 && (unsigned char)entries[2].label.data[0] == 0xaa);
    CHECK(list_fn(0, entries, 8, &hits) == 0 && hits == 6);
    for (size_t i = 0; i < 6; ++i) {
        CHECK(!strcmp(entries[i].label.data, kExpected[i]) && entries[i].status == ADDCONT_INSTALLED);
        CHECK(entries[i].label.padding[0] == 0);
        CHECK(game_finds(kExpected[i]));
    }
    CHECK(sizeof(AddcontInfo) == 0x18);

    EntitlementLabel joker = label_of("DLCPERSONA5SPPLY"), other = label_of("DLCNOTAREALDLC00");
    MountPoint point, again;
    CHECK(mount_fn(0, &joker, &point) == 0 && !strcmp(point.data, "/addcont4"));
    CHECK(mount_fn(0, &joker, &again) == BUSY);
    CHECK(unmount_fn(&point) == 0 && unmount_fn(&point) == NOT_MOUNTED);
    CHECK(mount_fn(0, &other, &point) == NOT_FOUND);
    EntitlementLabel unterminated = joker;
    unterminated.data[16] = 'X';
    CHECK(mount_fn(0, &unterminated, &point) == NOT_FOUND);
    CHECK(mount_fn(0, NULL, &point) == PARAMETER && mount_fn(0, &joker, NULL) == PARAMETER);
    stop();
}

/* The add-ons never reach save data or the disk: no save path, save call or host file in the AppContent code. */
static void test_no_files(void) {
    FILE *f = fopen(CFB_SOURCE_DIR "/src/runtime_content.c", "rb");
    CHECK(f != NULL);
    if (!f) return;
    static char text[1 << 16];
    const size_t size = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[size] = 0;
    CHECK(size > 0 && !strstr(text, "savedata") && !strstr(text, "SaveData") && !strstr(text, "fopen") &&
          !strstr(text, "runtime_file_mount"));
}

int main(void) {
    init_fn = (InitFn)runtime_content_resolve("sceAppContentInitialize");
    list_fn = (ListFn)runtime_content_resolve("sceAppContentGetAddcontInfoList");
    mount_fn = (MountFn)runtime_content_resolve("sceAppContentAddcontMount");
    unmount_fn = (UnmountFn)runtime_content_resolve("sceAppContentAddcontUnmount");
    load_fn = (ModuleFn)runtime_content_resolve("sceSysmoduleLoadModule");
    unload_fn = (ModuleFn)runtime_content_resolve("sceSysmoduleUnloadModule");
    CHECK(init_fn && list_fn && mount_fn && unmount_fn && load_fn && unload_fn);
    if (failures) return 1;
    for (size_t i = 0; i < 6; ++i) CHECK(!strcmp(kLabels[i], kExpected[i]));
    test_disabled();
    test_enabled();
    test_no_files();
    runtime_content_report();
    printf("%s (%d checks, %d failures)\n", failures ? "FAILED" : "OK", checks, failures);
    return failures ? 1 : 0;
}
