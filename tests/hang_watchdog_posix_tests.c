/* The POSIX hang watchdog against synthetic freezes: a window thread that stops answering, an engine that stops
 * finishing frames and a presenter that stops. SDL's event queue is real and headless; focus and the minimized state
 * are stood in for. About a minute; files only in a temporary folder. */
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static atomic_int fake_foreground = 1, fake_minimized;
static SDL_Window *const fake_window = (SDL_Window *)&fake_foreground; /* never dereferenced */
static SDL_Window **test_windows(int *count) {
    SDL_Window **list = SDL_malloc(2 * sizeof(*list));
    if (list) {
        list[0] = fake_window;
        list[1] = NULL;
    }
    *count = list ? 1 : 0;
    return list;
}
static SDL_Window *test_focus(void) {
    return atomic_load(&fake_foreground) && !atomic_load(&fake_minimized) ? fake_window : NULL;
}
static SDL_WindowFlags test_flags(SDL_Window *window) {
    (void)window;
    return atomic_load(&fake_minimized) ? SDL_WINDOW_MINIMIZED : 0;
}
#define SDL_GetWindows test_windows
#define SDL_GetKeyboardFocus test_focus
#define SDL_GetWindowFlags test_flags
#include "../src/hang_watchdog.c"

static int checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

static atomic_int marks, preserved;
void runtime_log_mark_crash(void) { atomic_fetch_add(&marks, 1); }

static atomic_ullong presented = 1, engine = 1, vblank = 1;
static int pumping = 1, presenting = 1, engine_running = 1;
static uint64_t read_presented(void) { return atomic_load(&presented); }
static int read_engine(uint64_t *out) {
    *out = atomic_load(&engine);
    return 1;
}
static uint64_t read_vblank(void) { return atomic_load(&vblank); }
static size_t engine_text(char *out, size_t size) { return (size_t)snprintf(out, size, "synthetic engine state\n"); }
static size_t guest_text(char *out, size_t size) { return (size_t)snprintf(out, size, "synthetic guest state\n"); }
static void preserve(void) { atomic_fetch_add(&preserved, 1); }

/* A thread the watchdog must walk and leave running; its code stands for guest code. */
static atomic_int stop_worker, errno_changed;
static atomic_ullong beats;
__attribute__((noinline)) static void spin(void) {
    volatile int *error = &errno;
    *error = 1234;
    while (!atomic_load_explicit(&stop_worker, memory_order_relaxed)) {
        if (*error != 1234) atomic_store(&errno_changed, 1);
        atomic_fetch_add_explicit(&beats, 1, memory_order_relaxed);
    }
}
static void *worker(void *unused) {
    (void)unused;
    pthread_setname_np(pthread_self(), "cfb:test_guest");
    spin();
    return NULL;
}
static int guest_location_of(uintptr_t address, uint64_t *offset, int *moved) {
    const uintptr_t start = (uintptr_t)spin;
    if (address < start || address >= start + 256) return 0;
    *offset = address - start;
    *moved = 0;
    return 1;
}

static char folder[] = "/tmp/cfb-hang-tests-XXXXXX";
static char logs[64], stderr_path[64], report_text[HANG_REPORT_MAX_BYTES + 4096];

