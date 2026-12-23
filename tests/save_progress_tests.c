/* Story progress and the modes' records in the game's one save file, on the real save and file runtime: the calls the
 * game makes, through their export names, on synthetic saves in an isolated temporary folder.
 *   cfb-save-progress-tests                 the tests
 *   cfb-save-progress-tests --serve <dir>   one game process's runtime for tests/unicorn_save_progress.py */
#include "runtime_savedata.c"

#define FILE_SIZE 0xD2000
#define SYSTEM_AT 0xC8000
#define SYSTEM_SIZE 0xA000
#define PROGRESS_AT 0x48
#define PROGRESS_SIZE 0x3634
#define GUEST_FILE "/savedata0/SYSTEM.DAT"
#define GUEST_CREATE 0x601

int runtime_guest_errno(int e) { return e; }
static int guest_errno;
int *runtime_errno(void) { return &guest_errno; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}

typedef int32_t (ABI *InitializeFn)(const void *);
typedef int32_t (ABI *TerminateFn)(void);
typedef int32_t (ABI *MountFn)(const Mount2 *, MountResult *);
typedef int32_t (ABI *UmountFn)(const MountPoint *);
typedef int32_t (ABI *SetParamFn)(const MountPoint *, uint32_t, const void *, uint64_t);
typedef int32_t (ABI *GetParamFn)(const MountPoint *, uint32_t, void *, uint64_t, uint64_t *);
typedef int32_t (ABI *InfoFn)(const MountPoint *, SearchInfo *);
typedef int32_t (ABI *IconFn)(const MountPoint *, const Icon *);
typedef int64_t (ABI *OpenFn)(const char *, int, int);
typedef int64_t (ABI *CloseFn)(int);
typedef int64_t (ABI *ReadFn)(int, void *, uint64_t);
typedef int64_t (ABI *WriteFn)(int, const void *, uint64_t);
typedef int64_t (ABI *LseekFn)(int, int64_t, int);
typedef int64_t (ABI *StatFn)(const char *, void *);
typedef int64_t (ABI *FstatFn)(int, void *);
#define SAVE_CALL(type, name) ((type)runtime_savedata_resolve(name))
#define FILE_CALL(type, name) ((type)runtime_file_resolve(name))

static int32_t guest_mount(int32_t user, const char *name, uint64_t blocks, uint32_t mode, MountResult *out) {
    DirName dir = {0};
    snprintf(dir.data, sizeof(dir.data), "%s", name);
    const Mount2 request = {.user = user, .dir = &dir, .blocks = blocks, .mode = mode};
    memset(out, 0, sizeof(*out));
    return SAVE_CALL(MountFn, "sceSaveDataMount2")(&request, out);
}

static void normalize(char *path) {
    for (char *p = path; *p; ++p) if (*p == '\\') *p = '/';
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') path[--n] = 0;
}
static int full_path(const char *path, char *out, size_t size) {
#ifdef _WIN32
    if (!_fullpath(out, path, size)) return 0;
#else
    char resolved[4096];
    if (!realpath(path, resolved) || strlen(resolved) >= size) return 0;
    snprintf(out, size, "%s", resolved);
#endif
    normalize(out);
    return 1;
}
static int inside(const char *path, const char *folder) {
    const size_t n = strlen(folder);
#ifdef _WIN32
    return !_strnicmp(path, folder, n) && path[n] == '/';
#else
    return !strncmp(path, folder, n) && path[n] == '/';
#endif
}
/* Every folder here is <temp>/cfb-save-progress-<x>, apart from the source tree. */
static int isolated(const char *path) {
    char temp[1024], source[1024];
#ifdef _WIN32
    char raw[MAX_PATH];
    const DWORD n = GetTempPathA(sizeof(raw), raw);
    if (!n || n >= sizeof(raw)) return 0;
#else
    const char *raw = getenv("TMPDIR");
    if (!raw || !*raw) raw = "/tmp";
#endif
    if (!full_path(raw, temp, sizeof(temp)) || !full_path(CFB_SOURCE_DIR, source, sizeof(source)) || strlen(temp) < 4) return 0;
    return inside(path, temp) && !strncmp(path + strlen(temp) + 1, "cfb-save-progress-", 18) && !strstr(path, "/..") &&
           !inside(path, source) && !inside(source, path);
}

