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
size_t runtime_file_failed_writes(const char *guest) { (void)guest; return 0; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}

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
#ifdef _WIN32
/* The commit swap removes work and old copies; here only inside the isolated test folder. */
int compat_remove_tree(const char *path) {
    char normalized[1100];
    snprintf(normalized, sizeof(normalized), "%s", path);
    normalize(normalized);
    if (!removable(normalized) || !strcmp(normalized, test_root)) return -1;
    wipe(normalized);
    return 0;
}
#endif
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
    char work[1300];
    snprintf(work, sizeof(work), "%s.cfb-work", save);
    CHECK(!strcmp(mounted_guest, "/savedata0") && !strcmp(mounted_host, work));
    CHECK(is_dir(save) && is_dir(work) && is_dir(meta) && is_file(param));
    for (size_t i = 0; i < sizeof(created.reserved); ++i) CHECK(created.reserved[i] == 0);
    CHECK(created.unused == 0 && created.pad == 0);
    CHECK(runtime_savedata_active_mounts() == 1);

    char file[1300], working[1400];
    snprintf(file, sizeof(file), "%s/SAVE.DAT", save);
    snprintf(working, sizeof(working), "%s/SAVE.DAT", mounted_host);
    write_text(working, "data");
    CHECK(!is_file(file));
    CHECK(unmount_save(&created) == 0 && unmount_calls == 1);
    CHECK(is_file(file) && !is_dir(work));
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
    CHECK(!strcmp(mounted_host, save) && !is_dir(work));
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
    /* A mounted save answers "already mounted" first; only an unmounted one reports that it exists. */
    CHECK(unmount_save(&mounted) == 0);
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
    CHECK(strstr(log, "not-found probes=3, failed mounts=40\n") != NULL && strstr(log, "failed commits=0") != NULL);
    CHECK(unmount_save(&mounted) == 0);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0 && mounted.status == 0);
    CHECK(unmount_save(&mounted) == 0);
    end();
}

/* A save is replaced only when the game unmounts it: a process that stops while it is mounted leaves the previous save,
 * and a commit whose swap was interrupted after its work copy was marked complete is finished at the next mount. */
static void test_commit_and_recovery(void) {
    begin("commit");
    char save[1200], work[1300], old[1300], marker[1300], file[1400], text[16];
    save_path(save, sizeof(save), "SAVEDATA00");
    snprintf(work, sizeof(work), "%s.cfb-work", save);
    snprintf(old, sizeof(old), "%s.cfb-old", save);
    snprintf(marker, sizeof(marker), "%s.cfb-commit", save);
    snprintf(file, sizeof(file), "%s/SYSTEM.DAT", save);
    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &mounted) == 0);
    char working[1400];
    snprintf(working, sizeof(working), "%s/SYSTEM.DAT", mounted_host);
    write_text(working, "first");
    CHECK(unmount_save(&mounted) == 0 && read_text(file, text, sizeof(text)) && !strcmp(text, "first"));

    /* Stopped while writing: the half-written work copy has no marker and is dropped. */
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &mounted) == 0);
    snprintf(working, sizeof(working), "%s/SYSTEM.DAT", mounted_host);
    write_text(working, "trunc");
    slots[0].used = 0;
    CHECK(read_text(file, text, sizeof(text)) && !strcmp(text, "first"));
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    CHECK(!is_dir(work) && read_text(file, text, sizeof(text)) && !strcmp(text, "first"));
    CHECK(unmount_save(&mounted) == 0);

    /* Stopped after the marker, before the swap: the complete work copy becomes the save. */
    tree_mkdir(work);
    snprintf(working, sizeof(working), "%s/SYSTEM.DAT", work);
    write_text(working, "second");
    write_text(marker, "");
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    CHECK(!is_dir(work) && !is_file(marker) && !is_dir(old));
    CHECK(read_text(file, text, sizeof(text)) && !strcmp(text, "second"));
    CHECK(unmount_save(&mounted) == 0);

    /* Stopped mid-swap: the save was moved aside and the marked work copy not yet renamed in. */
    tree_mkdir(work);
    write_text(working, "third");
    write_text(marker, "");
    CHECK(rename(save, old) == 0 && !is_dir(save));
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &mounted) == 0 && mounted.status == 0);
    CHECK(!is_dir(old) && !is_file(marker) && read_text(file, text, sizeof(text)) && !strcmp(text, "third"));
    CHECK(unmount_save(&mounted) == 0);

    /* A swap aside without a marker is undone: the previous save comes back. */
    CHECK(rename(save, old) == 0);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    CHECK(is_dir(save) && !is_dir(old) && read_text(file, text, sizeof(text)) && !strcmp(text, "third"));
    CHECK(unmount_save(&mounted) == 0);
    CHECK(commits_done >= 3 && failed_commits == 0);
    end();
}