static void step(void) {
    if (pumping) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
        }
    }
    if (presenting) atomic_fetch_add(&presented, 1);
    if (engine_running) atomic_fetch_add(&engine, 1);
    atomic_fetch_add(&vblank, 1);
    usleep(10000);
}
static void run_for(uint64_t ms) {
    for (const uint64_t end = now_ms() + ms; now_ms() < end;) step();
}
static size_t read_file(const char *path, char *out, size_t size) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        out[0] = 0;
        return 0;
    }
    const size_t length = fread(out, 1, size - 1, file);
    fclose(file);
    out[length] = 0;
    return length;
}
static void report_path(unsigned number, char *out, size_t size) {
    snprintf(out, size, "%s/hang_%03u.txt", logs, number);
}
static int report_exists(unsigned number) {
    char path[96];
    report_path(number, path, sizeof(path));
    return access(path, F_OK) == 0;
}
/* Runs until report `number` ends with its closing rule, or the time is up. */
static int wait_for_report(unsigned number, uint64_t timeout_ms) {
    static const char end_rule[] = "\n" CRASH_REPORT_RULE;
    char path[96];
    report_path(number, path, sizeof(path));
    for (const uint64_t end = now_ms() + timeout_ms; now_ms() < end;) {
        const size_t length = read_file(path, report_text, sizeof(report_text));
        if (length > sizeof(end_rule) && !strcmp(report_text + length - (sizeof(end_rule) - 1), end_rule) &&
            strstr(report_text, "\nThread "))
            return 1;
        step();
    }
    return 0;
}
static int logged(const char *wanted) {
    static char text_[65536];
    read_file(stderr_path, text_, sizeof(text_));
    return strstr(text_, wanted) != NULL;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!mkdtemp(folder) || !strncmp(folder, CFB_SOURCE_DIR, strlen(CFB_SOURCE_DIR))) {
        puts("BLOCKED: no isolated test folder");
        return 78;
    }
    snprintf(logs, sizeof(logs), "%s/logs", folder);
    snprintf(stderr_path, sizeof(stderr_path), "%s/stderr.txt", folder);
    const int captured = open(stderr_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    const int saved_stderr = dup(2);
    CHECK(captured >= 0 && saved_stderr >= 0 && dup2(captured, 2) == 2);
    CHECK(SDL_Init(SDL_INIT_EVENTS));
    pthread_setname_np(pthread_self(), "cfb:window");
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, worker, NULL));

    char session[96];
    snprintf(session, sizeof(session), "%s/session_007.log", logs);
    const HangWatchdogConfig settings = {NULL, logs, session, "9.8.7", "synthetic build", "synthetic os", now_ms(),
                                         read_presented, guest_location_of, read_engine, read_vblank, engine_text,
                                         guest_text, preserve};
    hang_watchdog_start(&settings);

    puts("healthy run: no report");
    run_for(7000);
    CHECK(!report_exists(1));

    puts("window thread stops answering");
    pumping = 0;
    uint64_t started = now_ms();
    CHECK(wait_for_report(1, 12000));
    CHECK(now_ms() - started >= 5000);
    CHECK(strstr(report_text, "Reason: the game window stopped answering for 5 s\n"));
    CHECK(strstr(report_text, "Product: Catherine: Full Body PC 9.8.7\n"));
    CHECK(strstr(report_text, "Game build: synthetic build\n") && strstr(report_text, "OS: synthetic os\n"));
    CHECK(strstr(report_text, "Session log: session_007.log\n") && !strstr(report_text, folder));
    CHECK(strstr(report_text, "VideoOut vblanks: ") && strstr(report_text, "synthetic engine state") &&
          strstr(report_text, "synthetic guest state"));
    CHECK(strstr(report_text, "\"cfb:window\" (game window)"));
    CHECK(strstr(report_text, "\"cfb:test_guest\"") && strstr(report_text, "guest offset 0x"));
    CHECK(!strstr(report_text, "cfb:hang_watch"));
    CHECK(atomic_load(&preserved) == 1 && atomic_load(&marks) == 1);
    run_for(3000);
    CHECK(!report_exists(2)); /* once per freeze */
    CHECK(logged("Hang diagnostic written: logs/hang_001.txt (the game window stopped answering for 5 s)\n"));
    pumping = 1;
    run_for(2000);

    puts("minimized engine freeze: no report");
    atomic_store(&fake_minimized, 1);
    engine_running = 0;
    run_for(7000);
    CHECK(!report_exists(2));

    puts("engine freeze in the background");
    atomic_store(&fake_minimized, 0);
    atomic_store(&fake_foreground, 0);
    CHECK(wait_for_report(2, 10000));
    CHECK(strstr(report_text, "Reason: the engine finished no frame for 5 s while the vblank kept running\n"));
    engine_running = 1;
    run_for(2500);
    CHECK(logged("Hang watch: the engine finished a frame again after "));

    puts("presentation stops: only in front");
    presenting = 0;
    run_for(3000);
    CHECK(!report_exists(3));
    atomic_store(&fake_foreground, 1);
    started = now_ms();
    CHECK(wait_for_report(3, 21000));
    CHECK(now_ms() - started >= 14000);
    CHECK(strstr(report_text, "Reason: the game presented no frame for 15 s\n"));

    puts("report limit");
    presenting = 1;
    pumping = 0;
    run_for(7500);
    CHECK(!report_exists(4));
    CHECK(atomic_load(&marks) == 3);

    const unsigned long long before = atomic_load(&beats);
    usleep(50000);
    CHECK(atomic_load(&beats) > before); /* every walked thread kept running */
    CHECK(!atomic_load(&errno_changed));
    atomic_store(&stop_worker, 1);
    pthread_join(thread, NULL);
    SDL_Quit();
    dup2(saved_stderr, 2);
    close(saved_stderr);
    close(captured);

    for (unsigned number = 1; number <= 4; ++number) {
        char path[96];
        report_path(number, path, sizeof(path));
        unlink(path);
    }
    unlink(stderr_path);
    CHECK(!rmdir(logs));
    CHECK(!rmdir(folder));
    printf("POSIX hang watchdog: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
