#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "hang_watchdog.h"
#include "crash_report.h"
#include "hang_report.h"
#include "runtime_log.h"
#include <stdio.h>
#include <string.h>

enum { WINDOW_TIMEOUT_MS = 5000, FRAME_STALL_MS = 15000, ENGINE_STALL_MS = 5000, POLL_MS = 1000, WALK_TIMEOUT_MS = 500 };

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <psapi.h>
#include <tlhelp32.h>

static HangWatchdogConfig config;
static char logs_dir[4200], session_log[260], version[64], game_build[128], os_name[192];
static HWND window;
static HANDLE log_handle = INVALID_HANDLE_VALUE;

/* The stack walk runs on its own thread, so the watchdog can resume the walked thread even when the unwinder
 * blocks on a lock that thread holds (the loader's function tables). */
static HANDLE walk_request, walk_done;
static DWORD walker_id;
static CONTEXT walk_context;
static DWORD64 walk_frames[HANG_REPORT_MAX_FRAMES];
static unsigned walk_count;
static int walker_busy;

/* The watchdog's own buffers: nothing is allocated while a thread is suspended. */
static DWORD thread_ids[HANG_REPORT_MAX_THREADS];
static DWORD64 frames[HANG_REPORT_MAX_FRAMES];
static char where[HANG_REPORT_MAX_FRAMES][160];
static char text[32768];
static char state[65536];

static int readable(DWORD64 address, size_t bytes) {
    MEMORY_BASIC_INFORMATION info;
    if (!address || VirtualQuery((const void *)(uintptr_t)address, &info, sizeof(info)) != sizeof(info)) return 0;
    const DWORD pages = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                        PAGE_EXECUTE_WRITECOPY;
    return info.State == MEM_COMMIT && (info.Protect & pages) && !(info.Protect & PAGE_GUARD) &&
           address + bytes <= (DWORD64)(uintptr_t)info.BaseAddress + info.RegionSize;
}

static int read_word(DWORD64 address, DWORD64 *value) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)address, value, sizeof(*value), &got) &&
           got == sizeof(*value);
}

static int guest_code(DWORD64 address) {
    uint64_t offset = 0;
    int moved = 0;
    return config.guest_location((uintptr_t)address, &offset, &moved);
}

/* Host frames from the unwind tables, then guest frames from the rbp chain: guest code has no unwind tables but
 * keeps frame pointers. */
static unsigned walk(const CONTEXT *start, DWORD64 *out) {
    CONTEXT context = *start;
    unsigned count = 0;
    int guest = 0;
    while (count < HANG_REPORT_MAX_FRAMES && context.Rip) {
        out[count++] = context.Rip;
        if ((guest = guest_code(context.Rip))) break;
        const DWORD64 rsp = context.Rsp;
        if (!readable(rsp, 64)) break;
        DWORD64 base = 0;
        PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &base, NULL);
        if (function) {
            PVOID handler = NULL;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, function, &context, &handler, &establisher, NULL);
        } else {
            /* Only the innermost frame can be a leaf function, with its return address on top of the stack. */
            if (count > 1 || !read_word(rsp, &context.Rip)) break;
            context.Rsp += 8;
        }
        if (context.Rsp <= rsp) break;
    }
    for (DWORD64 rbp = context.Rbp; guest && count < HANG_REPORT_MAX_FRAMES && rbp;) {
        DWORD64 next = 0, ret = 0;
        if (!read_word(rbp, &next) || !read_word(rbp + 8, &ret) || !ret) break;
        out[count++] = ret;
        if (next <= rbp) break;
        rbp = next;
    }
    return count;
}

static DWORD WINAPI walker(LPVOID unused) {
    (void)unused;
    for (;;) {
        WaitForSingleObject(walk_request, INFINITE);
        walk_count = walk(&walk_context, walk_frames);
        SetEvent(walk_done);
    }
}

