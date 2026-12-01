/* Focused tests of the save-data mounts with the modes Catherine: Full Body passes (1, 2 and 6). The save code is
 * compiled in directly and called through its export names, as the guest calls it. No game files, no window. */
#include "runtime_savedata.c"
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define TITLE "CUSA14836"
#define GAME_LOAD_MODE (MODE_RDONLY)
#define GAME_PROBE_MODE (MODE_RDWR)
#define GAME_CREATE_MODE (MODE_RDWR | MODE_CREATE)

static char user_dir[1024];
static char mounted_guest[64], mounted_host[1024];
static int mount_calls, unmount_calls;
const char *runtime_file_user_dir(void) { return user_dir; }
int runtime_file_mount(const char *guest, const char *host) {
    ++mount_calls;
    snprintf(mounted_guest, sizeof(mounted_guest), "%s", guest);
    snprintf(mounted_host, sizeof(mounted_host), "%s", host);
    return 0;
}
void runtime_file_unmount(const char *guest) { (void)guest; ++unmount_calls; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}
#ifdef _WIN32
int compat_remove_tree(const char *path) { (void)path; return 0; }
#endif

typedef int32_t (ABI *InitializeFn)(const void *);
typedef int32_t (ABI *TerminateFn)(void);
typedef int32_t (ABI *Mount2Fn)(const Mount2 *, MountResult *);
typedef int32_t (ABI *UmountFn)(const MountPoint *);
typedef int32_t (ABI *SetParamFn)(const MountPoint *, uint32_t, const void *, uint64_t);
typedef int32_t (ABI *GetParamFn)(const MountPoint *, uint32_t, void *, uint64_t, uint64_t *);
typedef int32_t (ABI *InfoFn)(const MountPoint *, SearchInfo *);

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

static uintptr_t guest(const char *name) { return runtime_savedata_resolve(name); }

static void wipe(const char *path) {
    struct stat st;
    if (stat(path, &st)) return;
    if (!S_ISDIR(st.st_mode)) { unlink(path); return; }
    DIR *d = opendir(path);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char child[1100];
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        wipe(child);
    }
    if (d) closedir(d);
    rmdir(path);
}
static void tree_mkdir(const char *path) {
    char buffer[1100];
    snprintf(buffer, sizeof(buffer), "%s", path);
    for (char *p = buffer + 1; *p; ++p) if (*p == '/') { *p = 0; mkdir(buffer, 0755); *p = '/'; }
    mkdir(buffer, 0755);
}
static int is_dir(const char *path) { struct stat st; return !stat(path, &st) && S_ISDIR(st.st_mode); }
static int is_file(const char *path) { struct stat st; return !stat(path, &st) && S_ISREG(st.st_mode); }
static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
}
static int read_text(const char *path, char *out, size_t size) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(out, 1, size - 1, f);
    fclose(f);
    out[n] = 0;
    return 1;
}
static size_t count_entries(const char *path) {
    size_t count = 0;
    DIR *d = opendir(path);
    for (struct dirent *e; d && (e = readdir(d));) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) ++count;
    if (d) closedir(d);
    return count;
}