/* ------------------------------------------------------------------------------------------------ --serve */

static FILE *reply_to;
static void reply(int64_t result, const void *data, size_t size) {
    fprintf(reply_to, "%lld %zu\n", (long long)result, size);
    if (size) fwrite(data, 1, size, reply_to);
    fflush(reply_to);
}
static int serve(const char *folder) {
    char user[1024];
    if (!full_path(folder, user, sizeof(user)) || !isolated(user)) { fprintf(stderr, "not an isolated test folder\n"); return 2; }
    /* The runtime logs to stdout: the answers keep the original one, the log goes to stderr. */
    const int answers = dup(1);
    dup2(2, 1);
    setvbuf(stdout, NULL, _IONBF, 0);
#ifdef _WIN32
    _setmode(0, _O_BINARY);
    _setmode(answers, _O_BINARY);
#endif
    if (answers < 0 || !(reply_to = fdopen(answers, "wb"))) return 2;
    runtime_file_configure(user, user);
    runtime_savedata_configure("CUSA14836");
    static unsigned char data[0x100000];
    char line[1200];
    while (fgets(line, sizeof(line), stdin)) {
        char name[16] = "", path[600] = "";
        MountPoint point = {0};
        long long a = 0, b = 0, c = 0;
        int64_t result = 0;
        size_t answered = 0;
        sscanf(line, "%15s", name);
        const char *rest = line + strlen(name);
        if (!strcmp(name, "init")) result = SAVE_CALL(InitializeFn, "sceSaveDataInitialize3")(NULL);
        else if (!strcmp(name, "mount") && sscanf(rest, "%lld %32s %lld %lld", &a, path, &b, &c) == 4) {
            MountResult mounted;
            result = guest_mount((int32_t)a, path, (uint64_t)b, (uint32_t)c, &mounted);
            memcpy(data, &mounted, answered = sizeof(mounted));
        } else if (!strcmp(name, "umount") && sscanf(rest, "%15s", point.data) == 1)
            result = SAVE_CALL(UmountFn, "sceSaveDataUmount")(&point);
        else if (!strcmp(name, "setparam") && sscanf(rest, "%15s %lld %lld", point.data, &a, &b) == 3) {
            if (b < 0 || b > (long long)sizeof(data) || fread(data, 1, (size_t)b, stdin) != (size_t)b) return 2;
            result = SAVE_CALL(SetParamFn, "sceSaveDataSetParam")(&point, (uint32_t)a, data, (uint64_t)b);
        } else if (!strcmp(name, "getparam") && sscanf(rest, "%15s %lld %lld", point.data, &a, &b) == 3 && b >= 0 && b <= (long long)sizeof(data)) {
            uint64_t got = 0;
            result = SAVE_CALL(GetParamFn, "sceSaveDataGetParam")(&point, (uint32_t)a, data, (uint64_t)b, &got);
            answered = (size_t)got;
        } else if (!strcmp(name, "info") && sscanf(rest, "%15s", point.data) == 1) {
            SearchInfo info = {0};
            result = SAVE_CALL(InfoFn, "sceSaveDataGetMountInfo")(&point, &info);
            memcpy(data, &info, answered = sizeof(info));
        } else if (!strcmp(name, "icon") && sscanf(rest, "%15s %lld", point.data, &a) == 2) {
            if (a < 0 || a > (long long)sizeof(data) || fread(data, 1, (size_t)a, stdin) != (size_t)a) return 2;
            const Icon icon = {.buffer = data, .buffer_size = (uint64_t)a, .data_size = (uint64_t)a};
            result = SAVE_CALL(IconFn, "sceSaveDataSaveIcon")(&point, &icon);
        } else if (!strcmp(name, "open") && sscanf(rest, "%lld %lld %599s", &a, &b, path) == 3)
            result = FILE_CALL(OpenFn, "sceKernelOpen")(path, (int)a, (int)b);
        else if (!strcmp(name, "close") && sscanf(rest, "%lld", &a) == 1)
            result = FILE_CALL(CloseFn, "sceKernelClose")((int)a);
        else if (!strcmp(name, "read") && sscanf(rest, "%lld %lld", &a, &b) == 2 && b >= 0 && b <= (long long)sizeof(data)) {
            result = FILE_CALL(ReadFn, "sceKernelRead")((int)a, data, (uint64_t)b);
            answered = result > 0 ? (size_t)result : 0;
        } else if (!strcmp(name, "write") && sscanf(rest, "%lld %lld", &a, &b) == 2) {
            if (b < 0 || b > (long long)sizeof(data) || fread(data, 1, (size_t)b, stdin) != (size_t)b) return 2;
            result = FILE_CALL(WriteFn, "sceKernelWrite")((int)a, data, (uint64_t)b);
        } else if (!strcmp(name, "lseek") && sscanf(rest, "%lld %lld %lld", &a, &b, &c) == 3)
            result = FILE_CALL(LseekFn, "sceKernelLseek")((int)a, b, (int)c);
        else if (!strcmp(name, "stat") && sscanf(rest, "%599s", path) == 1) {
            memset(data, 0, answered = 120);
            result = FILE_CALL(StatFn, "sceKernelStat")(path, data);
        } else if (!strcmp(name, "fstat") && sscanf(rest, "%lld", &a) == 1) {
            memset(data, 0, answered = 120);
            result = FILE_CALL(FstatFn, "sceKernelFstat")((int)a, data);
        } else { fprintf(stderr, "bad request: %s", line); return 2; }
        reply(result, data, answered);
    }
    runtime_savedata_report();
    return 0;
}