/* Suspends the thread only for its context and stack walk, and always resumes it. */
static unsigned capture(DWORD id, char *name, size_t name_size, const char **note) {
    name[0] = 0;
    HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!thread) {
        *note = "the thread could not be opened";
        return 0;
    }
    PWSTR description = NULL;
    if (SUCCEEDED(GetThreadDescription(thread, &description)) && description) {
        if (!WideCharToMultiByte(CP_UTF8, 0, description, -1, name, (int)name_size, NULL, NULL)) name[0] = 0;
        name[name_size - 1] = 0;
        LocalFree(description);
    }
    unsigned count = 0;
    if (SuspendThread(thread) == (DWORD)-1) {
        *note = "the thread could not be suspended";
    } else {
        CONTEXT context;
        memset(&context, 0, sizeof(context));
        context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (!GetThreadContext(thread, &context)) {
            *note = "no thread context";
        } else {
            frames[0] = context.Rip;
            count = 1;
            if (walker_busy && WaitForSingleObject(walk_done, 0) == WAIT_OBJECT_0) walker_busy = 0;
            if (walker_busy) {
                *note = "stack walk unavailable";
            } else {
                walk_context = context;
                SetEvent(walk_request);
                if (WaitForSingleObject(walk_done, WALK_TIMEOUT_MS) == WAIT_OBJECT_0) {
                    count = walk_count;
                    memcpy(frames, walk_frames, count * sizeof(*frames));
                } else {
                    walker_busy = 1;
                    *note = "stack walk timed out";
                }
            }
        }
        ResumeThread(thread);
    }
    CloseHandle(thread);
    return count;
}

/* Module file names only: no folders, so no user or install paths. */
static void describe(DWORD64 address, char *out, size_t size) {
    uint64_t offset = 0;
    int moved = 0;
    if (config.guest_location((uintptr_t)address, &offset, &moved)) {
        snprintf(out, size, "guest offset 0x%llx%s", (unsigned long long)offset, moved ? " (moved access)" : "");
        return;
    }
    MEMORY_BASIC_INFORMATION info;
    wchar_t path[MAX_PATH];
    char utf8[MAX_PATH * 3];
    if (VirtualQuery((const void *)(uintptr_t)address, &info, sizeof(info)) == sizeof(info) && info.Type == MEM_IMAGE &&
        K32GetMappedFileNameW(GetCurrentProcess(), info.AllocationBase, path, MAX_PATH) &&
        WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), NULL, NULL)) {
        snprintf(out, size, "%s+0x%llx", hang_report_base_name(utf8),
                 (unsigned long long)(address - (DWORD64)(uintptr_t)info.AllocationBase));
        return;
    }
    snprintf(out, size, "0x%016llx", (unsigned long long)address);
}

static unsigned list_threads(unsigned *total) {
    *total = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    const DWORD process = GetCurrentProcessId(), self = GetCurrentThreadId();
    unsigned count = 0;
    THREADENTRY32 entry = {.dwSize = sizeof(entry)};
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != process) continue;
        ++*total;
        if (entry.th32ThreadID != self && entry.th32ThreadID != walker_id && count < HANG_REPORT_MAX_THREADS)
            thread_ids[count++] = entry.th32ThreadID;
    }
    CloseHandle(snapshot);
    return count;
}

/* The next free hang_NNN.txt, created exclusively. */
static HANDLE create_report(char *name, size_t size) {
    char pattern[4300];
    snprintf(pattern, sizeof(pattern), "%s\\hang_*.txt", logs_dir);
    unsigned last = 0;
    WIN32_FIND_DATAA found;
    HANDLE find = FindFirstFileA(pattern, &found);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            unsigned number = 0;
            if (hang_report_number(found.cFileName, &number) && number > last) last = number;
        } while (FindNextFileA(find, &found));
        FindClose(find);
    }
    CreateDirectoryA(logs_dir, NULL);
    for (unsigned number = last + 1, tries = 0; tries < 1000; ++number, ++tries) {
        char path[4300];
        if (!hang_report_file_name(number, name, size)) break;
        snprintf(path, sizeof(path), "%s\\%s", logs_dir, name);
        HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS) return file;
    }
    return INVALID_HANDLE_VALUE;
}

static void put(HANDLE file, const char *data, size_t length) {
    DWORD written = 0;
    if (length) WriteFile(file, data, (DWORD)length, &written, NULL);
}

/* Straight to the log's file handle: the C runtime's stream lock may be held by a frozen thread. */
static void log_line(const char *line) {
    if (log_handle != INVALID_HANDLE_VALUE && log_handle != (HANDLE)-2) put(log_handle, line, strlen(line));
}

