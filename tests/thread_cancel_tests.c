/* Focused tests of scePthreadCancel through the libkernel entry points the guest calls. Cancellation is deferred: the
 * request returns at once and the target leaves at its next cancellation point (sleep, join, condition, semaphore or
 * event flag wait) with PTHREAD_CANCELED, never in the middle of its own code. A deadlock fails the test after a
 * timeout. No game, no window. */
#include "runtime.h"
#include "runtime_log.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define EPERM_ERROR ((int32_t)0x80020001)
#define ESRCH_ERROR ((int32_t)0x80020003)
#define EBUSY_ERROR ((int32_t)0x80020010)
#define EINVAL_ERROR ((int32_t)0x80020016)
#define CANCELED ((void *)1)

/* runtime.c and runtime_log.c are not linked: nothing here resolves through their tables or writes the log file. */
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}
void runtime_report(void) {}
void runtime_log_flush(void) {}
void runtime_log_finalize(void) {}
void runtime_log_mark_clean_exit(void) {}

static atomic_int checks, failures;
#define CHECK(condition) do { atomic_fetch_add(&checks, 1); if (!(condition)) { atomic_fetch_add(&failures, 1); \
    printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

typedef void *(ABI *Entry)(void *);
static int32_t (ABI *thread_create)(void **, void **, Entry, void *, const char *);
static int32_t (ABI *thread_join)(void *, void **);
static int32_t (ABI *thread_cancel)(void *);
static int32_t (ABI *thread_detach)(void *);
static int32_t (ABI *attr_init)(void **);
static int32_t (ABI *attr_set_detach)(void **, int);
static void *(ABI *thread_self)(void);
static int32_t (ABI *kernel_usleep)(uint32_t);
static int32_t (ABI *key_create)(uint32_t *, void (ABI *)(void *));
static int32_t (ABI *key_set)(uint32_t, void *);
static int32_t (ABI *mutex_init)(void **, void **, const char *);
static int32_t (ABI *mutex_lock)(void **);
static int32_t (ABI *mutex_trylock)(void **);
static int32_t (ABI *mutex_unlock)(void **);
static int32_t (ABI *cond_init)(void **, void **, const char *);
static int32_t (ABI *cond_wait)(void **, void **);
static int32_t (ABI *cond_timedwait)(void **, void **, uint32_t);
static int32_t (ABI *sem_create)(uint32_t *, const char *, uint32_t, int32_t, int32_t, const void *);
static int32_t (ABI *sem_wait)(uint32_t, int32_t, uint32_t *);
static int32_t (ABI *sem_signal)(uint32_t, int32_t);
static int32_t (ABI *sem_poll)(uint32_t, int32_t);
static int32_t (ABI *ef_create)(void **, const char *, uint32_t, uint64_t, const void *);
static int32_t (ABI *ef_wait)(void *, uint64_t, uint32_t, uint64_t *, uint32_t *);
static int32_t (ABI *ef_set)(void *, uint64_t);
static int32_t (ABI *ef_poll)(void *, uint64_t, uint32_t, uint64_t *);

static void sleep_ms(unsigned ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    usleep(ms * 1000);
#endif
}
static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}
static int wait_until(atomic_int *value, int expected, unsigned ms) {
    for (unsigned waited = 0; atomic_load(value) < expected; waited += 2) {
        if (waited >= ms) return 0;
        sleep_ms(2);
    }
    return 1;
}
static void *start(Entry entry, void *argument, const char *name) {
    void *thread = NULL;
    CHECK(thread_create(&thread, NULL, entry, argument, name) == 0);
    return thread;
}
static void *joined(void *thread) {
    void *result = (void *)0xdead;
    CHECK(thread_join(thread, &result) == 0);
    return result;
}

