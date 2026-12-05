#include "runtime_log.h"
#include <stdio.h>
#include <stdlib.h>

static char session_log_path[4200];
static int detailed_logging = 1;
static int clean_exit;
static int crash_reported;
static int kept;
static int finalized;
static void (*final_report)(void);

void runtime_log_set_final_report(void (*report)(void)) {
    __atomic_store_n(&final_report, report, __ATOMIC_RELEASE);
}

int runtime_log_should_remove(int detailed, int clean, int crashed) {
    return !detailed && clean && !crashed;
}

void runtime_log_set_detailed(int enabled) { detailed_logging = enabled != 0; }

void runtime_log_mark_clean_exit(void) {
    if (!__atomic_exchange_n(&clean_exit, 1, __ATOMIC_ACQ_REL)) puts(RUNTIME_LOG_CLEAN_EXIT_LINE);
}

void runtime_log_mark_crash(void) { crash_reported = 1; }

void runtime_log_keep(void) {
    if (!__atomic_exchange_n(&kept, 1, __ATOMIC_ACQ_REL)) puts(RUNTIME_LOG_KEPT_LINE);
}

void runtime_log_set_session_path(const char *path) {
    snprintf(session_log_path, sizeof(session_log_path), "%s", path ? path : "");
}

const char *runtime_log_session_path(void) { return session_log_path; }

void runtime_log_finalize(void) {
    if (__atomic_exchange_n(&finalized, 1, __ATOMIC_ACQ_REL)) return;
    if (__atomic_load_n(&clean_exit, __ATOMIC_ACQUIRE) && !crash_reported) {
        void (*report)(void) = __atomic_load_n(&final_report, __ATOMIC_ACQUIRE);
        if (report) report();
    }
    if (__atomic_load_n(&kept, __ATOMIC_ACQUIRE) ||
        !runtime_log_should_remove(detailed_logging, clean_exit, crash_reported)) return;
    if (!session_log_path[0]) return;
    runtime_log_flush();
    remove(session_log_path);
}

void runtime_log_install_cleanup(void) {
    static int installed;
    if (installed) return;
    installed = 1;
    atexit(runtime_log_finalize);
}