/* Each block goes to the file as soon as it is captured, so a watchdog stuck on a later thread still leaves the
 * earlier ones. */
static void write_report(const char *reason) {
    char name[32], line[512];
    runtime_log_mark_crash();
    HANDLE file = create_report(name, sizeof(name));
    if (file == INVALID_HANDLE_VALUE) {
        snprintf(line, sizeof(line), "Hang diagnostic could not be written (%s)\n", reason);
        log_line(line);
        return;
    }
    unsigned total = 0;
    const unsigned count = list_threads(&total);
    SYSTEMTIME now;
    GetLocalTime(&now);
    char stamp[32];
    snprintf(stamp, sizeof(stamp), "%04u-%02u-%02uT%02u:%02u:%02u", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
             now.wSecond);
    HangReport report = {reason, version, game_build[0] ? game_build : NULL, os_name[0] ? os_name : NULL, stamp,
                         session_log[0] ? session_log : NULL, GetTickCount64() - config.start_ms, GetCurrentProcessId(),
                         config.frames(), total, count};
    size_t length = hang_report_format(&report, text, sizeof(text)), used = length;
    put(file, text, length);
    /* Before the stacks: suspending threads one by one takes time, and the engine may move on meanwhile. */
    if (config.vblanks) {
        length = (size_t)snprintf(state, sizeof(state), "\nVideoOut vblanks: %llu\n",
                                  (unsigned long long)config.vblanks());
        put(file, state, length);
        used += length;
    }
    size_t (*const blocks[])(char *, size_t) = {config.engine_state, config.guest_state};
    for (size_t b = 0; b < sizeof(blocks) / sizeof(*blocks); ++b) {
        if (!blocks[b]) continue;
        state[0] = '\n';
        length = blocks[b](state + 1, sizeof(state) - 1);
        if (length) {
            put(file, state, length + 1);
            used += length + 1;
        }
    }
    if (config.preserve) config.preserve();
    const DWORD window_thread = GetWindowThreadProcessId(window, NULL);
    for (unsigned i = 0; i < count; ++i) {
        char thread_name[64];
        const char *note = NULL;
        const unsigned depth = capture(thread_ids[i], thread_name, sizeof(thread_name), &note);
        const char *lines[HANG_REPORT_MAX_FRAMES];
        for (unsigned d = 0; d < depth; ++d) {
            describe(frames[d], where[d], sizeof(where[d]));
            lines[d] = where[d];
        }
        const HangThread thread = {thread_ids[i], thread_name, note, thread_ids[i] == window_thread, depth, lines};
        length = hang_report_format_thread(&thread, text, sizeof(text));
        if (used + length > HANG_REPORT_MAX_BYTES) {
            static const char cut[] = "\n(report cut at its size limit)\n";
            put(file, cut, sizeof(cut) - 1);
            break;
        }
        put(file, text, length);
        used += length;
    }
    put(file, "\n" CRASH_REPORT_RULE, sizeof("\n" CRASH_REPORT_RULE) - 1);
    CloseHandle(file);
    snprintf(line, sizeof(line), "Hang diagnostic written: %s\\%s (%s)\n", hang_report_base_name(logs_dir), name, reason);
    log_line(line);
}

/* The engine's frame count against the vblank: a frame count that stops while vblanks go on is an engine that no
 * longer finishes frames, whatever the presentation does. */
typedef struct {
    int known, reported;
    uint64_t frames, vblanks;
    ULONGLONG changed;
} EngineWatch;

static int engine_stalled(EngineWatch *w, ULONGLONG now, int minimized) {
    uint64_t frames = 0;
    if (!config.engine_frames || !config.vblanks || !config.engine_frames(&frames)) return 0;
    const uint64_t vblanks = config.vblanks();
    if (!w->known || frames != w->frames || minimized) {
        if (w->reported && frames != w->frames) {
            char line[160];
            snprintf(line, sizeof(line), "Hang watch: the engine finished a frame again after %.1f s\n",
                     (double)(now - w->changed) / 1000.0);
            log_line(line);
        }
        *w = (EngineWatch){1, 0, frames, vblanks, now};
        return 0;
    }
    if (w->reported || vblanks == w->vblanks || now - w->changed < ENGINE_STALL_MS) return 0;
    w->reported = 1;
    return 1;
}