/* Every test folder lives in one folder of its own under the system temporary folder, never in the source tree. */
static char test_root[1024];
static void normalize(char *path) {
    for (char *p = path; *p; ++p) if (*p == '\\') *p = '/';
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') path[--n] = 0;
}
static int path_starts_with(const char *path, const char *prefix) {
    const size_t n = strlen(prefix);
#ifdef _WIN32
    return !_strnicmp(path, prefix, n) && (path[n] == '/' || !path[n]);
#else
    return !strncmp(path, prefix, n) && (path[n] == '/' || !path[n]);
#endif
}
static int make_test_root(void) {
    char temp[1024];
#ifdef _WIN32
    char raw[MAX_PATH];
    const DWORD n = GetTempPathA(sizeof(raw), raw);
    if (!n || n >= sizeof(raw) || !_fullpath(temp, raw, sizeof(temp))) return 0;
#else
    const char *raw = getenv("TMPDIR");
    if (!realpath(raw && *raw ? raw : "/tmp", temp)) return 0;
#endif
    normalize(temp);
    char source[1024];
    snprintf(source, sizeof(source), "%s", CFB_SOURCE_DIR);
    normalize(source);
    if (strlen(temp) < 4 || !strcmp(temp, ".") || strstr(temp, "/..") || path_starts_with(temp, source) ||
        path_starts_with(source, temp))
        return 0;
    snprintf(test_root, sizeof(test_root), "%s/cfb-savedata-tests-%d", temp, (int)getpid());
    mkdir(test_root, 0755);
    return is_dir(test_root);
}
/* Only folders inside test_root are ever removed. */
static int removable(const char *path) {
    return test_root[0] && path_starts_with(path, test_root) && !strstr(path, "/..") &&
           !strstr(path, "/.git") && !strstr(path, "/.claude");
}
static void remove_test_root(void) {
    const char *base = strrchr(test_root, '/');
    if (!removable(test_root) || !base || strncmp(base + 1, "cfb-savedata-tests-", 19)) return;
    wipe(test_root);
}

static char root_dir[1024];
static void begin(const char *name) {
    snprintf(root_dir, sizeof(root_dir), "%s/%s", test_root, name);
    if (!removable(root_dir) || !strcmp(root_dir, test_root)) { printf("FAIL: unsafe test folder %s\n", root_dir); exit(1); }
    wipe(root_dir);
    tree_mkdir(root_dir);
    snprintf(user_dir, sizeof(user_dir), "%s/user", root_dir);
    tree_mkdir(user_dir);
    mount_calls = unmount_calls = 0;
    mounted_guest[0] = mounted_host[0] = 0;
    runtime_savedata_configure(TITLE);
    ((InitializeFn)guest("sceSaveDataInitialize3"))(NULL);
}
static void end(void) { ((TerminateFn)guest("sceSaveDataTerminate"))(); }
static void save_path(char *out, size_t size, const char *dir) {
    snprintf(out, size, "%s/savedata/1/%s/%s", user_dir, TITLE, dir);
}

static int32_t mount_save(const char *dir_name, uint32_t mode, MountResult *out) {
    DirName dir;
    memset(&dir, 0, sizeof(dir));
    snprintf(dir.data, sizeof(dir.data), "%s", dir_name);
    Mount2 request;
    memset(&request, 0, sizeof(request));
    request.user = 1;
    request.dir = &dir;
    request.blocks = 96;
    request.mode = mode;
    memset(out, 0xCC, sizeof(*out));
    return ((Mount2Fn)guest("sceSaveDataMount2"))(&request, out);
}
static int32_t unmount_save(const MountResult *mounted) { return ((UmountFn)guest("sceSaveDataUmount"))(&mounted->point); }

static void test_abi_layouts(void) {
    CHECK(sizeof(Mount1) == 80 && sizeof(Mount2) == 64 && sizeof(MountResult) == 64);
    CHECK(MODE_RDONLY == 1 && MODE_RDWR == 2 && MODE_CREATE == 4 && MODE_DESTRUCT_OFF == 8 && MODE_COPY_ICON == 16 &&
          MODE_CREATE2 == 32);
    CHECK(GAME_CREATE_MODE == 6);
}

