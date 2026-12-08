#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "crash_dump.h"

#include <stdio.h>
#include <string.h>

int cfb_crash_dump_path(char *out, size_t size, const char *log_path, int attempt) {
    if (!out || !size || !log_path) return 0;
    const char *dot = strrchr(log_path, '.');
    const char *slash = strrchr(log_path, '\\');
    const char *forward = strrchr(log_path, '/');
    if (forward && (!slash || forward > slash)) slash = forward;
    if (!dot || (slash && dot < slash)) return 0;
    const size_t stem = (size_t)(dot - log_path);
    const int length = attempt >= 2 ? snprintf(out, size, "%.*s_%d.dmp", (int)stem, log_path, attempt)
                                    : snprintf(out, size, "%.*s.dmp", (int)stem, log_path);
    return length > 0 && (size_t)length < size;
}

static const char *file_name(const char *path) {
    const char *name = path;
    for (const char *p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

int cfb_crash_dump_comment(char *out, size_t size, unsigned long process, unsigned long code, unsigned long thread,
                           const char *log_name) {
    if (!out || !size || !log_name) return 0;
    const int length = snprintf(out, size, CFB_CRASH_DUMP_COMMENT_PREFIX "%lu, exception 0x%08lx on thread %lu"
                                CFB_CRASH_DUMP_LOG_MARK "%s", process, code, thread, file_name(log_name));
    return length > 0 && (size_t)length < size;
}

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <io.h>

#include "runtime_log.h"

#define DUMP_TIMEOUT_MS 60000

typedef BOOL(WINAPI *WriteDump)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

static WriteDump write_minidump;
static HANDLE dump_thread, request_event, done_event;
static EXCEPTION_POINTERS *volatile request;
static volatile DWORD request_thread;
static volatile LONG busy, written;
static char dump_path[4300], dump_comment[1100], dump_line[4400];

/* Straight to the log's handle: the stdio lock may be held by a thread the dump has suspended. */
static void say(const char *text) {
    const HANDLE log = (HANDLE)_get_osfhandle(2);
    DWORD done = 0;
    if (log != INVALID_HANDLE_VALUE) WriteFile(log, text, (DWORD)strlen(text), &done, NULL);
}

static HANDLE create_dump_file(const char *log_path) {
    for (int attempt = 1; attempt < CFB_CRASH_DUMP_ATTEMPTS; ++attempt) {
        if (!cfb_crash_dump_path(dump_path, sizeof(dump_path), log_path, attempt)) return INVALID_HANDLE_VALUE;
        HANDLE file = CreateFileA(dump_path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE) return file;
        if (GetLastError() != ERROR_FILE_EXISTS) return INVALID_HANDLE_VALUE;
    }
    return INVALID_HANDLE_VALUE;
}

static int write_dump(void) {
    const char *log_path = runtime_log_session_path();
    if (!write_minidump || !log_path[0]) {
        say("Minidump: not written (no dbghelp or no session log)\n");
        return 0;
    }
    HANDLE file = create_dump_file(log_path);
    if (file == INVALID_HANDLE_VALUE) {
        say("Minidump: not written (the file could not be created)\n");
        return 0;
    }
    cfb_crash_dump_comment(dump_comment, sizeof(dump_comment), GetCurrentProcessId(),
                           request ? request->ExceptionRecord->ExceptionCode : 0ul, (unsigned long)request_thread, log_path);
    MINIDUMP_USER_STREAM stream = {CommentStreamA, (ULONG)strlen(dump_comment) + 1, dump_comment};
    MINIDUMP_USER_STREAM_INFORMATION streams = {1, &stream};
    MINIDUMP_EXCEPTION_INFORMATION exception = {request_thread, request, FALSE};
    const MINIDUMP_TYPE type = (MINIDUMP_TYPE)(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
                                               MiniDumpWithProcessThreadData | MiniDumpWithFullMemoryInfo);
    const BOOL ok = write_minidump(GetCurrentProcess(), GetCurrentProcessId(), file, type, request ? &exception : NULL, &streams, NULL);
    const DWORD error = ok ? 0 : GetLastError();
    CloseHandle(file);
    if (ok) {
        snprintf(dump_line, sizeof(dump_line), "Minidump: %s (next to this log)\n", file_name(dump_path));
    } else {
        snprintf(dump_line, sizeof(dump_line), "Minidump: %s failed, error 0x%08lx\n", file_name(dump_path), error);
        DeleteFileA(dump_path);
    }
    say(dump_line);
    return ok ? 1 : 0;
}

static DWORD WINAPI dump_main(LPVOID unused) {
    (void)unused;
    for (;;) {
        WaitForSingleObject(request_event, INFINITE);
        InterlockedExchange(&written, write_dump());
        SetEvent(done_event);
    }
}

int cfb_crash_dump_install(void) {
    if (dump_thread) return 1;
    const HMODULE dbghelp = LoadLibraryExW(L"dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    write_minidump = dbghelp ? (WriteDump)(void *)GetProcAddress(dbghelp, "MiniDumpWriteDump") : NULL;
    request_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    done_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (write_minidump && request_event && done_event)
        dump_thread = CreateThread(NULL, 256 * 1024, dump_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    return dump_thread != NULL;
}

int cfb_crash_dump_write(EXCEPTION_POINTERS *info, unsigned long thread) {
    if (!dump_thread || !info) {
        say("Minidump: not written (no crash thread)\n");
        return 0;
    }
    if (InterlockedCompareExchange(&busy, 1, 0)) return 0;
    request = info;
    request_thread = thread;
    InterlockedExchange(&written, 0);
    ResetEvent(done_event);
    SetEvent(request_event);
    if (WaitForSingleObject(done_event, DUMP_TIMEOUT_MS) != WAIT_OBJECT_0) {
        say("Minidump: not finished in 60 s; the process ends without waiting\n");
        return 0;
    }
    InterlockedExchange(&busy, 0);
    return written != 0;
}
#else
#include <cpuid.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "runtime_log.h"

enum {
    DUMP_BUFFER_BYTES = 6 << 20,
    MAPS_MAX_BYTES = 1 << 20,
    STACK_MAX_BYTES = 256 << 10,
    MODULES_MAX = 384,
    STREAMS = 8,
    CONTEXT_BYTES = 1232,
    THREAD_BYTES = 48,
    MODULE_BYTES = 108,
    EXCEPTION_STREAM_BYTES = 168,
    SYSTEM_INFO_BYTES = 56,
};
/* Stream types: minidumpapiset.h, and Breakpad's MD_LINUX_MAPS for the Linux address-space layout. */
enum { THREAD_LIST = 3, MODULE_LIST = 4, MEMORY_LIST = 5, EXCEPTION = 6, SYSTEM_INFO = 7, COMMENT_A = 10,
       LINUX_MAPS = 0x47670009 };

static uint8_t *dump_buffer;
static char maps_text[MAPS_MAX_BYTES];
static char os_text[400];
static uint32_t os_major, os_minor, os_build, cpu_vendor[3], cpu_version, cpu_features, cpu_amd_features;
static uint8_t cpu_count;
static uint16_t cpu_family, cpu_revision;
static atomic_int dump_busy;
static char signal_dump_path[4300], signal_comment[1100], signal_line[4400];

static void say(const char *text) {
    size_t length = strlen(text);
    while (length) {
        const ssize_t n = write(2, text, length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        text += n;
        length -= (size_t)n;
    }
}

static void put16(uint8_t *at, uint16_t v) { memcpy(at, &v, 2); }
static void put32(uint8_t *at, uint32_t v) { memcpy(at, &v, 4); }
static void put64(uint8_t *at, uint64_t v) { memcpy(at, &v, 8); }

static uint32_t parse_number(const char **text) {
    uint32_t value = 0;
    while (**text >= '0' && **text <= '9') value = value * 10 + (uint32_t)(*(*text)++ - '0');
    return value;
}

int cfb_crash_dump_install(void) {
    if (dump_buffer) return 1;
    void *buffer = mmap(NULL, DUMP_BUFFER_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buffer == MAP_FAILED) return 0;
    struct utsname host;
    if (!uname(&host)) {
        snprintf(os_text, sizeof(os_text), "%s %s %s %s", host.sysname, host.release, host.version, host.machine);
        const char *release = host.release;
        os_major = parse_number(&release);
        if (*release == '.') ++release;
        os_minor = parse_number(&release);
        if (*release == '.') ++release;
        os_build = parse_number(&release);
    }
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (__get_cpuid(0, &a, &b, &c, &d)) {
        cpu_vendor[0] = b;
        cpu_vendor[1] = d;
        cpu_vendor[2] = c;
    }
    if (__get_cpuid(1, &a, &b, &c, &d)) {
        cpu_version = a;
        cpu_features = d;
        cpu_family = (uint16_t)(((a >> 8) & 0xF) + (((a >> 8) & 0xF) == 0xF ? (a >> 20) & 0xFF : 0));
        cpu_revision = (uint16_t)((((a >> 4) & 0xF) | (((a >> 16) & 0xF) << 4)) << 8 | (a & 0xF));
    }
    if (__get_cpuid(0x80000001u, &a, &b, &c, &d)) cpu_amd_features = c;
    const long processors = sysconf(_SC_NPROCESSORS_ONLN);
    cpu_count = (uint8_t)(processors > 255 ? 255 : processors > 0 ? processors : 1);
    dump_buffer = buffer;
    return 1;
}

static size_t read_maps(void) {
    const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    size_t used = 0;
    if (fd < 0) return 0;
    while (used < sizeof(maps_text) - 1) {
        const ssize_t n = read(fd, maps_text + used, sizeof(maps_text) - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    /* A cut line would name a wrong module: drop it. */
    while (used && maps_text[used - 1] != '\n') --used;
    maps_text[used] = 0;
    return used;
}

typedef struct {
    uint64_t start, end, offset;
    const char *path;
    size_t path_length;
} MapLine;

static uint64_t parse_hex(const char **text) {
    uint64_t value = 0;
    for (;; ++*text) {
        const char ch = **text;
        if (ch >= '0' && ch <= '9') value = value * 16 + (uint64_t)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') value = value * 16 + (uint64_t)(ch - 'a' + 10);
        else return value;
    }
}

/* One line of /proc/self/maps; *at moves past it. 0 at the end. */
static int next_map(const char **at, MapLine *line) {
    const char *p = *at;
    if (!*p) return 0;
    const char *end = p;
    while (*end && *end != '\n') ++end;
    line->start = parse_hex(&p);
    if (*p == '-') ++p;
    line->end = parse_hex(&p);
    for (int field = 0; field < 2 && p < end; ++field) {
        while (p < end && *p != ' ') ++p;
        while (p < end && *p == ' ') ++p;
    }
    line->offset = parse_hex(&p);
    /* The spaces after the offset, then dev and inode. */
    for (int field = 0; field < 3 && p < end; ++field) {
        while (p < end && *p != ' ') ++p;
        while (p < end && *p == ' ') ++p;
    }
    line->path = p;
    line->path_length = (size_t)(end - p);
    *at = *end ? end + 1 : end;
    return 1;
}

/* A MINIDUMP_STRING: byte length, then UTF-16 with a terminating zero. UTF-8 outside the BMP becomes '?'. */
static size_t put_string(uint8_t *out, const char *text, size_t length) {
    size_t units = 0;
    uint8_t *chars = out + 4;
    for (size_t i = 0; i < length;) {
        const unsigned char ch = (unsigned char)text[i];
        uint32_t code = '?';
        size_t take = 1;
        if (ch < 0x80) code = ch;
        else if ((ch & 0xE0) == 0xC0 && i + 1 < length) code = (ch & 0x1Fu) << 6 | (text[i + 1] & 0x3Fu), take = 2;
        else if ((ch & 0xF0) == 0xE0 && i + 2 < length)
            code = (ch & 0x0Fu) << 12 | (text[i + 1] & 0x3Fu) << 6 | (text[i + 2] & 0x3Fu), take = 3;
        else if ((ch & 0xF8) == 0xF0) take = 4;
        put16(chars + units * 2, (uint16_t)code);
        ++units;
        i += take;
    }
    put16(chars + units * 2, 0);
    put32(out, (uint32_t)(units * 2));
    return 4 + units * 2 + 2;
}

static size_t align8(size_t at) { return (at + 7) & ~(size_t)7; }

/* The AMD64 CONTEXT (winnt.h) of a Linux ucontext: control, integer, segment and floating-point state. */
static void put_context(uint8_t *out, const ucontext_t *uc) {
    static const int order[16] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
                                  REG_R8,  REG_R9,  REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
    memset(out, 0, CONTEXT_BYTES);
    put32(out + 0x30, 0x10000Fu);
    const uint64_t segments = (uint64_t)uc->uc_mcontext.gregs[REG_CSGSFS];
    put16(out + 0x38, (uint16_t)segments);
    put16(out + 0x40, (uint16_t)(segments >> 16));
    put16(out + 0x3E, (uint16_t)(segments >> 32));
    put16(out + 0x42, (uint16_t)(segments >> 48));
    put32(out + 0x44, (uint32_t)uc->uc_mcontext.gregs[REG_EFL]);
    for (int i = 0; i < 16; ++i) put64(out + 0x78 + i * 8, (uint64_t)uc->uc_mcontext.gregs[order[i]]);
    put64(out + 0xF8, (uint64_t)uc->uc_mcontext.gregs[REG_RIP]);
    if (uc->uc_mcontext.fpregs) {
        /* The kernel's fpstate starts with the FXSAVE area, which is CONTEXT.FltSave. */
        memcpy(out + 0x100, uc->uc_mcontext.fpregs, 512);
        put32(out + 0x34, uc->uc_mcontext.fpregs->mxcsr);
    }
}

static size_t read_memory(uint8_t *out, uint64_t address, size_t size) {
    size_t got = 0;
    while (got < size) {
        const size_t chunk = size - got < 4096 ? size - got : 4096;
        struct iovec local = {out + got, chunk}, remote = {(void *)(uintptr_t)(address + got), chunk};
        if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != (ssize_t)chunk) break;
        got += chunk;
    }
    return got;
}

/* Lays the whole dump out in dump_buffer; returns its size, 0 when it does not fit. */
static size_t build_dump(const ucontext_t *uc, int signal, int code, const void *address, unsigned long thread,
                         const char *comment) {
    uint8_t *const out = dump_buffer;
    const size_t limit = DUMP_BUFFER_BYTES;
    const size_t maps_length = read_maps();
    memset(out, 0, 32 + STREAMS * 12);
    size_t at = 32 + STREAMS * 12;
    uint8_t *directory = out + 32;
    unsigned streams = 0;
#define STREAM(type, offset, size)                                                                                     \
    do {                                                                                                               \
        put32(directory + streams * 12, (type));                                                                       \
        put32(directory + streams * 12 + 4, (uint32_t)(size));                                                         \
        put32(directory + streams * 12 + 8, (uint32_t)(offset));                                                       \
        ++streams;                                                                                                     \
    } while (0)

    const size_t context = at;
    put_context(out + context, uc);
    at += CONTEXT_BYTES;

    const uint64_t rsp = (uint64_t)uc->uc_mcontext.gregs[REG_RSP];
    uint64_t stack_start = (rsp - 128) & ~(uint64_t)15, stack_end = stack_start;
    for (const char *p = maps_text; *p;) {
        MapLine line;
        if (!next_map(&p, &line)) break;
        if (rsp >= line.start && rsp < line.end) {
            if (stack_start < line.start) stack_start = line.start;
            stack_end = line.end;
            break;
        }
    }
    if (stack_end - stack_start > STACK_MAX_BYTES) stack_end = stack_start + STACK_MAX_BYTES;
    const size_t stack = at;
    const size_t stack_size = stack_end > stack_start ? read_memory(out + stack, stack_start, stack_end - stack_start) : 0;
    at = align8(at + stack_size);

    const size_t threads = at;
    put32(out + at, 1);
    uint8_t *t = out + at + 4;
    memset(t, 0, THREAD_BYTES);
    put32(t, (uint32_t)thread);
    put64(t + 24, stack_start);
    put32(t + 32, (uint32_t)stack_size);
    put32(t + 36, (uint32_t)stack);
    put32(t + 40, CONTEXT_BYTES);
    put32(t + 44, (uint32_t)context);
    at += 4 + THREAD_BYTES;
    STREAM(THREAD_LIST, threads, 4 + THREAD_BYTES);

    const size_t memory = at;
    put32(out + at, 1);
    put64(out + at + 4, stack_start);
    put32(out + at + 12, (uint32_t)stack_size);
    put32(out + at + 16, (uint32_t)stack);
    at = align8(at + 20);
    STREAM(MEMORY_LIST, memory, 20);

    const size_t exception = at;
    memset(out + at, 0, EXCEPTION_STREAM_BYTES);
    put32(out + at, (uint32_t)thread);
    put32(out + at + 8, (uint32_t)signal);
    put32(out + at + 12, (uint32_t)code);
    put64(out + at + 24, (uint64_t)(uintptr_t)address);
    put32(out + at + 160, CONTEXT_BYTES);
    put32(out + at + 164, (uint32_t)context);
    at += EXCEPTION_STREAM_BYTES;
    STREAM(EXCEPTION, exception, EXCEPTION_STREAM_BYTES);

    const size_t os = align8(at);
    at = os + put_string(out + os, os_text, strlen(os_text));
    const size_t system = align8(at);
    uint8_t *s = out + system;
    memset(s, 0, SYSTEM_INFO_BYTES);
    put16(s, 9);
    put16(s + 2, cpu_family);
    put16(s + 4, cpu_revision);
    s[6] = cpu_count;
    put32(s + 8, os_major);
    put32(s + 12, os_minor);
    put32(s + 16, os_build);
    put32(s + 20, 0x8201u);
    put32(s + 24, (uint32_t)os);
    memcpy(s + 32, cpu_vendor, 12);
    put32(s + 44, cpu_version);
    put32(s + 48, cpu_features);
    put32(s + 52, cpu_amd_features);
    at = system + SYSTEM_INFO_BYTES;
    STREAM(SYSTEM_INFO, system, SYSTEM_INFO_BYTES);

    /* Modules: each file mapped from offset 0 starts one; its later mappings of the same file extend it. */
    const size_t modules = align8(at);
    uint8_t *const module_table = out + modules + 4;
    memset(module_table, 0, (size_t)MODULES_MAX * MODULE_BYTES);
    at = modules + 4 + (size_t)MODULES_MAX * MODULE_BYTES;
    uint32_t module_count = 0;
    const char *last_path = NULL;
    size_t last_length = 0;
    for (const char *p = maps_text; *p;) {
        MapLine line;
        if (!next_map(&p, &line)) break;
        if (!line.path_length || line.path[0] != '/') continue;
        uint8_t *last = module_count ? module_table + (module_count - 1) * MODULE_BYTES : NULL;
        if (line.offset) {
            uint64_t base = 0;
            if (last) memcpy(&base, last, 8);
            if (last && line.path_length == last_length && !memcmp(line.path, last_path, last_length) && line.start >= base)
                put32(last + 8, (uint32_t)(line.end - base));
            continue;
        }
        at = align8(at);
        if (module_count >= MODULES_MAX || at + 4 + line.path_length * 2 + 2 > limit - MAPS_MAX_BYTES - 4096) continue;
        uint8_t *m = module_table + module_count * MODULE_BYTES;
        put64(m, line.start);
        put32(m + 8, (uint32_t)(line.end - line.start));
        put32(m + 20, (uint32_t)at);
        at += put_string(out + at, line.path, line.path_length);
        last_path = line.path;
        last_length = line.path_length;
        ++module_count;
    }
    put32(out + modules, module_count);
    STREAM(MODULE_LIST, modules, 4 + (size_t)module_count * MODULE_BYTES);

    const size_t comment_at = at;
    const size_t comment_size = strlen(comment) + 1;
    memcpy(out + at, comment, comment_size);
    at += comment_size;
    STREAM(COMMENT_A, comment_at, comment_size);

    if (at + maps_length > limit) return 0;
    const size_t maps = at;
    memcpy(out + at, maps_text, maps_length);
    at += maps_length;
    STREAM(LINUX_MAPS, maps, maps_length);
#undef STREAM

    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    put32(out, 0x504D444Du);
    put32(out + 4, 0xA793u);
    put32(out + 8, streams);
    put32(out + 12, 32);
    put32(out + 20, (uint32_t)now.tv_sec);
    return at;
}

static int write_file(int fd, const uint8_t *data, size_t size) {
    while (size) {
        const ssize_t n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data += n;
        size -= (size_t)n;
    }
    return 1;
}

int cfb_crash_dump_write_file(const char *path, const void *ucontext, int signal, int code, const void *address,
                              unsigned long thread, const char *log_name) {
    if (!dump_buffer || !path || !ucontext || !log_name) return 0;
    char comment[1100];
    if (!cfb_crash_dump_comment(comment, sizeof(comment), (unsigned long)getpid(), (unsigned long)signal, thread, log_name))
        return 0;
    const size_t size = build_dump(ucontext, signal, code, address, thread, comment);
    const int fd = size ? open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644) : -1;
    if (fd < 0) return 0;
    const int ok = write_file(fd, dump_buffer, size) && fsync(fd) == 0;
    close(fd);
    if (!ok) unlink(path);
    return ok;
}

int cfb_crash_dump_write_fault(const void *ucontext, int signal, int code, const void *address, unsigned long thread) {
    const char *log_path = runtime_log_session_path();
    if (!dump_buffer || !log_path[0] || !ucontext) {
        say("Minidump: not written (no dump buffer or no session log)\n");
        return 0;
    }
    if (atomic_exchange(&dump_busy, 1)) return 0;
    if (!cfb_crash_dump_comment(signal_comment, sizeof(signal_comment), (unsigned long)getpid(), (unsigned long)signal,
                                thread, log_path)) {
        say("Minidump: not written (the comment does not fit)\n");
        return 0;
    }
    const size_t size = build_dump(ucontext, signal, code, address, thread, signal_comment);
    if (!size) {
        say("Minidump: not written (larger than its buffer)\n");
        return 0;
    }
    int fd = -1;
    for (int attempt = 1; attempt < CFB_CRASH_DUMP_ATTEMPTS && fd < 0; ++attempt) {
        if (!cfb_crash_dump_path(signal_dump_path, sizeof(signal_dump_path), log_path, attempt)) break;
        fd = open(signal_dump_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) {
        say("Minidump: not written (the file could not be created)\n");
        return 0;
    }
    const int ok = write_file(fd, dump_buffer, size) && fsync(fd) == 0;
    close(fd);
    if (ok) {
        snprintf(signal_line, sizeof(signal_line), "Minidump: %s (next to this log)\n", file_name(signal_dump_path));
    } else {
        snprintf(signal_line, sizeof(signal_line), "Minidump: %s failed, error %d\n", file_name(signal_dump_path), errno);
        unlink(signal_dump_path);
    }
    say(signal_line);
    return ok;
}
#endif