static DWORD WINAPI watch(LPVOID unused) {
    (void)unused;
    int reports = 0, window_hung = 0, stalled = 0;
    uint64_t last_frames = config.frames();
    ULONGLONG changed = GetTickCount64();
    EngineWatch engine = {0};
    while (reports < HANG_REPORT_MAX_PER_RUN) {
        Sleep(POLL_MS);
        if (!IsWindow(window)) return 0;
        DWORD_PTR result = 0;
        const int answered =
            SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, WINDOW_TIMEOUT_MS, &result) != 0;
        if (!answered && !window_hung) {
            write_report("the game window stopped answering for 5 s");
            ++reports;
        }
        window_hung = !answered;
        const ULONGLONG now = GetTickCount64();
        const uint64_t frames_now = config.frames();
        if (frames_now && engine_stalled(&engine, now, IsIconic(window)) && reports < HANG_REPORT_MAX_PER_RUN) {
            write_report("the engine finished no frame for 5 s while the vblank kept running");
            ++reports;
            stalled = 1; /* the same freeze */
        }
        /* Minimized or in the background, the game may stop presenting on purpose. */
        if (frames_now != last_frames || IsIconic(window) || GetForegroundWindow() != window) {
            last_frames = frames_now;
            changed = now;
            stalled = 0;
        } else if (frames_now && !stalled && reports < HANG_REPORT_MAX_PER_RUN && now - changed >= FRAME_STALL_MS) {
            stalled = 1;
            write_report("the game presented no frame for 15 s");
            ++reports;
        }
    }
    return 0;
}

static void copy(char *out, size_t size, const char *value) { snprintf(out, size, "%s", value ? value : ""); }

void hang_watchdog_start(const HangWatchdogConfig *settings) {
    static int started;
    if (started || !settings->window || !settings->frames || !settings->guest_location) return;
    started = 1;
    config = *settings;
    window = (HWND)settings->window;
    copy(logs_dir, sizeof(logs_dir), settings->logs_dir);
    copy(session_log, sizeof(session_log), settings->session_log ? hang_report_base_name(settings->session_log) : NULL);
    copy(version, sizeof(version), settings->version);
    copy(game_build, sizeof(game_build), settings->game_build);
    copy(os_name, sizeof(os_name), settings->os);
    log_handle = (HANDLE)_get_osfhandle(2);
    walk_request = CreateEventW(NULL, FALSE, FALSE, NULL);
    walk_done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!walk_request || !walk_done) return;
    HANDLE walk_thread = CreateThread(NULL, 64 * 1024, walker, NULL, 0, &walker_id);
    HANDLE watch_thread = walk_thread ? CreateThread(NULL, 256 * 1024, watch, NULL, 0, NULL) : NULL;
    if (walk_thread) {
        SetThreadDescription(walk_thread, L"cfb:hang_walk");
        CloseHandle(walk_thread);
    }
    if (watch_thread) {
        SetThreadDescription(watch_thread, L"cfb:hang_watch");
        CloseHandle(watch_thread);
    }
}
#else
#include <SDL3/SDL.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

static HangWatchdogConfig config;
static char logs_dir[4200], session_log[260], version[64], game_build[128], os_name[192];
static int capture_signal;
static Uint32 probe_event;

/* One capture at a time: the handler of the signalled thread fills these and raises capture_done. */
static atomic_int capture_tid, capture_done;
static uint64_t capture_frames[HANG_REPORT_MAX_FRAMES];
static atomic_uint capture_count;

static pid_t thread_ids[HANG_REPORT_MAX_THREADS];
static uint64_t frames[HANG_REPORT_MAX_FRAMES];
static char where[HANG_REPORT_MAX_FRAMES][160];
static char text[32768];
static char state[65536];

static uint64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static int read_words(uint64_t address, uint64_t *out, size_t count) {
    struct iovec local = {out, count * sizeof(*out)}, remote = {(void *)(uintptr_t)address, count * sizeof(*out)};
    return address && process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)(count * sizeof(*out));
}