/* ---- guest workers ---- */
static atomic_int stage, iterations, after_point, release_busy;
static void *ABI long_sleeper(void *argument) {
    atomic_store(&stage, 1);
    kernel_usleep(10 * 1000 * 1000);
    atomic_store(&after_point, 1);
    return argument;
}
/* The pattern a game uses before freeing what its worker reads: cancel, then join. */
static atomic_int buffer_open;
static int shared_buffer[64];
static void *ABI buffer_worker(void *argument) {
    for (;;) {
        if (!atomic_load(&buffer_open)) atomic_store(&after_point, 1); /* touched after the owner freed it */
        for (int i = 0; i < 64; ++i) shared_buffer[i] += 1;
        atomic_fetch_add(&iterations, 1);
        kernel_usleep(1000);
    }
    return argument;
}
static void *ABI busy_worker(void *argument) {
    atomic_store(&stage, 1);
    while (!atomic_load(&release_busy)) {}
    return argument;
}
static void *ABI self_canceller(void *argument) {
    atomic_store(&stage, thread_cancel(thread_self()) == 0 ? 2 : -1);
    atomic_store(&iterations, 1); /* guest code still runs until the next cancellation point */
    kernel_usleep(1000);
    atomic_store(&after_point, 1);
    return argument;
}
static void *busy_target;
static void *ABI joiner(void *argument) {
    atomic_store(&stage, 1);
    void *result = NULL;
    thread_join(busy_target, &result);
    atomic_store(&after_point, 1);
    return argument;
}
static void *guest_mutex, *guest_cond;
static uint32_t key;
static void *ABI condition_waiter(void *argument) {
    key_set(key, (void *)1);
    mutex_lock(&guest_mutex);
    atomic_store(&stage, 1);
    if (argument) cond_timedwait(&guest_cond, &guest_mutex, 10 * 1000 * 1000);
    else cond_wait(&guest_cond, &guest_mutex);
    atomic_store(&after_point, 1);
    mutex_unlock(&guest_mutex);
    return argument;
}
static uint32_t semaphore;
static void *ABI semaphore_waiter(void *argument) {
    key_set(key, (void *)1);
    atomic_store(&stage, 1);
    sem_wait(semaphore, 1, NULL);
    atomic_store(&after_point, 1);
    return argument;
}
static void *event_flag;
static void *ABI event_flag_waiter(void *argument) {
    key_set(key, (void *)1);
    atomic_store(&stage, 1);
    uint64_t bits = 0;
    ef_wait(event_flag, 1, 1, &bits, NULL);
    atomic_store(&after_point, 1);
    return argument;
}
static atomic_int destructor_runs;
static void ABI count_destructor(void *value) { if (value) atomic_fetch_add(&destructor_runs, 1); }
static void *ABI mutex_locker(void *argument) {
    atomic_store(&stage, 1);
    mutex_lock(&guest_mutex);
    mutex_unlock(&guest_mutex);
    return argument;
}
static void *ABI keyed_sleeper(void *argument) {
    key_set(key, argument);
    return long_sleeper(argument);
}
static void *ABI short_sleeper(void *argument) {
    kernel_usleep((uint32_t)(uintptr_t)argument * 1000);
    return argument;
}

static void reset(void) {
    atomic_store(&stage, 0);
    atomic_store(&iterations, 0);
    atomic_store(&after_point, 0);
    atomic_store(&release_busy, 0);
}

/* ---- tests ---- */
static void test_invalid_finished_and_host_handles(void) {
    int local = 0;
    CHECK(thread_cancel(NULL) == ESRCH_ERROR);
    CHECK(thread_cancel((void *)0x1) == ESRCH_ERROR);
    CHECK(thread_cancel(&local) == ESRCH_ERROR);
    CHECK(thread_cancel(thread_self()) == EPERM_ERROR); /* this host thread has no cancellation points */
    CHECK(kernel_usleep(1000) == 0);

    void *finished = start(short_sleeper, (void *)(uintptr_t)0, "cancel-finished");
    sleep_ms(100);
    CHECK(thread_cancel(finished) == ESRCH_ERROR);
    CHECK(joined(finished) == (void *)(uintptr_t)0);
    CHECK(thread_cancel(finished) == ESRCH_ERROR);
    CHECK(thread_join(finished, NULL) == EINVAL_ERROR);
}

/* The request returns at once and is acted on: the sleeper leaves its 10 s sleep within one slice, runs none of the
 * code after it, and its join reports PTHREAD_CANCELED. */
