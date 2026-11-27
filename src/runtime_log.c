#include "runtime_log.h"
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>

static HANDLE echo_source, echo_target;
static volatile LONG64 echoed;

static void make_directories(const char *dir) {
    char path[4096];
    snprintf(path, sizeof(path), "%s", dir);
    for (char *p = path; *p; ++p) {
        if ((*p == '\\' || *p == '/') && p > path && p[-1] != ':') {
            char separator = *p;
            *p = 0;
            CreateDirectoryA(path, NULL);
            *p = separator;
        }
    }
    CreateDirectoryA(path, NULL);
}

/* The run number of catherine_full_body_N.log, catherine_full_body_N.dmp or catherine_full_body_N_K.dmp. */
static int session_file_number(const char *name, unsigned *number) {
    unsigned attempt = 0;
    int used = 0, tail = 0;
    if (sscanf(name, "catherine_full_body_%u%n", number, &used) != 1 || used <= 0) return 0;
    const char *rest = name + used;
    if (!strcmp(rest, ".log") || !strcmp(rest, ".dmp")) return 1;
    return sscanf(rest, "_%u.dmp%n", &attempt, &tail) == 1 && tail > 0 && !rest[tail];
}

/* The highest run number in dir; with keep_after set, also removes the logs and dumps numbered keep_after or lower. */
static unsigned scan_logs(const char *dir, unsigned keep_after) {
    char pattern[4200];
    snprintf(pattern, sizeof(pattern), "%s\\catherine_full_body_*", dir);
    WIN32_FIND_DATAA found;
    HANDLE find = FindFirstFileA(pattern, &found);
    unsigned last = 0;
    if (find == INVALID_HANDLE_VALUE) return 0;
    do {
        unsigned number = 0;
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !session_file_number(found.cFileName, &number)) continue;
        if (number > last) last = number;
        if (keep_after && number <= keep_after) {
            char old[4200];
            snprintf(old, sizeof(old), "%s\\%s", dir, found.cFileName);
            DeleteFileA(old);
        }
    } while (FindNextFileA(find, &found));
    FindClose(find);
    return last;
}

int runtime_log_create(const char *dir, const char *file, char *path, size_t size, void **handle) {
    if (file) {
        if (snprintf(path, size, "%s", file) >= (int)size) return 0;
        char *separator = strrchr(path, '\\');
        if (strrchr(path, '/') > separator) separator = strrchr(path, '/');
        if (separator) {
            char folder = *separator;
            *separator = 0;
            make_directories(path);
            *separator = folder;
        }
        *handle = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        return *handle != INVALID_HANDLE_VALUE;
    }
    make_directories(dir);
    for (unsigned number = scan_logs(dir, 0) + 1, tries = 0; tries < 1000; ++number, ++tries) {
        if (snprintf(path, size, "%s\\catherine_full_body_%03u.log", dir, number) >= (int)size) return 0;
        *handle = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (*handle != INVALID_HANDLE_VALUE) {
            if (number > RUNTIME_LOG_KEPT_RUNS) scan_logs(dir, number - RUNTIME_LOG_KEPT_RUNS);
            return 1;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) return 0;
    }
    return 0;
}

static DWORD WINAPI echo_log(LPVOID unused) {
    (void)unused;
    char buffer[4096];
    for (;;) {
        DWORD read = 0, written = 0;
        if (ReadFile(echo_source, buffer, sizeof(buffer), &read, NULL) && read) {
            WriteFile(echo_target, buffer, read, &written, NULL);
            InterlockedAdd64(&echoed, read);
        } else {
            Sleep(5);
        }
    }
}

static int redirect_to_log(HANDLE log, const char *path, LONGLONG already_written) {
    runtime_log_set_session_path(path);
    HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE), original = NULL;
    /* _dup2 below closes the handle that fd 1 owns now. */
    if (console && console != INVALID_HANDLE_VALUE)
        DuplicateHandle(GetCurrentProcess(), console, GetCurrentProcess(), &original, 0, FALSE, DUPLICATE_SAME_ACCESS);
    int fd = _open_osfhandle((intptr_t)log, _O_WRONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(log);
        return 0;
    }
    fflush(NULL);
    _dup2(fd, 1);
    _dup2(fd, 2);
    _close(fd);
    HANDLE reader = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (already_written > 0 && reader != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER start;
        start.QuadPart = already_written;
        SetFilePointerEx(reader, start, NULL, FILE_BEGIN);
        InterlockedExchange64(&echoed, already_written);
    }
    if (original && reader != INVALID_HANDLE_VALUE) {
        echo_source = reader;
        echo_target = original;
        HANDLE thread = CreateThread(NULL, 0, echo_log, NULL, 0, NULL);
        if (thread) CloseHandle(thread);
        else echo_source = NULL;
    }
    return 1;
}

int runtime_log_start(const char *dir, const char *file, char *path, size_t size) {
    void *log;
    if (!runtime_log_create(dir, file, path, size, &log)) return 0;
    return redirect_to_log((HANDLE)log, path, 0);
}

int runtime_log_continue(const char *file, char *path, size_t size) {
    if (!file || snprintf(path, size, "%s", file) >= (int)size) return 0;
    const HANDLE log = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (log == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER existing = {0};
    GetFileSizeEx(log, &existing);
    return redirect_to_log(log, path, existing.QuadPart);
}

void runtime_log_release(void) {
    fflush(NULL);
    for (int fd = 1; fd <= 2; ++fd) {
        const int nul = _open("NUL", _O_WRONLY | _O_BINARY);
        if (nul < 0) break;
        if (nul != fd) {
            _dup2(nul, fd);
            _close(nul);
        }
    }
}

void runtime_log_flush(void) {
    LARGE_INTEGER size;
    fflush(NULL);
    if (!echo_source || !GetFileSizeEx(echo_source, &size)) return;
    for (int wait = 0; wait < 200 && InterlockedCompareExchange64(&echoed, 0, 0) < size.QuadPart; ++wait) Sleep(5);
}