/* Signal context: process_vm_readv reads, so a bad frame pointer cannot fault. Guest and project code keep frame
 * pointers; the walk ends at the first frame without one. */
static void capture_handler(int sig, siginfo_t *info, void *context) {
    (void)sig;
    (void)info;
    if (atomic_load(&capture_tid) != (int)syscall(SYS_gettid)) return;
    const int saved_errno = errno; /* the interrupted code may be about to read it */
    const ucontext_t *uc = context;
    uint64_t rbp = (uint64_t)uc->uc_mcontext.gregs[REG_RBP];
    unsigned count = 0;
    capture_frames[count++] = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
    while (count < HANG_REPORT_MAX_FRAMES && rbp) {
        uint64_t frame[2];
        if (!read_words(rbp, frame, 2) || !frame[1] || frame[0] <= rbp) break;
        capture_frames[count++] = frame[1];
        rbp = frame[0];
    }
    atomic_store(&capture_count, count);
    atomic_store(&capture_done, 1);
    errno = saved_errno;
}

static void thread_name(pid_t tid, char *name, size_t size) {
    char path[64];
    name[0] = 0;
    snprintf(path, sizeof(path), "/proc/self/task/%d/comm", (int)tid);
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    const ssize_t n = read(fd, name, size - 1);
    close(fd);
    name[n > 0 ? (size_t)n : 0] = 0;
    name[strcspn(name, "\n")] = 0;
}

/* The thread keeps running: it only answers a signal with its registers and frame-pointer chain. */
static unsigned capture(pid_t tid, const char **note) {
    atomic_store(&capture_done, 0);
    atomic_store(&capture_tid, (int)tid);
    unsigned count = 0;
    if (syscall(SYS_tgkill, getpid(), tid, capture_signal)) {
        *note = "the thread could not be signalled";
    } else {
        for (int waited = 0; waited < WALK_TIMEOUT_MS && !atomic_load(&capture_done); waited += 5) usleep(5000);
        if (atomic_load(&capture_done)) {
            count = atomic_load(&capture_count);
            memcpy(frames, capture_frames, count * sizeof(*frames));
        } else {
            *note = "the thread did not answer (signals blocked or stopped in the kernel)";
        }
    }
    atomic_store(&capture_tid, 0);
    return count;
}

/* Module file names only: no folders, so no user or install paths. */
static void describe(uint64_t address, char *out, size_t size) {
    uint64_t offset = 0;
    int moved = 0;
    if (config.guest_location((uintptr_t)address, &offset, &moved)) {
        snprintf(out, size, "guest offset 0x%llx%s", (unsigned long long)offset, moved ? " (moved access)" : "");
        return;
    }
    Dl_info info;
    if (dladdr((void *)(uintptr_t)address, &info) && info.dli_fname && info.dli_fbase) {
        snprintf(out, size, "%s+0x%llx", hang_report_base_name(info.dli_fname),
                 (unsigned long long)(address - (uint64_t)(uintptr_t)info.dli_fbase));
        return;
    }
    snprintf(out, size, "0x%016llx", (unsigned long long)address);
}

static unsigned list_threads(unsigned *total, pid_t *window_thread) {
    *total = 0;
    *window_thread = 0;
    DIR *dir = opendir("/proc/self/task");
    if (!dir) return 0;
    const pid_t self = (pid_t)syscall(SYS_gettid);
    unsigned count = 0;
    for (struct dirent *e; (e = readdir(dir));) {
        const pid_t tid = (pid_t)strtol(e->d_name, NULL, 10);
        if (tid <= 0) continue;
        ++*total;
        char name[32];
        thread_name(tid, name, sizeof(name));
        if (!strcmp(name, "cfb:window")) *window_thread = tid;
        if (tid != self && count < HANG_REPORT_MAX_THREADS) thread_ids[count++] = tid;
    }
    closedir(dir);
    return count;
}