static void test_cancel_returns_at_once_and_takes_effect_at_sleep(void) {
    reset();
    void *thread = start(long_sleeper, (void *)7, "cancel-sleep");
    CHECK(wait_until(&stage, 1, 5000));
    const double started = now_ms();
    CHECK(thread_cancel(thread) == 0);
    CHECK(now_ms() - started < 200.0);
    CHECK(joined(thread) == CANCELED);
    CHECK(now_ms() - started < 1000.0);
    CHECK(atomic_load(&after_point) == 0);
}

/* The unsafe pattern of a timed-out cancel: once cancel and join return, the worker never touches the buffer again. */
static void test_no_access_after_cancel_and_join(void) {
    reset();
    atomic_store(&buffer_open, 1);
    void *thread = start(buffer_worker, NULL, "cancel-buffer");
    CHECK(wait_until(&iterations, 5, 5000));
    CHECK(thread_cancel(thread) == 0);
    CHECK(joined(thread) == CANCELED);
    const int seen = atomic_load(&iterations);
    atomic_store(&buffer_open, 0);
    memset(shared_buffer, 0, sizeof(shared_buffer));
    sleep_ms(100);
    CHECK(atomic_load(&iterations) == seen);
    CHECK(atomic_load(&after_point) == 0);
    int untouched = 1;
    for (int i = 0; i < 64; ++i) untouched = untouched && shared_buffer[i] == 0;
    CHECK(untouched);
}

/* Without a cancellation point the thread is never stopped: the request stays pending and a normal return keeps its
 * own result. */
static void test_no_cancellation_point_is_never_forced(void) {
    reset();
    void *thread = start(busy_worker, (void *)9, "cancel-busy");
    CHECK(wait_until(&stage, 1, 5000));
    CHECK(thread_cancel(thread) == 0);
    CHECK(thread_cancel(thread) == 0);
    sleep_ms(100);
    atomic_store(&release_busy, 1);
    CHECK(joined(thread) == (void *)9);
}

static void test_self_cancel(void) {
    reset();
    void *thread = start(self_canceller, (void *)3, "cancel-self");
    CHECK(joined(thread) == CANCELED);
    CHECK(atomic_load(&stage) == 2 && atomic_load(&iterations) == 1 && atomic_load(&after_point) == 0);
}

/* A cancelled join gives the target back: it stays joinable and is joined once. */
static void test_join_is_a_cancellation_point(void) {
    reset();
    busy_target = start(busy_worker, (void *)5, "cancel-join-target");
    CHECK(wait_until(&stage, 1, 5000));
    atomic_store(&stage, 0);
    void *thread = start(joiner, NULL, "cancel-joiner");
    CHECK(wait_until(&stage, 1, 5000));
    sleep_ms(50);
    CHECK(thread_cancel(thread) == 0);
    CHECK(joined(thread) == CANCELED);
    CHECK(atomic_load(&after_point) == 0);
    atomic_store(&release_busy, 1);
    CHECK(joined(busy_target) == (void *)5);
    CHECK(thread_join(busy_target, NULL) == EINVAL_ERROR);
}

static void test_condition_wait_is_a_cancellation_point(int timed) {
    reset();
    CHECK(mutex_init(&guest_mutex, NULL, "cancel") == 0 && cond_init(&guest_cond, NULL, "cancel") == 0);
    void *thread = start(condition_waiter, timed ? (void *)1 : NULL, "cancel-condition");
    CHECK(wait_until(&stage, 1, 5000));
    CHECK(mutex_lock(&guest_mutex) == 0); /* the waiter is inside the wait once its mutex is free */
    CHECK(mutex_unlock(&guest_mutex) == 0);
    const double started = now_ms();
    CHECK(thread_cancel(thread) == 0);
    CHECK(joined(thread) == CANCELED);
    CHECK(now_ms() - started < 1000.0);
    CHECK(atomic_load(&after_point) == 0);
    /* As on FreeBSD, the cancelled waiter took its mutex back before leaving. */
    CHECK(mutex_trylock(&guest_mutex) == EBUSY_ERROR);
}