/* ------------------------------------------------------------------------------------------------ tests */

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d (%s): %s\n", __LINE__, title_id, #condition); } } while (0)

static char test_root[1024], save[1200], work[1300], old[1300], marker[1300], meta[1300], file[1300];
static unsigned char expected[FILE_SIZE], buffer[FILE_SIZE], read_back[FILE_SIZE];

static void clear_root(void) {
    if (test_root[0] && isolated(test_root)) remove_tree(test_root);
}
static void write_bytes(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(data, 1, size, f) == size);
    if (f) fclose(f);
}
static int file_is(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    const size_t n = fread(read_back, 1, sizeof(read_back), f);
    const int more = fgetc(f) != EOF;
    fclose(f);
    return n == size && !more && !memcmp(read_back, data, size);
}
static void start_game(void) {
    memset(slots, 0, sizeof(slots));
    SAVE_CALL(InitializeFn, "sceSaveDataInitialize3")(NULL);
}
static void stop_game(void) {
    runtime_file_unmount("/savedata0");
    SAVE_CALL(TerminateFn, "sceSaveDataTerminate")();
}
static void restart_game(void) { stop_game(); start_game(); }
static void begin(const char *title) {
    clear_root();
    CHECK(!make_dirs(test_root));
    runtime_file_configure(test_root, test_root);
    runtime_savedata_configure(title);
    snprintf(save, sizeof(save), "%s/savedata/1/%s/SAVEDATA00", test_root, title);
    snprintf(work, sizeof(work), "%s" WORK_SUFFIX, save);
    snprintf(old, sizeof(old), "%s" OLD_SUFFIX, save);
    snprintf(marker, sizeof(marker), "%s" COMMIT_SUFFIX, save);
    snprintf(meta, sizeof(meta), "%s.sce_sys", save);
    snprintf(file, sizeof(file), "%s/SYSTEM.DAT", save);
    memset(expected, 0, sizeof(expected));
    start_game();
}
static void fill(unsigned char *at, size_t size, uint32_t seed) {
    for (size_t i = 0; i < size; ++i) { seed = seed * 1664525u + 1013904223u; at[i] = (unsigned char)(seed >> 24); }
}
static int64_t open_save(int flags) { return FILE_CALL(OpenFn, "sceKernelOpen")(GUEST_FILE, flags, 0777); }
static int32_t unmount(const MountResult *m) { return SAVE_CALL(UmountFn, "sceSaveDataUmount")(&m->point); }