/* The next free hang_NNN.txt, created exclusively. */
static int create_report(char *name, size_t size) {
    unsigned last = 0;
    DIR *dir = opendir(logs_dir);
    if (dir) {
        for (struct dirent *e; (e = readdir(dir));) {
            unsigned number = 0;
            if (hang_report_number(e->d_name, &number) && number > last) last = number;
        }
        closedir(dir);
    }
    mkdir(logs_dir, 0777);
    for (unsigned number = last + 1, tries = 0; tries < 1000; ++number, ++tries) {
        char path[4300];
        if (!hang_report_file_name(number, name, size)) break;
        snprintf(path, sizeof(path), "%s/%s", logs_dir, name);
        const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0 || errno != EEXIST) return fd;
    }
    return -1;
}

static void put(int fd, const char *data, size_t length) {
    while (length) {
        const ssize_t n = write(fd, data, length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        data += n;
        length -= (size_t)n;
    }
}

/* Straight to the log's descriptor: the stdio lock may be held by a frozen thread. */
static void log_line(const char *line) { put(2, line, strlen(line)); }

static void write_report(const char *reason) {
    char name[32], line[512];
    runtime_log_mark_crash();
    const int file = create_report(name, sizeof(name));
    if (file < 0) {
        snprintf(line, sizeof(line), "Hang diagnostic could not be written (%s)\n", reason);
        log_line(line);
        return;
    }
    unsigned total = 0;
    pid_t window_thread = 0;
    const unsigned count = list_threads(&total, &window_thread);
    const time_t wall = time(NULL);
    struct tm local;
    char stamp[32];
    localtime_r(&wall, &local);
    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &local);
    HangReport report = {reason, version, game_build[0] ? game_build : NULL, os_name[0] ? os_name : NULL, stamp,
                         session_log[0] ? session_log : NULL, now_ms() - config.start_ms, (uint64_t)getpid(),
                         config.frames(), total, count};
    size_t length = hang_report_format(&report, text, sizeof(text)), used = length;
    put(file, text, length);
    if (config.vblanks) {
        length = (size_t)snprintf(state, sizeof(state), "\nVideoOut vblanks: %llu\n",
                                  (unsigned long long)config.vblanks());
        put(file, state, length);
        used += length;
    }
    size_t (*const blocks[])(char *, size_t) = {config.engine_state, config.guest_state};
    for (size_t b = 0; b < sizeof(blocks) / sizeof(*blocks); ++b) {
        if (!blocks[b]) continue;
        state[0] = '\n';
        length = blocks[b](state + 1, sizeof(state) - 1);
        if (length) {
            put(file, state, length + 1);
            used += length + 1;
        }
    }
    if (config.preserve) config.preserve();
    for (unsigned i = 0; i < count; ++i) {
        char name_text[32];
        const char *note = NULL;
        thread_name(thread_ids[i], name_text, sizeof(name_text));
        const unsigned depth = capture(thread_ids[i], &note);
        const char *lines[HANG_REPORT_MAX_FRAMES];
        for (unsigned d = 0; d < depth; ++d) {
            describe(frames[d], where[d], sizeof(where[d]));
            lines[d] = where[d];
        }
        const HangThread thread = {(uint64_t)thread_ids[i], name_text, note, thread_ids[i] == window_thread, depth, lines};
        length = hang_report_format_thread(&thread, text, sizeof(text));
        if (used + length > HANG_REPORT_MAX_BYTES) {
            static const char cut[] = "\n(report cut at its size limit)\n";
            put(file, cut, sizeof(cut) - 1);
            break;
        }
        put(file, text, length);
        used += length;
    }
    put(file, "\n" CRASH_REPORT_RULE, sizeof("\n" CRASH_REPORT_RULE) - 1);
    close(file);
    snprintf(line, sizeof(line), "Hang diagnostic written: %s/%s (%s)\n", hang_report_base_name(logs_dir), name, reason);
    log_line(line);
}

typedef struct {
    int known, reported;
    uint64_t frames, vblanks;
    uint64_t changed;
} EngineWatch;

static int engine_stalled(EngineWatch *w, uint64_t now, int minimized) {
    uint64_t frames_now = 0;
    if (!config.engine_frames || !config.vblanks || !config.engine_frames(&frames_now)) return 0;
    const uint64_t vblanks = config.vblanks();
    if (!w->known || frames_now != w->frames || minimized) {
        if (w->reported && frames_now != w->frames) {
            char line[160];
            snprintf(line, sizeof(line), "Hang watch: the engine finished a frame again after %.1f s\n",
                     (double)(now - w->changed) / 1000.0);
            log_line(line);
        }
        *w = (EngineWatch){1, 0, frames_now, vblanks, now};
        return 0;
    }
    if (w->reported || vblanks == w->vblanks || now - w->changed < ENGINE_STALL_MS) return 0;
    w->reported = 1;
    return 1;
}

