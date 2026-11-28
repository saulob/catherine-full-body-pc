/* The runtime's file overlays (the controller prompts' archive overlays): the file system code is compiled in and called
 * the way the guest calls it, on a file in an isolated temporary folder that is never written. */
#include "runtime_file.c"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int runtime_guest_errno(int e) { return e; }
static int guest_errno;
int *runtime_errno(void) { return &guest_errno; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

enum { HOST_SIZE = 10000, LENGTH = 12288 };
static unsigned char host_bytes[HOST_SIZE], expected[LENGTH];
static unsigned char patch_a[300], patch_b[2000];
static char folder[600], host_path[700];

static void make_folder(void) {
    const char *temp = getenv("TEMP");
    if (!temp || !*temp) temp = getenv("TMPDIR");
    if (!temp || !*temp) temp = "/tmp";
    snprintf(folder, sizeof(folder), "%s/cfb-file-overlay-tests-%d", temp, (int)getpid());
    mkdir(folder, 0755);
    char data[700];
    snprintf(data, sizeof(data), "%s/data", folder);
    mkdir(data, 0755);
    snprintf(host_path, sizeof(host_path), "%s/data/Base.cpk", folder);
    FILE *f = fopen(host_path, "wb");
    for (int i = 0; i < HOST_SIZE; ++i) host_bytes[i] = (unsigned char)(i * 7 + 3);
    fwrite(host_bytes, 1, HOST_SIZE, f);
    fclose(f);
}

static void remove_folder(void) {
    /* Only the two names this test created, inside its own folder. */
    if (!strstr(folder, "cfb-file-overlay-tests-")) return;
    remove(host_path);
    char data[700];
    snprintf(data, sizeof(data), "%s/data", folder);
    rmdir(data);
    rmdir(folder);
}

static void *reader(void *arg) {
    int fd = (int)(intptr_t)arg, *ok = calloc(1, sizeof(int));
    unsigned char buffer[777];
    *ok = 1;
    for (int round = 0; round < 400; ++round) {
        const int64_t at = (round * 131) % (LENGTH - 777);
        if (do_pread(fd, buffer, sizeof(buffer), at) != (int64_t)sizeof(buffer) || memcmp(buffer, expected + at, sizeof(buffer)))
            *ok = 0;
    }
    return ok;
}

int main(void) {
    make_folder();
    runtime_file_configure(folder, folder);
    memset(patch_a, 0xA5, sizeof(patch_a));
    for (size_t i = 0; i < sizeof(patch_b); ++i) patch_b[i] = (unsigned char)(0x40 + i % 50);
    /* A patch over the host bytes, one across the host's end, one past it; zeros in between. */
    memcpy(expected, host_bytes, HOST_SIZE);
    memcpy(expected + 4000, patch_a, sizeof(patch_a));
    memcpy(expected + 9000, patch_b, sizeof(patch_b));
    const RuntimeFilePatch patches[] = {{4000, sizeof(patch_a), patch_a, NULL}, {9000, sizeof(patch_b), patch_b, "ui/sheet.spd"},
                                        {LENGTH - 16, 16, patch_a, NULL}};
    memcpy(expected + LENGTH - 16, patch_a, 16);

    const RuntimeFilePatch outside = {LENGTH - 4, 16, patch_a, NULL};
    CHECK(runtime_file_overlay("/app0/data/Base.cpk", LENGTH, &outside, 1) == -1);
    CHECK(runtime_file_overlay_count() == 0);
    CHECK(runtime_file_overlay("data/Base.cpk", LENGTH, patches, 3) == 0);
    CHECK(runtime_file_overlay("/APP0/DATA/BASE.CPK", LENGTH, patches, 1) == -1); /* one overlay per file */

    /* Opened by another spelling of the same path, like the CRI file system may. */
    const int fd = (int)do_open("/app0/DATA/base.cpk", 0, 0);
    CHECK(fd >= 3);
    unsigned char buffer[LENGTH + 100];
    memset(buffer, 0xEE, sizeof(buffer));
    CHECK(do_read(fd, buffer, sizeof(buffer)) == LENGTH);
    CHECK(!memcmp(buffer, expected, LENGTH));
    CHECK(do_read(fd, buffer, 10) == 0);
    for (int64_t at = 0; at < LENGTH; at += 997) { /* partial reads at every alignment, across patch edges */
        for (uint64_t size = 1; size < 3000; size += 613) {
            const int64_t n = do_pread(fd, buffer, size, at);
            const uint64_t want = (uint64_t)at + size > LENGTH ? (uint64_t)(LENGTH - at) : size;
            CHECK(n == (int64_t)want && !memcmp(buffer, expected + at, want));
        }
    }
    CHECK(do_lseek(fd, -100, 2) == LENGTH - 100);
    CHECK(do_read(fd, buffer, 1000) == 100 && !memcmp(buffer, expected + LENGTH - 100, 100));
    CHECK(do_lseek(fd, 3990, 0) == 3990);
    CHECK(do_read(fd, buffer, 20) == 20 && !memcmp(buffer, expected + 3990, 20));
    CHECK(do_lseek(fd, 5, 1) == 4015);
    CHECK(do_pread(fd, buffer, 10, -1) < 0);
    GuestStat st;
    CHECK(do_fstat(fd, &st) == 0 && st.size == LENGTH);
    CHECK(do_stat("/app0/data/Base.cpk", &st) == 0 && st.size == LENGTH);

    pthread_t threads[4];
    for (int i = 0; i < 4; ++i) pthread_create(&threads[i], NULL, reader, (void *)(intptr_t)fd);
    for (int i = 0; i < 4; ++i) {
        void *ok = NULL;
        pthread_join(threads[i], &ok);
        CHECK(ok && *(int *)ok);
        free(ok);
    }
    CHECK(do_close(fd) == 0);

    /* The host file is never written. */
    FILE *f = fopen(host_path, "rb");
    unsigned char back[HOST_SIZE + 1];
    CHECK(f && fread(back, 1, sizeof(back), f) == HOST_SIZE && !memcmp(back, host_bytes, HOST_SIZE));
    if (f) fclose(f);

    /* Files without an overlay read as before; dropping overlays restores the original view. */
    runtime_file_overlay_truncate(0);
    CHECK(runtime_file_overlay_count() == 0);
    const int plain = (int)do_open("/app0/data/Base.cpk", 0, 0);
    CHECK(do_fstat(plain, &st) == 0 && st.size == HOST_SIZE);
    CHECK(do_pread(plain, buffer, 400, 3900) == 400 && !memcmp(buffer, host_bytes + 3900, 400));
    do_close(plain);

    /* A file that exists only in memory, under a guest folder with no host mount: read-only, its own bytes and size. */
    static const unsigned char marker[] = {0xef, 0xbb, 0xbf};
    CHECK(runtime_file_memory("/addcont0/DLCPLAYER0000000.txt", marker, sizeof(marker)) == 0);
    CHECK(runtime_file_memory("/addcont1/empty.txt", marker, 0) == -1);
    const int memory = (int)do_open("/addcont0/DLCPLAYER0000000.txt", 0, 0);
    CHECK(memory >= 3);
    memset(buffer, 0xEE, 8);
    CHECK(do_read(memory, buffer, 8) == 3 && !memcmp(buffer, marker, 3));
    CHECK(do_fstat(memory, &st) == 0 && st.size == 3);
    CHECK(do_close(memory) == 0);
    CHECK(do_open("/addcont0/DLCPLAYER0000000.txt", 2, 0) == -EROFS);
    CHECK(do_open("/addcont0/DLCPERSONA5SPPLY.txt", 0, 0) < 0);
    runtime_file_overlay_truncate(0);
    CHECK(do_open("/addcont0/DLCPLAYER0000000.txt", 0, 0) < 0);

    remove_folder();
    if (failures) {
        fprintf(stderr, "%d file overlay check(s) failed\n", failures);
        return 1;
    }
    puts("file overlay tests passed");
    return 0;
}