/* The game's list, load and system data read: the whole file into its buffer, zeros where it could not read. */
static int32_t read_save(void) {
    MountResult m;
    memset(buffer, 0, sizeof(buffer));
    const int32_t r = guest_mount(1, "SAVEDATA00", 96, MODE_RDONLY, &m);
    if (r) return r;
    const int64_t fd = open_save(0);
    CHECK(fd > 0 && FILE_CALL(ReadFn, "sceKernelRead")((int)fd, buffer, FILE_SIZE) >= 0);
    CHECK(FILE_CALL(CloseFn, "sceKernelClose")((int)fd) == 0);
    return unmount(&m);
}
/* The game's save: a probe, then the file created whole or a part of it written in place. */
static int32_t write_save(size_t at, size_t size) {
    MountResult m;
    int32_t r = guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m);
    if (!r) r = unmount(&m);
    const int create = r == ERR_NOT_FOUND;
    if ((r = guest_mount(1, "SAVEDATA00", 96, create ? MODE_RDWR | MODE_CREATE : MODE_RDWR, &m))) return r;
    const int64_t fd = open_save(create ? GUEST_CREATE : 1);
    CHECK(fd > 0);
    if (at) CHECK(FILE_CALL(LseekFn, "sceKernelLseek")((int)fd, (int64_t)at, 0) == (int64_t)at);
    CHECK(FILE_CALL(WriteFn, "sceKernelWrite")((int)fd, buffer + at, size) == (int64_t)size);
    CHECK(FILE_CALL(CloseFn, "sceKernelClose")((int)fd) == 0);
    Param param = {.title = "Catherine"};
    CHECK(SAVE_CALL(SetParamFn, "sceSaveDataSetParam")(&m.point, 0, &param, sizeof(param)) == 0);
    return unmount(&m);
}
static int32_t write_system(uint32_t seed) {
    fill(buffer + SYSTEM_AT, SYSTEM_SIZE, seed);
    const int32_t r = write_save(SYSTEM_AT, SYSTEM_SIZE);
    if (!r) memcpy(expected + SYSTEM_AT, buffer + SYSTEM_AT, SYSTEM_SIZE);
    return r;
}
static int32_t write_story(int position, uint32_t seed) {
    unsigned char *at = buffer + (size_t)position * STORY_POSITION_SIZE;
    memset(at, 0, STORY_POSITION_SIZE);
    at[0] = (unsigned char)position;
    at[1] = 1;
    fill(at + PROGRESS_AT, PROGRESS_SIZE, seed);
    const int32_t r = write_save(0, FILE_SIZE);
    if (!r) memcpy(expected, buffer, FILE_SIZE);
    return r;
}
static int intact(void) {
    return !read_save() && !memcmp(buffer, expected, FILE_SIZE) && file_is(file, expected, FILE_SIZE) && !is_dir(work) &&
           !is_dir(old) && !is_file(marker);
}
/* A first start (system data), then two Story positions. */
static void new_player(const char *title) {
    begin(title);
    CHECK(read_save() == ERR_NOT_FOUND);
    CHECK(write_system(1) == 0);
    CHECK(read_save() == 0 && write_story(0, 100) == 0 && write_system(2) == 0);
    CHECK(read_save() == 0 && write_story(3, 103) == 0 && write_system(3) == 0);
    restart_game();
    CHECK(intact());
}

static void test_modes_keep_story(const char *title) {
    const size_t before = failed_commits + pending_reads + failed_mounts;
    new_player(title);
    uint32_t seed = 10;
    for (int turn = 0; turn < 3; ++turn) {
        for (int mode = 0; mode < 3; ++mode) { /* Babel, Rapunzel, Colosseum */
            CHECK(write_system(seed++) == 0);
            restart_game();
            CHECK(intact());
        }
        CHECK(write_story(5 + turn, seed++) == 0 && write_system(seed++) == 0);
        restart_game();
        CHECK(intact());
    }
    CHECK(failed_commits + pending_reads + failed_mounts == before);
    stop_game();
}