static void test_semaphore_wait_is_a_cancellation_point(void) {
    reset();
    CHECK(sem_create(&semaphore, "cancel", 1, 0, 4, NULL) == 0);
    void *thread = start(semaphore_waiter, NULL, "cancel-semaphore");
    CHECK(wait_until(&stage, 1, 5000));
    sleep_ms(50);
    CHECK(thread_cancel(thread) == 0);
    CHECK(joined(thread) == CANCELED);
    CHECK(atomic_load(&after_point) == 0);
    /* The cancelled waiter left the queue and took nothing. */
    CHECK(sem_signal(semaphore, 1) == 0);
    CHECK(sem_poll(semaphore, 1) == 0);
}

static void test_event_flag_wait_is_a_cancellation_point(void) {
    reset();
    CHECK(ef_create(&event_flag, "cancel", 0, 0, NULL) == 0);
    void *thread = start(event_flag_waiter, NULL, "cancel-event-flag");
    CHECK(wait_until(&stage, 1, 5000));
    sleep_ms(50);
    CHECK(thread_cancel(thread) == 0);
    CHECK(joined(thread) == CANCELED);
    CHECK(atomic_load(&after_point) == 0);
    /* The single-waiter flag is free again and its bits were not consumed. */
    CHECK(ef_set(event_flag, 1) == 0);
    uint64_t bits = 0;
    CHECK(ef_poll(event_flag, 1, 1, &bits) == 0 && bits == 1);
}

static int has_line(const char *text, const char *thread, const char *wait) {
    for (const char *line = text; line && *line;) {
        const char *end = strchr(line, '\n');
        const size_t length = end ? (size_t)(end - line) : strlen(line);
        char copy[512];
        snprintf(copy, sizeof(copy), "%.*s", (int)length, line);
        if (strstr(copy, thread) && strstr(copy, wait)) return 1;
        line = end ? end + 1 : NULL;
    }
    return 0;
}

/* The hang report's view of each blocked guest thread: what it waits on and for how long, read without locks while
 * the threads stay blocked; a finished thread says so. */
static void test_wait_notes_name_each_blocked_wait(void) {
    reset();
    CHECK(mutex_init(&guest_mutex, NULL, "notes") == 0 && cond_init(&guest_cond, NULL, "notes") == 0);
    CHECK(sem_create(&semaphore, "notes", 1, 0, 4, NULL) == 0);
    CHECK(ef_create(&event_flag, "notes", 0, 0, NULL) == 0);
    void *condition = start(condition_waiter, NULL, "note-condition");
    CHECK(wait_until(&stage, 1, 5000));
    CHECK(mutex_lock(&guest_mutex) == 0); /* the waiter is inside its wait once its mutex is free */
    reset();
    void *locker = start(mutex_locker, NULL, "note-mutex");
    CHECK(wait_until(&stage, 1, 5000));
    reset();
    void *sema = start(semaphore_waiter, NULL, "note-semaphore");
    CHECK(wait_until(&stage, 1, 5000));
    reset();
    void *flag = start(event_flag_waiter, NULL, "note-event-flag");
    CHECK(wait_until(&stage, 1, 5000));
    reset();
    void *sleeper = start(long_sleeper, NULL, "note-sleep");
    CHECK(wait_until(&stage, 1, 5000));
    sleep_ms(100);
    static char text[16384];
    const size_t length = runtime_thread_format_waits(text, sizeof(text), 0, NULL);
    CHECK(length > 0 && length < sizeof(text) && text[length] == 0);
    CHECK(has_line(text, "'note-condition'", ": condition wait on 0x"));
    CHECK(has_line(text, "'note-mutex'", ": mutex lock on 0x"));
    CHECK(has_line(text, "'note-semaphore'", ": semaphore wait on 0x"));
    CHECK(has_line(text, "'note-event-flag'", ": event flag wait on 0x"));
    CHECK(has_line(text, "'note-sleep'", ": sleep loop on 0x"));
    CHECK(has_line(text, "'note-sleep'", " ms"));
    CHECK(has_line(text, "'note-sleep'", "(host "));
    /* Bounded: a short buffer is cut and stays terminated. */
    char small[48];
    const size_t cut = runtime_thread_format_waits(small, sizeof(small), 0, NULL);
    CHECK(cut < sizeof(small) && small[cut] == 0);
    CHECK(runtime_thread_format_waits(small, 0, 0, NULL) == 0);
    CHECK(mutex_unlock(&guest_mutex) == 0);
    CHECK(joined(locker) == NULL);
    CHECK(thread_cancel(condition) == 0 && joined(condition) == CANCELED);
    CHECK(thread_cancel(sema) == 0 && joined(sema) == CANCELED);
    CHECK(thread_cancel(flag) == 0 && joined(flag) == CANCELED);
    CHECK(thread_cancel(sleeper) == 0 && joined(sleeper) == CANCELED);
    runtime_thread_format_waits(text, sizeof(text), 0, NULL);
    CHECK(has_line(text, "'note-mutex'", ": finished") && has_line(text, "'note-sleep'", ": finished") &&
          has_line(text, "'note-condition'", ": finished"));
}