static void test_first_run_probe_then_create(void) {
    begin("first_run");
    char save[1200], meta[1300], param[1400], parent[1200];
    save_path(save, sizeof(save), "SAVEDATA00");
    snprintf(meta, sizeof(meta), "%s.sce_sys", save);
    snprintf(param, sizeof(param), "%s/param.bin", meta);
    snprintf(parent, sizeof(parent), "%s/savedata", user_dir);
    CHECK(!is_dir(save));

    MountResult probe;
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &probe) == ERR_NOT_FOUND);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &probe) == ERR_NOT_FOUND);
    CHECK(!is_dir(save) && !is_dir(parent) && mount_calls == 0);

    MountResult created;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &created) == 0);
    CHECK(created.status == 1);
    CHECK(!strcmp(created.point.data, "/savedata0") && created.required_blocks == 0);
    CHECK(!strcmp(mounted_guest, "/savedata0") && !strcmp(mounted_host, save));
    CHECK(is_dir(save) && is_dir(meta) && is_file(param));
    for (size_t i = 0; i < sizeof(created.reserved); ++i) CHECK(created.reserved[i] == 0);
    CHECK(created.unused == 0 && created.pad == 0);
    CHECK(runtime_savedata_active_mounts() == 1);

    char file[1300];
    snprintf(file, sizeof(file), "%s/SAVE.DAT", save);
    write_text(file, "data");
    CHECK(unmount_save(&created) == 0 && unmount_calls == 1);
    CHECK(runtime_savedata_active_mounts() == 0);
    CHECK(unmount_save(&created) == ERR_NOT_FOUND);
    CHECK(runtime_savedata_active_mounts() == 0);

    MountResult existing;
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &existing) == 0);
    CHECK(existing.status == 0 && !strcmp(existing.point.data, "/savedata0"));
    char text[16];
    CHECK(read_text(file, text, sizeof(text)) && !strcmp(text, "data"));
    CHECK(unmount_save(&existing) == 0);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &existing) == 0 && existing.status == 0);
    CHECK(unmount_save(&existing) == 0);
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &existing) == ERR_EXISTS);
    CHECK(read_text(file, text, sizeof(text)) && !strcmp(text, "data"));
    end();
}

static void test_create_if_not_exist_bit(void) {
    begin("create2");
    char save[1200];
    save_path(save, sizeof(save), "SAVEDATA00");
    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", MODE_RDWR | MODE_CREATE2, &mounted) == 0 && mounted.status == 1);
    CHECK(unmount_save(&mounted) == 0);
    CHECK(mount_save("SAVEDATA00", MODE_RDWR | MODE_CREATE2, &mounted) == 0 && mounted.status == 0);
    CHECK(unmount_save(&mounted) == 0);
    CHECK(is_dir(save));
    end();
}

static void test_metadata_and_mount_info(void) {
    begin("metadata");
    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &mounted) == 0);
    Param param;
    memset(&param, 0, sizeof(param));
    snprintf(param.title, sizeof(param.title), "Catherine");
    snprintf(param.subtitle, sizeof(param.subtitle), "Stage 1");
    CHECK(((SetParamFn)guest("sceSaveDataSetParam"))(&mounted.point, 0, &param, sizeof(param)) == 0);
    SearchInfo info;
    CHECK(((InfoFn)guest("sceSaveDataGetMountInfo"))(&mounted.point, &info) == 0);
    CHECK(info.blocks == 96 && info.free_blocks == 96);
    CHECK(unmount_save(&mounted) == 0);

    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    Param loaded;
    uint64_t got = 0;
    CHECK(((GetParamFn)guest("sceSaveDataGetParam"))(&mounted.point, 0, &loaded, sizeof(loaded), &got) == 0);
    CHECK(got == sizeof(loaded) && !strcmp(loaded.title, "Catherine") && !strcmp(loaded.subtitle, "Stage 1"));
    CHECK(unmount_save(&mounted) == 0);
    end();
}

static void test_nothing_is_written_outside_the_user_directory(void) {
    begin("contained");
    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &mounted) == 0);
    CHECK(unmount_save(&mounted) == 0);
    CHECK(count_entries(root_dir) == 1);
    char savedata[1200];
    snprintf(savedata, sizeof(savedata), "%s/savedata", user_dir);
    CHECK(count_entries(user_dir) == 1 && is_dir(savedata));
    char title_dir[1300];
    snprintf(title_dir, sizeof(title_dir), "%s/1/%s", savedata, TITLE);
    CHECK(is_dir(title_dir) && count_entries(title_dir) == 2);
    end();
}

