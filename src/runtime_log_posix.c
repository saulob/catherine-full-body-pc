/* POSIX implementation of runtime_log.h (Windows: runtime_log.c). stdout and stderr are the log file itself, so a crash
 * report written with write(2) reaches it even when the process ends at once; a thread echoes the file to the console. */
#define _GNU_SOURCE
#include "runtime_log.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int echo_source = -1, echo_target = -1;
static atomic_llong echoed;
static char direct_log_path[4200];

static int write_all(int fd, const char *data, size_t size) {
    while (size) {
        const ssize_t n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data += n;
        size -= (size_t)n;
    }
    return 1;
}

/* The folder for catherine_full_body_startup.log: the AppImage's (its own mount is read-only), else the executable's. */
static int startup_log_path(char *out, size_t size) {
    char folder[PATH_MAX];
    const char *appimage = getenv("APPIMAGE");
    if (appimage && *appimage) {
        snprintf(folder, sizeof(folder), "%s", appimage);
    } else {
        const ssize_t n = readlink("/proc/self/exe", folder, sizeof(folder) - 1);
        if (n <= 0) return 0;
        folder[n] = 0;
    }
    char *separator = strrchr(folder, '/');
    if (!separator) return 0;
    *separator = 0;
    return snprintf(out, size, "%s/catherine_full_body_startup.log", folder) < (int)size;
}

int runtime_log_write_direct(const char *text) {
    char fallback[4200];
    const char *path = direct_log_path[0] ? direct_log_path : NULL;
    if (!text) return 0;
    if (!path) {
        if (!startup_log_path(fallback, sizeof(fallback))) return 0;
        path = fallback;
    }
    const int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    const int ok = write_all(fd, text, strlen(text)) && fsync(fd) == 0;
    close(fd);
    return ok;
}

static void make_directories(const char *dir) {
    char path[4096];
    snprintf(path, sizeof(path), "%s", dir);
    for (char *p = path + 1; *p; ++p) {
        if (*p == '/') {
            *p = 0;
            mkdir(path, 0777);
            *p = '/';
        }
    }
    mkdir(path, 0777);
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
    DIR *d = opendir(dir);
    unsigned last = 0;
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d));) {
        unsigned number = 0;
        if (e->d_type == DT_DIR || !session_file_number(e->d_name, &number)) continue;
        if (number > last) last = number;
        if (keep_after && number <= keep_after) {
            char old[4200];
            snprintf(old, sizeof(old), "%s/%s", dir, e->d_name);
            struct stat info;
            if (!lstat(old, &info) && S_ISREG(info.st_mode)) unlink(old);
        }
    }
    closedir(d);
    return last;
}

int runtime_log_create(const char *dir, const char *file, char *path, size_t size, void **handle) {
    const int flags = O_WRONLY | O_CREAT | O_CLOEXEC;
    if (file) {
        if (snprintf(path, size, "%s", file) >= (int)size) return 0;
        char *separator = strrchr(path, '/');
        if (separator && separator > path) {
            *separator = 0;
            make_directories(path);
            *separator = '/';
        }
        const int fd = open(path, flags | O_TRUNC, 0644);
        if (fd < 0) return 0;
        *handle = (void *)(intptr_t)fd;
        return 1;
    }
    make_directories(dir);
    for (unsigned number = scan_logs(dir, 0) + 1, tries = 0; tries < 1000; ++number, ++tries) {
        if (snprintf(path, size, "%s/catherine_full_body_%03u.log", dir, number) >= (int)size) return 0;
        const int fd = open(path, flags | O_EXCL, 0644);
        if (fd >= 0) {
            if (number > RUNTIME_LOG_KEPT_RUNS) scan_logs(dir, number - RUNTIME_LOG_KEPT_RUNS);
            *handle = (void *)(intptr_t)fd;
            return 1;
        }
        if (errno != EEXIST) return 0;
    }
    return 0;
}

static void *echo_log(void *unused) {
    (void)unused;
    char buffer[4096];
    for (;;) {
        const ssize_t n = read(echo_source, buffer, sizeof(buffer));
        if (n > 0) {
            write_all(echo_target, buffer, (size_t)n);
            atomic_fetch_add(&echoed, n);
        } else if (n < 0 && errno != EINTR) {
            return NULL;
        } else {
            usleep(5000);
        }
    }
}

static int redirect_to_log(const char *path, int append, long long already_written) {
    runtime_log_set_session_path(path);
    snprintf(direct_log_path, sizeof(direct_log_path), "%s", path);
    echo_source = -1;
    const int console = isatty(1) || isatty(2) ? dup(isatty(1) ? 1 : 2) : -1;
    if (console >= 0) fcntl(console, F_SETFD, FD_CLOEXEC);
    fflush(NULL);
    const int log = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | (append ? 0 : O_TRUNC), 0644);
    if (log < 0) {
        if (console >= 0) close(console);
        return 0;
    }
    /* dup2 clears close-on-exec: programs the launcher starts inherit the log as their output, as on Windows. */
    const int redirected = dup2(log, 1) >= 0 && dup2(log, 2) >= 0;
    if (log != 1 && log != 2) close(log);
    if (!redirected) {
        if (console >= 0) close(console);
        return 0;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (fcntl(0, F_GETFD) < 0) {
        const int null = open("/dev/null", O_RDONLY);
        if (null > 0) {
            dup2(null, 0);
            close(null);
        }
    }
    const int reader = console >= 0 ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (reader >= 0) {
        if (already_written > 0) lseek(reader, (off_t)already_written, SEEK_SET);
        atomic_store(&echoed, already_written > 0 ? already_written : 0);
        echo_source = reader;
        echo_target = console;
        pthread_t thread;
        if (pthread_create(&thread, NULL, echo_log, NULL) == 0) {
            pthread_detach(thread);
        } else {
            close(reader);
            close(console);
            echo_source = echo_target = -1;
        }
    } else if (console >= 0) {
        close(console);
    }
    return 1;
}

int runtime_log_start(const char *dir, const char *file, char *path, size_t size) {
    void *created;
    if (!runtime_log_create(dir, file, path, size, &created)) return 0;
    close((int)(intptr_t)created);
    return redirect_to_log(path, 0, 0);
}

int runtime_log_continue(const char *file, char *path, size_t size) {
    if (!file || snprintf(path, size, "%s", file) >= (int)size) return 0;
    struct stat info;
    if (stat(path, &info) || !S_ISREG(info.st_mode)) return 0;
    return redirect_to_log(path, 1, (long long)info.st_size);
}

void runtime_log_release(void) {
    fflush(NULL);
    const int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null < 0) return;
    dup2(null, 1);
    dup2(null, 2);
    close(null);
}

void runtime_log_flush(void) {
    fflush(NULL);
    struct stat info;
    if (echo_source < 0 || fstat(echo_source, &info)) return;
    for (int wait = 0; wait < 200 && atomic_load(&echoed) < (long long)info.st_size; ++wait) usleep(5000);
}