/* A detached thread leaves at its cancellation point, runs its key destructor once and is gone. */
static void test_detached_thread(void) {
    reset();
    atomic_store(&destructor_runs, 0);
    void *attr = NULL;
    CHECK(attr_init(&attr) == 0 && attr_set_detach(&attr, 1) == 0);
    void *thread = NULL;
    CHECK(thread_create(&thread, &attr, keyed_sleeper, (void *)11, "cancel-detached") == 0);
    CHECK(wait_until(&stage, 1, 5000));
    CHECK(thread_cancel(thread) == 0);
    CHECK(wait_until(&destructor_runs, 1, 2000));
    sleep_ms(50);
    CHECK(atomic_load(&destructor_runs) == 1 && atomic_load(&after_point) == 0);
    CHECK(thread_cancel(thread) == ESRCH_ERROR);
    CHECK(thread_join(thread, NULL) == EINVAL_ERROR);
    CHECK(thread_detach(thread) == EINVAL_ERROR);

    reset();
    atomic_store(&destructor_runs, 0);
    thread = start(keyed_sleeper, (void *)12, "cancel-detach-later");
    CHECK(wait_until(&stage, 1, 5000));
    CHECK(thread_cancel(thread) == 0);
    CHECK(thread_detach(thread) == 0);
    CHECK(wait_until(&destructor_runs, 1, 2000));
    CHECK(thread_join(thread, NULL) == EINVAL_ERROR);
}

/* Linked with --wrap=runtime_thread_wait_enter: the armed wait is held right after its pending check, with its mutex
 * still held and before it blocks, the window where a cancellation used to be missed. */
int __real_runtime_thread_wait_enter(void *cond, void *mutex);
static atomic_int hold_next_wait, held_in_window, release_window;
int __wrap_runtime_thread_wait_enter(void *cond, void *mutex) {
    const int pending = __real_runtime_thread_wait_enter(cond, mutex);
    if (atomic_exchange(&hold_next_wait, 0)) {
        atomic_store(&held_in_window, 1);
        while (!atomic_load(&release_window)) sleep_ms(1);
    }
    return pending;
}

/* Cancelled after its pending check and before its untimed wait blocks, the waiter still leaves; the canceller
 * returns at once although the waiter holds its mutex. */
static void cancel_before_the_wait_blocks(Entry waiter, const char *name) {
    reset();
    atomic_store(&destructor_runs, 0);
    atomic_store(&held_in_window, 0);
    atomic_store(&release_window, 0);
    atomic_store(&hold_next_wait, 1);
    void *thread = start(waiter, NULL, name);
    CHECK(wait_until(&held_in_window, 1, 5000));
    const double started = now_ms();
    CHECK(thread_cancel(thread) == 0);
    CHECK(now_ms() - started < 200.0);
    sleep_ms(100);
    CHECK(atomic_load(&destructor_runs) == 0);
    atomic_store(&release_window, 1);
    CHECK(wait_until(&destructor_runs, 1, 3000));
    if (atomic_load(&destructor_runs)) CHECK(joined(thread) == CANCELED);
    CHECK(atomic_load(&after_point) == 0);
}
static void test_cancel_before_untimed_waits_block(void) {
    CHECK(mutex_init(&guest_mutex, NULL, "race") == 0 && cond_init(&guest_cond, NULL, "race") == 0);
    cancel_before_the_wait_blocks(condition_waiter, "race-condition");
    CHECK(mutex_trylock(&guest_mutex) == EBUSY_ERROR);

    CHECK(sem_create(&semaphore, "race", 1, 0, 4, NULL) == 0);
    cancel_before_the_wait_blocks(semaphore_waiter, "race-semaphore");
    CHECK(sem_signal(semaphore, 1) == 0 && sem_poll(semaphore, 1) == 0);

    CHECK(ef_create(&event_flag, "race", 0, 0, NULL) == 0);
    cancel_before_the_wait_blocks(event_flag_waiter, "race-event-flag");
    uint64_t bits = 0;
    CHECK(ef_set(event_flag, 1) == 0 && ef_poll(event_flag, 1, 1, &bits) == 0);
}