static int has_text(const char *path, const char *expected) {
    char text[32];
    return read_text(path, text, sizeof(text)) && !strcmp(text, expected);
}
static int32_t save_text(const char *dir, uint32_t mode, const char *text) {
    MountResult mounted;
    const int32_t r = mount_save(dir, mode, &mounted);
    if (r) return r;
    char working[1400];
    snprintf(working, sizeof(working), "%s/SYSTEM.DAT", mounted_host);
    write_text(working, text);
    return unmount_save(&mounted);
}

/* The previous save stays until a complete one is in place: a leftover copy is removed only after the save is back, and
 * a swap that cannot be finished refuses a mount for writing instead of dropping anything. */
static void test_last_copy_is_never_removed(void) {
    begin("last_copy");
    char save[1200], work[1300], old[1300], marker[1300], file[1400], old_file[1400], work_file[1400];
    save_path(save, sizeof(save), "SAVEDATA00");
    snprintf(work, sizeof(work), "%s.cfb-work", save);
    snprintf(old, sizeof(old), "%s.cfb-old", save);
    snprintf(marker, sizeof(marker), "%s.cfb-commit", save);
    snprintf(file, sizeof(file), "%s/SYSTEM.DAT", save);
    snprintf(old_file, sizeof(old_file), "%s/SYSTEM.DAT", old);
    snprintf(work_file, sizeof(work_file), "%s/SYSTEM.DAT", work);
    CHECK(save_text("SAVEDATA00", GAME_CREATE_MODE, "first") == 0 && has_text(file, "first"));
    MountResult mounted;

    /* Marker left with the save moved aside and no work copy: the moved copy is the only one and comes back. */
    CHECK(rename(save, old) == 0);
    write_text(marker, "");
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    CHECK(has_text(file, "first") && !is_dir(old) && !is_file(marker));
    CHECK(unmount_save(&mounted) == 0);

    /* Swapped in, stopped before the cleanup: the new save stays, the previous copy goes. */
    tree_mkdir(old);
    write_text(old_file, "first");
    write_text(marker, "");
    CHECK(save_text("SAVEDATA00", GAME_PROBE_MODE, "second") == 0);
    CHECK(has_text(file, "second") && !is_dir(old) && !is_file(marker));

    /* The moved copy cannot be put back (a file holds its name): the mount is refused and the copy kept, with or
     * without the marker, until the way is clear. */
    for (int with_marker = 0; with_marker < 2; ++with_marker) {
        CHECK(rename(save, old) == 0);
        write_text(save, "blocker");
        if (with_marker) write_text(marker, "");
        CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &mounted) == ERR_INTERNAL);
        CHECK(has_text(old_file, "second") && is_file(save) && !is_dir(work));
        CHECK(is_file(marker) == with_marker);
        CHECK(unlink(save) == 0);
        CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
        CHECK(has_text(file, "second") && !is_dir(old) && !is_file(marker));
        CHECK(unmount_save(&mounted) == 0);
    }

    /* A marked work copy that cannot be swapped in: the save and the work copy both stay. A load reads the work copy,
     * which is complete and newer; a mount for writing is refused. */
    tree_mkdir(work);
    write_text(work_file, "third");
    write_text(marker, "");
    write_text(old, "blocker");
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &mounted) == ERR_INTERNAL);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0 && !strcmp(mounted_host, work));
    CHECK(unmount_save(&mounted) == 0);
    CHECK(has_text(file, "second") && has_text(work_file, "third") && is_file(marker));
    CHECK(unlink(old) == 0);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    CHECK(has_text(file, "third") && !is_dir(work) && !is_dir(old) && !is_file(marker));
    CHECK(unmount_save(&mounted) == 0);
    end();
}