static void test_names_slots_and_state(void) {
    begin("slots");
    MountResult a, b, c;
    CHECK(mount_save("../SAVEDATA00", GAME_CREATE_MODE, &a) == ERR_PARAMETER);
    CHECK(mount_save("", GAME_CREATE_MODE, &a) == ERR_PARAMETER);
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &a) == 0);
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &c) == ERR_BAD_MOUNTED);
    CHECK(mount_save("SAVEDATA01", GAME_CREATE_MODE, &b) == 0 && !strcmp(b.point.data, "/savedata1"));
    CHECK(unmount_save(&a) == 0 && unmount_save(&b) == 0);
    end();
    MountResult none;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &none) == ERR_NOT_INITIALIZED);
}

static void test_create_failure_propagates(void) {
    begin("create_failure");
    char parent[1200], blocker[1300];
    snprintf(parent, sizeof(parent), "%s/savedata/1", user_dir);
    snprintf(blocker, sizeof(blocker), "%s/%s", parent, TITLE);
    tree_mkdir(parent);
    write_text(blocker, "not a directory");
    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &mounted) == ERR_INTERNAL);
    CHECK(is_file(blocker) && mount_calls == 0);
    end();
}

typedef int32_t (ABI *Mount1Fn)(const Mount1 *, MountResult *);