/* A canceller holding the waiter's mutex returns at once; the waiter leaves once that mutex is released. */
static void test_cancel_while_holding_the_waiters_mutex(void) {
    reset();
    atomic_store(&destructor_runs, 0);
    CHECK(mutex_init(&guest_mutex, NULL, "held") == 0 && cond_init(&guest_cond, NULL, "held") == 0);
    void *thread = start(condition_waiter, NULL, "cancel-mutex-held");
    CHECK(wait_until(&stage, 1, 5000));
    CHECK(mutex_lock(&guest_mutex) == 0);
    const double started = now_ms();
    CHECK(thread_cancel(thread) == 0);
    CHECK(now_ms() - started < 200.0);
    sleep_ms(100);
    CHECK(atomic_load(&destructor_runs) == 0);
    CHECK(mutex_unlock(&guest_mutex) == 0);
    CHECK(wait_until(&destructor_runs, 1, 3000));
    if (atomic_load(&destructor_runs)) CHECK(joined(thread) == CANCELED);
    CHECK(atomic_load(&after_point) == 0);
}

/* Many cancellers at once: each returns 0 (or ESRCH once the target is gone), the target leaves once. */
typedef struct { void *target; int32_t result; } CancelCall;
static void *cancel_from_host(void *argument) {
    CancelCall *call = argument;
    call->result = thread_cancel(call->target);
    return NULL;
}
static void test_concurrent_cancels(void) {
    reset();
    atomic_store(&destructor_runs, 0);
    void *thread = start(keyed_sleeper, (void *)13, "cancel-concurrent");
    CHECK(wait_until(&stage, 1, 5000));
    CancelCall calls[8];
    pthread_t cancellers[8];
    for (int i = 0; i < 8; ++i) {
        calls[i] = (CancelCall){thread, -1};
        CHECK(pthread_create(&cancellers[i], NULL, cancel_from_host, &calls[i]) == 0);
    }
    int accepted = 0, gone = 0;
    for (int i = 0; i < 8; ++i) {
        pthread_join(cancellers[i], NULL);
        accepted += calls[i].result == 0;
        gone += calls[i].result == ESRCH_ERROR;
    }
    CHECK(accepted >= 1 && accepted + gone == 8);
    CHECK(joined(thread) == CANCELED);
    CHECK(atomic_load(&destructor_runs) == 1);
}

/* The target may end on its own just before the request: either answer is valid and the join always completes. */
static void test_cancel_racing_natural_termination(void) {
    int cancelled_exits = 0, natural_exits = 0, other = 0;
    for (unsigned i = 0; i < 40; ++i) {
        void *thread = start(short_sleeper, (void *)(uintptr_t)(i % 3), "cancel-race");
        if (i % 4 == 0) sleep_ms(1);
        const int32_t r = thread_cancel(thread);
        if (r != 0 && r != ESRCH_ERROR) ++other;
        void *result = joined(thread);
        if (result == CANCELED) ++cancelled_exits;
        else if (result == (void *)(uintptr_t)(i % 3)) ++natural_exits;
        else ++other;
    }
    CHECK(other == 0 && cancelled_exits + natural_exits == 40);
}

static void *watchdog(void *argument) {
    (void)argument;
    sleep_ms(60000);
    printf("FAIL: thread cancel tests did not finish within 60 s (deadlock)\n");
    fflush(stdout);
    _exit(1);
}