static void test_a_save_that_loses_progress_is_refused(const char *title) {
    new_player(title);
    /* The list failed: the game's buffer is empty and its next save writes all of it. */
    memset(buffer, 0, sizeof(buffer));
    const size_t refused = refused_commits;
    CHECK(write_story(7, 107) == ERR_INTERNAL && refused_commits == refused + 1);
    restart_game();
    CHECK(intact());
    CHECK(write_story(7, 107) == 0);
    CHECK(intact());

    MountResult m;
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == 0);
    const int64_t fd = open_save(GUEST_CREATE); /* emptied, nothing written */
    CHECK(fd > 0 && FILE_CALL(CloseFn, "sceKernelClose")((int)fd) == 0);
    CHECK(unmount(&m) == ERR_INTERNAL && intact());

    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == 0);
    remove_tree(work); /* another process dropped it */
    CHECK(unmount(&m) == ERR_INTERNAL && intact());
    CHECK(refused_commits == refused + 3);
    stop_game();
}

static void test_failed_writes(const char *title) {
    new_player(title);
    MountResult m;
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == 0);
    int64_t fd = open_save(0); /* no write access: the host write fails */
    CHECK(FILE_CALL(WriteFn, "sceKernelWrite")((int)fd, buffer, 16) < 0 && runtime_file_failed_writes("/savedata0") == 1);
    CHECK(FILE_CALL(CloseFn, "sceKernelClose")((int)fd) == 0);
    fd = open_save(1);
    CHECK(FILE_CALL(WriteFn, "sceKernelWrite")((int)fd, "half", 4) == 4);
    CHECK(FILE_CALL(CloseFn, "sceKernelClose")((int)fd) == 0);
    CHECK(unmount(&m) == ERR_INTERNAL && intact());

    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == 0);
    CHECK(runtime_file_failed_writes("/savedata0") == 0);
    CHECK(FILE_CALL(OpenFn, "sceKernelOpen")("/savedata0/missing/SYSTEM.DAT", 1, 0777) < 0);
    CHECK(runtime_file_failed_writes("/savedata0") == 1 && runtime_file_failed_writes("/savedata1") == 0);
    CHECK(unmount(&m) == ERR_INTERNAL && intact());

    /* A first save that failed leaves nothing a later start would take for a save. */
    begin(title);
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR | MODE_CREATE, &m) == 0);
    CHECK(FILE_CALL(OpenFn, "sceKernelOpen")("/savedata0/missing/SYSTEM.DAT", GUEST_CREATE, 0777) < 0);
    CHECK(unmount(&m) == ERR_INTERNAL && !is_dir(save) && !is_dir(work));
    CHECK(read_save() == ERR_NOT_FOUND && write_system(1) == 0 && intact());
    stop_game();
}

/* The title, date and icon lie beside the save: a failure there never costs the progress. */
static void test_failed_metadata(const char *title) {
    new_player(title);
    char param[1400], temp[1500], icon[1400];
    snprintf(param, sizeof(param), "%s/param.bin", meta);
    snprintf(temp, sizeof(temp), "%s" TEMP_SUFFIX, param);
    snprintf(icon, sizeof(icon), "%s/icon0.png", meta);
    CHECK(is_file(param));
    const size_t failed = failed_params;
    CHECK(!make_dirs(temp)); /* its temporary file cannot be created */
    CHECK(write_system(50) == 0 && failed_params == failed + 1 && is_file(param));
    CHECK(rmdir(temp) == 0 && intact());

    MountResult m;
    const Icon first = {.buffer = "first icon", .data_size = 10}, second = {.buffer = "second", .data_size = 6};
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == 0);
    CHECK(SAVE_CALL(IconFn, "sceSaveDataSaveIcon")(&m.point, &first) == 0);
    snprintf(temp, sizeof(temp), "%s" TEMP_SUFFIX, icon);
    CHECK(!make_dirs(temp));
    CHECK(SAVE_CALL(IconFn, "sceSaveDataSaveIcon")(&m.point, &second) == ERR_INTERNAL && file_is(icon, "first icon", 10));
    CHECK(rmdir(temp) == 0 && unmount(&m) == 0 && intact());
    stop_game();
}

