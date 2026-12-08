#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include "runtime_log.h"

static int read_all(const char *path, char *out, size_t size) {
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD read = 0;
    const int ok = ReadFile(file, out, (DWORD)(size - 1), &read, NULL) && read < size;
    CloseHandle(file);
    if (!ok) return 0;
    out[read] = 0;
    return 1;
}

int main(void) {
    char temp[MAX_PATH], dir[MAX_PATH], log[4200], text[8192];
    DWORD length = GetTempPathA(sizeof(temp), temp);
    if (!length || length >= sizeof(temp)) return 1;
    snprintf(dir, sizeof(dir), "%scfb_log_tests_%lu", temp, GetCurrentProcessId());
    CreateDirectoryA(dir, NULL);

    fflush(NULL);
    _close(0);
    _close(1);
    _close(2);
    if (!runtime_log_start(dir, NULL, log, sizeof(log))) return 2;
    if (_fileno(stdin) < 0 || _fileno(stdout) < 0 || _fileno(stderr) < 0) return 3;

    printf("stdout line\n");
    fprintf(stderr, "stderr line\n");
    _write(1, "raw stdout\n", 11);
    _write(2, "raw stderr\n", 11);
    runtime_log_write_direct("direct line\n");
    fflush(NULL);
    runtime_log_flush();

    if (!read_all(log, text, sizeof(text))) return 4;
    if (!strstr(text, "stdout line") || !strstr(text, "stderr line") ||
        !strstr(text, "raw stdout") || !strstr(text, "raw stderr") ||
        !strstr(text, "direct line")) return 5;

    fclose(stdout);
    fclose(stderr);
    DeleteFileA(log);
    RemoveDirectoryA(dir);
    return 0;
}
#else
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "runtime_log.h"

static int read_all(const char *path, char *out, size_t size) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    size_t used = 0;
    for (ssize_t n; used + 1 < size && (n = read(fd, out + used, size - 1 - used)) > 0;) used += (size_t)n;
    close(fd);
    out[used] = 0;
    return 1;
}

static int make_file(const char *dir, const char *name) {
    char path[4200];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static void remove_file(const char *dir, const char *name) {
    char path[4200];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    unlink(path);
}

/* The same output paths as on Windows: stdio, raw writes on 1 and 2 and the direct writer all land in the log, also when
 * the process started with 0, 1 and 2 closed; the run number follows the dumps as well as the logs. */
int main(void) {
    char dir[4096], log[4200], text[8192];
    const char *temp = getenv("TMPDIR");
    snprintf(dir, sizeof(dir), "%s/cfb_log_tests_XXXXXX", temp && *temp == '/' ? temp : "/tmp");
    if (!mkdtemp(dir)) return 1;
    if (!make_file(dir, "catherine_full_body_041.dmp") || !make_file(dir, "catherine_full_body_044_2.dmp")) return 1;

    fflush(NULL);
    close(0);
    close(1);
    close(2);
    if (!runtime_log_start(dir, NULL, log, sizeof(log))) return 2;
    if (fcntl(0, F_GETFD) < 0 || fcntl(1, F_GETFD) < 0 || fcntl(2, F_GETFD) < 0) return 3;
    if (strcmp(strrchr(log, '/') + 1, "catherine_full_body_045.log") || strcmp(runtime_log_session_path(), log)) return 6;

    printf("stdout line\n");
    fprintf(stderr, "stderr line\n");
    if (write(1, "raw stdout\n", 11) != 11 || write(2, "raw stderr\n", 11) != 11) return 4;
    runtime_log_write_direct("direct line\n");
    runtime_log_flush();

    if (!read_all(log, text, sizeof(text))) return 4;
    if (!strstr(text, "stdout line") || !strstr(text, "stderr line") ||
        !strstr(text, "raw stdout") || !strstr(text, "raw stderr") ||
        !strstr(text, "direct line")) return 5;

    /* Released: later output no longer reaches the log. */
    runtime_log_release();
    printf("after release\n");
    if (!read_all(log, text, sizeof(text)) || strstr(text, "after release")) return 7;

    remove_file(dir, "catherine_full_body_041.dmp");
    remove_file(dir, "catherine_full_body_044_2.dmp");
    unlink(log);
    return rmdir(dir) ? 8 : 0;
}
#endif