#define RESOLVE(target, resolver, name) do { *(void **)&(target) = (void *)resolver(name); CHECK(target != NULL); } while (0)
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    pthread_t guard;
    const int guarded = pthread_create(&guard, NULL, watchdog, NULL);
    CHECK(guarded == 0);
    if (guarded == 0) pthread_detach(guard);
    RESOLVE(thread_create, runtime_thread_resolve, "6UgtwV+0zb4#libkernel");
    RESOLVE(thread_join, runtime_thread_resolve, "onNY9Byn-W8#libkernel");
    RESOLVE(thread_cancel, runtime_thread_resolve, "qBDmpCyGssE#libkernel");
    RESOLVE(thread_detach, runtime_thread_resolve, "4qGrR6eoP9Y#libkernel");
    RESOLVE(attr_init, runtime_thread_resolve, "nsYoNRywwNg#libkernel");
    RESOLVE(attr_set_detach, runtime_thread_resolve, "-Wreprtu0Qs#libkernel");
    RESOLVE(thread_self, runtime_thread_resolve, "aI+OeCz8xrQ#libkernel");
    RESOLVE(kernel_usleep, runtime_kernel_resolve, "sceKernelUsleep");
    RESOLVE(key_create, runtime_kernel_resolve, "scePthreadKeyCreate");
    RESOLVE(key_set, runtime_kernel_resolve, "scePthreadSetspecific");
    RESOLVE(mutex_init, runtime_mutex_resolve, "cmo1RIYva9o#libkernel");
    RESOLVE(mutex_lock, runtime_mutex_resolve, "9UK1vLZQft4#libkernel");
    RESOLVE(mutex_trylock, runtime_mutex_resolve, "upoVrzMHFeE#libkernel");
    RESOLVE(mutex_unlock, runtime_mutex_resolve, "tn3VlD0hG60#libkernel");
    RESOLVE(cond_init, runtime_mutex_resolve, "2Tb92quprl0#libkernel");
    RESOLVE(cond_wait, runtime_mutex_resolve, "WKAXJ4XBPQ4#libkernel");
    RESOLVE(cond_timedwait, runtime_mutex_resolve, "BmMjYxmew1w#libkernel");
    RESOLVE(sem_create, runtime_sema_resolve, "188x57JYp0g#libkernel");
    RESOLVE(sem_wait, runtime_sema_resolve, "Zxa0VhQVTsk#libkernel");
    RESOLVE(sem_signal, runtime_sema_resolve, "4czppHBiriw#libkernel");
    RESOLVE(sem_poll, runtime_sema_resolve, "12wOHk8ywb0#libkernel");
    RESOLVE(ef_create, runtime_eventflag_resolve, "sceKernelCreateEventFlag");
    RESOLVE(ef_wait, runtime_eventflag_resolve, "sceKernelWaitEventFlag");
    RESOLVE(ef_set, runtime_eventflag_resolve, "sceKernelSetEventFlag");
    RESOLVE(ef_poll, runtime_eventflag_resolve, "sceKernelPollEventFlag");
    if (atomic_load(&failures)) return 1;
    CHECK(key_create(&key, count_destructor) == 0);
    test_invalid_finished_and_host_handles();
    test_cancel_returns_at_once_and_takes_effect_at_sleep();
    test_no_access_after_cancel_and_join();
    test_no_cancellation_point_is_never_forced();
    test_self_cancel();
    test_join_is_a_cancellation_point();
    test_condition_wait_is_a_cancellation_point(0);
    test_condition_wait_is_a_cancellation_point(1);
    test_semaphore_wait_is_a_cancellation_point();
    test_event_flag_wait_is_a_cancellation_point();
    test_detached_thread();
    test_cancel_before_untimed_waits_block();
    test_cancel_while_holding_the_waiters_mutex();
    test_concurrent_cancels();
    test_cancel_racing_natural_termination();
    test_wait_notes_name_each_blocked_wait();
    runtime_thread_report();
    printf("thread cancel tests: %d checks, %d failures\n", atomic_load(&checks), atomic_load(&failures));
    return atomic_load(&failures) ? 1 : 0;
}