static int saved_stdout = -1;
static char capture_path[1200];
static void capture_begin(void) {
    snprintf(capture_path, sizeof(capture_path), "%s/stdout.log", test_root);
    fflush(stdout);
    saved_stdout = dup(1);
    const int fd = open(capture_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    dup2(fd, 1);
    close(fd);
}
static char captured[16384];
static const char *capture_end(void) {
    fflush(stdout);
    dup2(saved_stdout, 1);
    close(saved_stdout);
    if (!read_text(capture_path, captured, sizeof(captured))) captured[0] = 0;
    char *to = captured;
    for (const char *from = captured; *from; ++from) if (*from != '\r') *to++ = *from;
    *to = 0;
    return captured;
}
static int occurrences(const char *text, const char *needle) {
    int n = 0;
    for (const char *p = strstr(text, needle); p; p = strstr(p + 1, needle)) ++n;
    return n;
}
static int32_t mount1_save(const char *title, const DirName *dir, uint32_t mode, MountResult *out) {
    TitleId id;
    memset(&id, 0, sizeof(id));
    snprintf(id.data, sizeof(id.data), "%s", title);
    Mount1 request;
    memset(&request, 0, sizeof(request));
    request.user = 1;
    request.title = &id;
    request.dir = dir;
    request.blocks = 96;
    request.mode = mode;
    return ((Mount1Fn)guest("sceSaveDataMount"))(&request, out);
}

/* A failed mount logs its name, call, error, mode and reason without changing the error; first-run probes for a save
 * that does not exist yet log one line, and a run of failures stops logging. No host path reaches the log. */
static void test_mount_failure_diagnostics(void) {
    begin("diagnostics");
    missing_probes = failed_mounts = 0;
    MountResult mounted, other;
    const char *log;

    capture_begin();
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &other) == ERR_NOT_FOUND);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &other) == ERR_NOT_FOUND);
    CHECK(mount_save("SAVEDATA01", GAME_LOAD_MODE, &other) == ERR_NOT_FOUND);
    log = capture_end();
    CHECK(occurrences(log, "Runtime: save data ") == 1);
    CHECK(strstr(log, "Runtime: save data 'SAVEDATA00' not found (sceSaveDataMount2, mode=0x2): no save yet\n") != NULL);
    CHECK(!strstr(log, "failed"));
    CHECK(missing_probes == 3 && failed_mounts == 0 && mount_calls == 0);

    capture_begin();
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &mounted) == 0);
    log = capture_end();
    CHECK(strstr(log, "Runtime: save data 'SAVEDATA00' mounted at /savedata0 (created)") != NULL);
    CHECK(!strstr(log, "failed") && !strstr(log, "not found"));

    DirName unterminated;
    memset(&unterminated, 'A', sizeof(unterminated));
    DirName save00;
    memset(&save00, 0, sizeof(save00));
    snprintf(save00.data, sizeof(save00.data), "SAVEDATA00");
    char parent[1200], blocker[1300];
    snprintf(parent, sizeof(parent), "%s/savedata/1", user_dir);
    snprintf(blocker, sizeof(blocker), "%s/CUSA00000", parent);
    write_text(blocker, "not a directory");
    capture_begin();
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &other) == ERR_BAD_MOUNTED);
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &other) == ERR_EXISTS);
    CHECK(mount1_save(TITLE, &unterminated, MODE_RDONLY, &other) == ERR_PARAMETER);
    CHECK(mount1_save("CUSA00000", &save00, GAME_CREATE_MODE, &other) == ERR_INTERNAL);
    log = capture_end();
    CHECK(strstr(log, "Runtime: save data mount 'SAVEDATA00' failed (sceSaveDataMount2, error=0x809f000d, mode=0x2): "
                      "already mounted\n") != NULL);
    CHECK(strstr(log, "Runtime: save data mount 'SAVEDATA00' failed (sceSaveDataMount2, error=0x809f0007, mode=0x6): "
                      "it already exists\n") != NULL);
    CHECK(strstr(log, "Runtime: save data mount '(invalid name)' failed (sceSaveDataMount, error=0x809f0000, mode=0x1): "
                      "invalid request or directory name\n") != NULL);
    CHECK(strstr(log, "Runtime: save data mount 'SAVEDATA00' failed (sceSaveDataMount, error=0x809f000b, mode=0x6): "
                      "cannot create its folder (host error ") != NULL);
    CHECK(!strstr(log, "AAAA") && !strstr(log, test_root) && !strstr(log, "not found"));
    CHECK(occurrences(log, " failed (") == 4 && failed_mounts == 4 && missing_probes == 3);
    CHECK(is_file(blocker));
    CHECK(unmount_save(&mounted) == 0);
    end();

    capture_begin();
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &other) == ERR_NOT_INITIALIZED);
    log = capture_end();
    CHECK(strstr(log, "failed (sceSaveDataMount2, error=0x809f0001, mode=0x1): save data is not initialized\n") != NULL);

    begin("diagnostics_bounded");
    failed_mounts = 0;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &mounted) == 0);
    capture_begin();
    for (int i = 0; i < MAX_LOGGED_FAILURES + 8; ++i) CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &other) == ERR_BAD_MOUNTED);
    runtime_savedata_report();
    log = capture_end();
    CHECK(occurrences(log, " failed (") == MAX_LOGGED_FAILURES);
    CHECK(occurrences(log, "Runtime: further save data mount failures are only counted\n") == 1);
    CHECK(strstr(log, "not-found probes=3, failed mounts=40\n") != NULL);
    CHECK(unmount_save(&mounted) == 0);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0 && mounted.status == 0);
    CHECK(unmount_save(&mounted) == 0);
    end();
}

int main(void) {
    if (!make_test_root()) { printf("FAIL: no isolated temporary folder\n"); return 1; }
    test_abi_layouts();
    test_first_run_probe_then_create();
    test_create_if_not_exist_bit();
    test_metadata_and_mount_info();
    test_nothing_is_written_outside_the_user_directory();
    test_names_slots_and_state();
    test_create_failure_propagates();
    test_mount_failure_diagnostics();
    remove_test_root();
    CHECK(!is_dir(test_root));
    printf("%s (%d checks, %d failures)\n", failures ? "FAILED" : "OK", checks, failures);
    return failures ? 1 : 0;
}