/* A commit whose swap fails keeps the previous save in place and the complete work copy marked, and the next mount that
 * can swap finishes it; a save the game never unmounted is never swapped in. */
static void test_failed_replacement(void) {
    begin("failed_replacement");
    char save[1200], work[1300], old[1300], marker[1300], file[1400];
    save_path(save, sizeof(save), "SAVEDATA00");
    snprintf(work, sizeof(work), "%s.cfb-work", save);
    snprintf(old, sizeof(old), "%s.cfb-old", save);
    snprintf(marker, sizeof(marker), "%s.cfb-commit", save);
    snprintf(file, sizeof(file), "%s/SYSTEM.DAT", save);
    CHECK(save_text("SAVEDATA00", GAME_CREATE_MODE, "first") == 0);
    const size_t failed_before = failed_commits;

    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &mounted) == 0);
    char working[1400];
    snprintf(working, sizeof(working), "%s/SYSTEM.DAT", mounted_host);
    write_text(working, "second");
    write_text(old, "blocker");
    capture_begin();
    CHECK(unmount_save(&mounted) == 0);
    const char *log = capture_end();
    CHECK(strstr(log, "'SAVEDATA00' saved; it replaces the previous save at its next mount") != NULL);
    CHECK(has_text(file, "first") && is_file(marker) && is_dir(work) && failed_commits == failed_before);
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &mounted) == ERR_INTERNAL && has_text(file, "first"));
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0 && !strcmp(mounted_host, work));
    CHECK(unmount_save(&mounted) == 0 && has_text(file, "first") && is_file(marker));
    CHECK(unlink(old) == 0);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    CHECK(has_text(file, "second") && !is_file(marker) && !is_dir(work) && !is_dir(old));
    CHECK(unmount_save(&mounted) == 0);
    end();
}

/* Repeated autosaves each replace the save completely and leave none of the commit's folders or files behind; a
 * read-only load maps the save itself and never commits. */
static void test_autosave_cycles_and_read_only(void) {
    begin("autosave");
    char save[1200], file[1400], title_dir[1300];
    save_path(save, sizeof(save), "SAVEDATA00");
    snprintf(file, sizeof(file), "%s/SYSTEM.DAT", save);
    snprintf(title_dir, sizeof(title_dir), "%s/savedata/1/%s", user_dir, TITLE);
    CHECK(save_text("SAVEDATA00", GAME_CREATE_MODE, "save0") == 0);
    for (int i = 1; i <= 5; ++i) {
        char text[16];
        snprintf(text, sizeof(text), "save%d", i);
        CHECK(save_text("SAVEDATA00", GAME_PROBE_MODE, text) == 0 && has_text(file, text));
        CHECK(count_entries(title_dir) == 2);
    }
    const size_t commits = commits_done;
    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    CHECK(!strcmp(mounted_host, save) && count_entries(title_dir) == 2);
    CHECK(unmount_save(&mounted) == 0 && commits_done == commits && has_text(file, "save5"));
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0);
    MountResult again;
    CHECK(mount_save("SAVEDATA00", GAME_PROBE_MODE, &again) == ERR_BAD_MOUNTED);
    CHECK(unmount_save(&mounted) == 0);
    end();
}