/* A complete save whose swap waits for its folder: read-only mounts get it, writable ones are refused. */
static void test_folder_in_use(const char *title) {
    new_player(title);
    MountResult m;
    CHECK(read_save() == 0 && guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == 0);
    fill(buffer + SYSTEM_AT, SYSTEM_SIZE, 60);
    const int64_t fd = open_save(1);
    CHECK(FILE_CALL(WriteFn, "sceKernelWrite")((int)fd, buffer, FILE_SIZE) == FILE_SIZE);
    CHECK(FILE_CALL(CloseFn, "sceKernelClose")((int)fd) == 0);
    write_bytes(old, "in use", 6);
    CHECK(unmount(&m) == 0 && is_file(marker) && file_is(file, expected, FILE_SIZE));
    memcpy(expected, buffer, FILE_SIZE);
    restart_game();
    const size_t reads = pending_reads;
    CHECK(read_save() == 0 && !memcmp(buffer, expected, FILE_SIZE) && pending_reads == reads + 1);
    CHECK(write_save(SYSTEM_AT, SYSTEM_SIZE) == ERR_INTERNAL && is_file(marker) && is_dir(work));
    CHECK(unlink(old) == 0 && intact());

    /* Moved aside and not back yet: the aside copy is the save. */
    CHECK(rename(save, old) == 0);
    write_bytes(save, "in use", 6);
    CHECK(read_save() == 0 && !memcmp(buffer, expected, FILE_SIZE));
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == ERR_INTERNAL && is_dir(old));
    CHECK(unlink(save) == 0 && intact());

    /* A marker that cannot be removed would make the next, half-written copy look complete. */
    CHECK(!make_dirs(marker));
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == ERR_INTERNAL && !is_dir(work));
    CHECK(read_save() == 0 && !memcmp(buffer, expected, FILE_SIZE));
    CHECK(rmdir(marker) == 0 && write_system(61) == 0 && intact());
    stop_game();
}

/* The game stops at every step of a save; the next start has the save before it or the save after it, whole. */
static void test_interrupted_saves(const char *title) {
    for (int step = 0; step < 5; ++step) {
        new_player(title);
        char work_file[1400];
        snprintf(work_file, sizeof(work_file), "%s/SYSTEM.DAT", work);
        MountResult m;
        CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == 0);
        memcpy(buffer, expected, FILE_SIZE);
        fill(buffer + SYSTEM_AT, SYSTEM_SIZE, 70);
        write_bytes(work_file, buffer, step ? FILE_SIZE : FILE_SIZE / 3);
        if (step >= 2) { write_bytes(marker, "", 0); memcpy(expected, buffer, FILE_SIZE); }
        if (step >= 3) CHECK(rename(save, old) == 0);
        if (step >= 4) CHECK(rename(work, save) == 0);
        restart_game();
        CHECK(intact());
        CHECK(write_story(8, 108) == 0 && intact());
        stop_game();
    }
}

static void test_incomplete_and_invalid_files(const char *title) {
    static const size_t sizes[] = {0, 1, 0x48, 3 * STORY_POSITION_SIZE + 2, SYSTEM_AT + 100, FILE_SIZE};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        begin(title);
        CHECK(!make_dirs(save));
        fill(expected, FILE_SIZE, 80);
        for (int p = 0; p < STORY_POSITIONS; ++p) expected[(size_t)p * STORY_POSITION_SIZE + 1] = p == 3;
        write_bytes(file, expected, sizes[i]);
        memset(expected + sizes[i], 0, FILE_SIZE - sizes[i]);
        /* Read as it is and never changed by reading; a missing param.bin is no error. */
        CHECK(read_save() == 0 && !memcmp(buffer, expected, FILE_SIZE) && file_is(file, expected, sizes[i]));
        CHECK(is_dir(save) && write_story(4, 104) == 0);
        restart_game();
        CHECK(intact());
        stop_game();
    }
}

/* 0.1.1 wrote the same file and folders, so its saves are read as they are, also one it left in the middle. */
static void test_saves_of_the_previous_version(const char *title) {
    begin(title);
    CHECK(!make_dirs(save) && !make_dirs(meta) && !make_dirs(work));
    for (int p = 0; p < 20; p += 6) {
        unsigned char *at = expected + (size_t)p * STORY_POSITION_SIZE;
        at[0] = (unsigned char)p;
        at[1] = 1;
        fill(at + PROGRESS_AT, PROGRESS_SIZE, (uint32_t)p);
    }
    fill(expected + SYSTEM_AT, SYSTEM_SIZE, 90);
    write_bytes(file, expected, FILE_SIZE);
    CHECK(intact());
    CHECK(write_system(91) == 0);
    restart_game();
    CHECK(intact());
    stop_game();
}