/* The window thread empties SDL's queue with SDL_PollEvent; a probe event of our own type still queued after 5 s
 * means it stopped answering (Windows asks the window with WM_NULL instead). */
static int window_answering(uint64_t *queued_at, uint64_t now) {
    if (!probe_event) return 1;
    SDL_Event pending;
    if (SDL_PeepEvents(&pending, 1, SDL_PEEKEVENT, probe_event, probe_event) <= 0) {
        SDL_Event probe;
        SDL_zero(probe);
        probe.type = probe_event;
        *queued_at = SDL_PushEvent(&probe) ? now : 0;
        return 1;
    }
    return !*queued_at || now - *queued_at < WINDOW_TIMEOUT_MS;
}

/* Keyboard focus stands for the foreground window; reading SDL's window flags is a plain field read. A minimized
 * window has no focus, so its flags come from the game's one window itself. */
static void window_state(int *foreground, int *minimized) {
    int count = 0;
    SDL_Window **windows = SDL_GetWindows(&count);
    *foreground = SDL_GetKeyboardFocus() != NULL;
    *minimized = windows && count > 0 && (SDL_GetWindowFlags(windows[0]) & SDL_WINDOW_MINIMIZED) != 0;
    SDL_free(windows);
}

static void *watch(void *unused) {
    (void)unused;
    int reports = 0, window_hung = 0, stalled = 0;
    uint64_t last_frames = config.frames(), changed = now_ms(), queued_at = 0;
    EngineWatch engine = {0};
    while (reports < HANG_REPORT_MAX_PER_RUN) {
        usleep(POLL_MS * 1000);
        const uint64_t now = now_ms();
        const int answered = window_answering(&queued_at, now);
        if (!answered && !window_hung) {
            write_report("the game window stopped answering for 5 s");
            ++reports;
        }
        window_hung = !answered;
        int foreground = 0, minimized = 0;
        window_state(&foreground, &minimized);
        const uint64_t frames_now = config.frames();
        if (frames_now && engine_stalled(&engine, now, minimized) && reports < HANG_REPORT_MAX_PER_RUN) {
            write_report("the engine finished no frame for 5 s while the vblank kept running");
            ++reports;
            stalled = 1;
        }
        if (frames_now != last_frames || minimized || !foreground) {
            last_frames = frames_now;
            changed = now;
            stalled = 0;
        } else if (frames_now && !stalled && reports < HANG_REPORT_MAX_PER_RUN && now - changed >= FRAME_STALL_MS) {
            stalled = 1;
            write_report("the game presented no frame for 15 s");
            ++reports;
        }
    }
    return NULL;
}

static void copy(char *out, size_t size, const char *value) { snprintf(out, size, "%s", value ? value : ""); }

void hang_watchdog_start(const HangWatchdogConfig *settings) {
    static int started;
    if (started || !settings->frames || !settings->guest_location) return;
    started = 1;
    config = *settings;
    copy(logs_dir, sizeof(logs_dir), settings->logs_dir);
    copy(session_log, sizeof(session_log), settings->session_log ? hang_report_base_name(settings->session_log) : NULL);
    copy(version, sizeof(version), settings->version);
    copy(game_build, sizeof(game_build), settings->game_build);
    copy(os_name, sizeof(os_name), settings->os);
    capture_signal = SIGRTMIN + 4;
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = capture_handler;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&action.sa_mask);
    if (sigaction(capture_signal, &action, NULL)) return;
    probe_event = SDL_RegisterEvents(1);
    if (probe_event == (Uint32)-1) probe_event = 0;
    pthread_attr_t attributes;
    pthread_t thread;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 256 * 1024);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    if (!pthread_create(&thread, &attributes, watch, NULL)) pthread_setname_np(thread, "cfb:hang_watch");
    pthread_attr_destroy(&attributes);
}
#endif