/* Two saves mounted at once have their own work copies and commit independently. */
static void test_concurrent_mounts(void) {
    begin("concurrent");
    char a_file[1500], b_file[1500], a_host[1024], b_host[1024], path[1400];
    save_path(path, sizeof(path), "SAVEDATA00");
    snprintf(a_file, sizeof(a_file), "%s/SYSTEM.DAT", path);
    save_path(path, sizeof(path), "SAVEDATA01");
    snprintf(b_file, sizeof(b_file), "%s/SYSTEM.DAT", path);
    MountResult a, b;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &a) == 0);
    snprintf(a_host, sizeof(a_host), "%s", mounted_host);
    CHECK(mount_save("SAVEDATA01", GAME_CREATE_MODE, &b) == 0);
    snprintf(b_host, sizeof(b_host), "%s", mounted_host);
    CHECK(strcmp(a_host, b_host) && strcmp(a.point.data, b.point.data));
    snprintf(path, sizeof(path), "%s/SYSTEM.DAT", a_host);
    write_text(path, "a");
    snprintf(path, sizeof(path), "%s/SYSTEM.DAT", b_host);
    write_text(path, "b");
    CHECK(runtime_savedata_active_mounts() == 2);
    CHECK(unmount_save(&b) == 0 && has_text(b_file, "b") && !is_file(a_file));
    CHECK(unmount_save(&a) == 0 && has_text(a_file, "a") && has_text(b_file, "b"));
    CHECK(runtime_savedata_active_mounts() == 0);
    end();
}

/* USA (CUSA14836) and Europe (CUSA15036) keep their saves apart, and a new runtime over the same user folder (a
 * reinstall or an update of the game files) finds the save as it was. */
static void test_region_isolation_and_reinstall(void) {
    begin("regions");
    char usa[1400], eu[1400];
    snprintf(usa, sizeof(usa), "%s/savedata/1/CUSA14836/SAVEDATA00/SYSTEM.DAT", user_dir);
    snprintf(eu, sizeof(eu), "%s/savedata/1/CUSA15036/SAVEDATA00/SYSTEM.DAT", user_dir);
    CHECK(save_text("SAVEDATA00", GAME_CREATE_MODE, "usa") == 0 && has_text(usa, "usa"));
    end();

    runtime_savedata_configure("CUSA15036");
    ((InitializeFn)guest("sceSaveDataInitialize3"))(NULL);
    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == ERR_NOT_FOUND);
    CHECK(save_text("SAVEDATA00", GAME_CREATE_MODE, "eu") == 0);
    CHECK(has_text(eu, "eu") && has_text(usa, "usa"));
    DirName dir;
    memset(&dir, 0, sizeof(dir));
    snprintf(dir.data, sizeof(dir.data), "SAVEDATA00");
    CHECK(mount1_save("CUSA14836", &dir, GAME_LOAD_MODE, &mounted) == 0);
    char usa_dir[1300];
    snprintf(usa_dir, sizeof(usa_dir), "%s/savedata/1/CUSA14836/SAVEDATA00", user_dir);
    CHECK(!strcmp(mounted_host, usa_dir));
    CHECK(unmount_save(&mounted) == 0);
    end();

    runtime_savedata_configure(TITLE);
    ((InitializeFn)guest("sceSaveDataInitialize3"))(NULL);
    CHECK(mount_save("SAVEDATA00", GAME_LOAD_MODE, &mounted) == 0 && mounted.status == 0 && has_text(usa, "usa"));
    CHECK(unmount_save(&mounted) == 0);
    end();
}