/* "Cannot tell" is never answered as "no save yet": the game would create an empty one over it. */
static void test_unreadable_folder(const char *title) {
    begin(title);
    MountResult m;
    char parent[1300];
    parent_of(save, parent, sizeof(parent));
    CHECK(!make_dirs(parent)); /* without it Windows answers "not found" for any name below */
#ifdef _WIN32
    const char *name = "SAVE?DATA";
#else
    const char *name = "SAVEDATA00";
    CHECK(symlink("SAVEDATA00", save) == 0);
#endif
    CHECK(guest_mount(1, name, 96, MODE_RDONLY, &m) == ERR_INTERNAL);
    CHECK(guest_mount(1, name, 96, MODE_RDWR, &m) == ERR_INTERNAL);
    CHECK(guest_mount(1, name, 96, MODE_RDWR | MODE_CREATE, &m) == ERR_INTERNAL);
#ifndef _WIN32
    CHECK(unlink(save) == 0);
#endif
    stop_game();
}

/* An antivirus or indexer has the save open while the game unmounts it: the swap waits a moment for it. */
static void *let_go(void *held) {
    const struct timespec moment = {0, 150000000};
    nanosleep(&moment, NULL);
    fclose(held);
    return NULL;
}
static void test_file_held_for_a_moment(const char *title) {
    new_player(title);
    MountResult m;
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR, &m) == 0);
    FILE *held = fopen(file, "rb");
    pthread_t thread = 0;
    const int holding = held && !pthread_create(&thread, NULL, let_go, held);
    CHECK(holding);
    CHECK(unmount(&m) == 0 && !is_file(marker));
    if (holding) pthread_join(thread, NULL);
    else if (held) fclose(held);
    CHECK(intact());
    stop_game();
}

/* The window waits while this is nonzero: a mounted save, then the moment the game needs for its next mount. */
static void test_pending(const char *title) {
    begin(title);
    __atomic_store_n(&last_write_ms, monotonic_ms() - SAVE_SETTLE_MS, __ATOMIC_RELEASE);
    CHECK(!runtime_savedata_pending());
    MountResult m;
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDWR | MODE_CREATE, &m) == 0 && runtime_savedata_pending());
    CHECK(unmount(&m) == 0 && runtime_savedata_active_mounts() == 0 && runtime_savedata_pending());
    __atomic_store_n(&last_write_ms, monotonic_ms() - SAVE_SETTLE_MS, __ATOMIC_RELEASE);
    CHECK(!runtime_savedata_pending());
    CHECK(guest_mount(1, "SAVEDATA00", 96, MODE_RDONLY, &m) == 0 && runtime_savedata_pending());
    CHECK(unmount(&m) == 0 && !runtime_savedata_pending());
    stop_game();
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--serve")) return serve(argv[2]);
    char temp[1024];
#ifdef _WIN32
    char raw[MAX_PATH];
    const DWORD n = GetTempPathA(sizeof(raw), raw);
    if (!n || n >= sizeof(raw)) return 1;
#else
    const char *raw = getenv("TMPDIR");
    if (!raw || !*raw) raw = "/tmp";
#endif
    if (!full_path(raw, temp, sizeof(temp))) return 1;
    snprintf(test_root, sizeof(test_root), "%.900s/cfb-save-progress-%d", temp, (int)getpid());
    if (!isolated(test_root)) { printf("FAIL: no isolated temporary folder\n"); return 1; }
    static const char *const titles[] = {"CUSA14836", "CUSA15036"};
    static void (*const tests[])(const char *) = {
        test_modes_keep_story, test_a_save_that_loses_progress_is_refused, test_failed_writes, test_failed_metadata,
        test_folder_in_use, test_interrupted_saves, test_incomplete_and_invalid_files, test_saves_of_the_previous_version,
        test_unreadable_folder, test_file_held_for_a_moment, test_pending};
    for (size_t t = 0; t < 2; ++t)
        for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) tests[i](titles[t]);
    clear_root();
    CHECK(!is_dir(test_root));
    printf("%s (%d checks, %d failures)\n", failures ? "FAILED" : "OK", checks, failures);
    return failures ? 1 : 0;
}