/* The commit's own folders never reach the game: not listed, not mountable, not deletable by name. */
static void test_internal_folders_are_hidden(void) {
    begin("internal");
    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &mounted) == 0);
    MountResult refused;
    CHECK(mount_save("SAVEDATA00.cfb-work", GAME_LOAD_MODE, &refused) == ERR_PARAMETER);
    DirName names[8];
    memset(names, 0, sizeof(names));
    SearchCond cond;
    memset(&cond, 0, sizeof(cond));
    cond.user = 1;
    SearchResult found;
    memset(&found, 0, sizeof(found));
    found.names = names;
    found.names_capacity = 8;
    typedef int32_t (ABI *SearchFn)(const SearchCond *, SearchResult *);
    CHECK(((SearchFn)guest("sceSaveDataDirNameSearch"))(&cond, &found) == 0);
    CHECK(found.hits == 1 && !strcmp(names[0].data, "SAVEDATA00"));
    CHECK(unmount_save(&mounted) == 0);
    TitleId id;
    memset(&id, 0, sizeof(id));
    snprintf(id.data, sizeof(id.data), "%s", TITLE);
    DirName internal;
    memset(&internal, 0, sizeof(internal));
    snprintf(internal.data, sizeof(internal.data), "SAVEDATA00.cfb-old");
    Delete request;
    memset(&request, 0, sizeof(request));
    request.user = 1;
    request.title = &id;
    request.dir = &internal;
    typedef int32_t (ABI *DeleteFn)(const Delete *);
    CHECK(((DeleteFn)guest("sceSaveDataDelete"))(&request) == ERR_PARAMETER);
    end();
}

static uint32_t search_hits(void) {
    typedef int32_t (ABI *SearchFn)(const SearchCond *, SearchResult *);
    SearchCond cond;
    memset(&cond, 0, sizeof(cond));
    cond.user = 1;
    SearchResult found;
    memset(&found, 0, sizeof(found));
    CHECK(((SearchFn)guest("sceSaveDataDirNameSearch"))(&cond, &found) == 0);
    return found.hits;
}

/* The game lists its saves before it mounts one: what a stopped process left is settled by then. */
static void test_search_after_a_stopped_game(void) {
    begin("search_recovery");
    char save[1200], work[1300], old[1300], marker[1300], meta[1300], file[1400], work_file[1400];
    save_path(save, sizeof(save), "SAVEDATA00");
    snprintf(work, sizeof(work), "%s.cfb-work", save);
    snprintf(old, sizeof(old), "%s.cfb-old", save);
    snprintf(marker, sizeof(marker), "%s.cfb-commit", save);
    snprintf(meta, sizeof(meta), "%s.sce_sys", save);
    snprintf(file, sizeof(file), "%s/SYSTEM.DAT", save);
    snprintf(work_file, sizeof(work_file), "%s/SYSTEM.DAT", work);

    MountResult mounted;
    CHECK(mount_save("SAVEDATA00", GAME_CREATE_MODE, &mounted) == 0);
    write_text(work_file, "trunc");
    slots[0].used = 0;
    CHECK(search_hits() == 0);
    CHECK(!is_dir(save) && !is_dir(work) && !is_dir(meta));

    CHECK(save_text("SAVEDATA00", GAME_CREATE_MODE, "first") == 0);
    tree_mkdir(work);
    write_text(work_file, "second");
    write_text(marker, "");
    CHECK(rename(save, old) == 0);
    CHECK(search_hits() == 1);
    CHECK(has_text(file, "second") && !is_dir(work) && !is_dir(old) && !is_file(marker));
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
    test_commit_and_recovery();
    test_last_copy_is_never_removed();
    test_failed_replacement();
    test_autosave_cycles_and_read_only();
    test_concurrent_mounts();
    test_region_isolation_and_reinstall();
    test_search_after_a_stopped_game();
    test_internal_folders_are_hidden();
    remove_test_root();
    CHECK(!is_dir(test_root));
    printf("%s (%d checks, %d failures)\n", failures ? "FAILED" : "OK", checks, failures);
    return failures ? 1 : 0;
}
