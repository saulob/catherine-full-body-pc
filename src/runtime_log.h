#ifndef RUNTIME_LOG_H
#define RUNTIME_LOG_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { RUNTIME_LOG_KEPT_RUNS = 50 };

/* Printed once by runtime_log_mark_clean_exit: the session ended normally. */
#define RUNTIME_LOG_CLEAN_EXIT_LINE "Session: ended normally"

/* Creates the next free catherine_full_body_NNN.log in dir, or exactly file when it is given. 0 on failure. A number
 * whose crash dump (.dmp) still exists is taken too, so a new log never lands beside the dump of another session. The
 * logs and dumps of runs RUNTIME_LOG_KEPT_RUNS or more runs older are removed. */
int runtime_log_create(const char *dir, const char *file, char *path, size_t size, void **handle);

/* Sends stdout and stderr to that log and echoes them to the console the process started with. */
int runtime_log_start(const char *dir, const char *file, char *path, size_t size);

/* Appends directly with Win32 file APIs: the run log once it exists, else catherine_full_body_startup.log
 * next to the executable. Safe before stdio is usable and from the exception handler. */
int runtime_log_write_direct(const char *text);

/* Appends this process's stdout and stderr to an existing log, as the game process started by the launcher does.
 * 0 when the file does not exist or cannot be opened. */
int runtime_log_continue(const char *file, char *path, size_t size);

/* Points stdout and stderr away from the log, so another process can continue it. */
void runtime_log_release(void);

/* Waits until what was written so far has reached the console. */
void runtime_log_flush(void);

/* Whether a finished run's log should be discarded: only when Detailed logging is off, the exit was
 * clean, and no crash was reported. */
int runtime_log_should_remove(int detailed, int clean, int crashed);

/* Detailed logging for this run (the launcher's detailed_logging setting). Default on. */
void runtime_log_set_detailed(int enabled);

/* Marks the exit as normal, so Detailed logging off may discard this run's log, and logs RUNTIME_LOG_CLEAN_EXIT_LINE. */
void runtime_log_mark_clean_exit(void);

/* Marks a crash or a hang report, so the log is kept even if the process exits through a normal path. */
void runtime_log_mark_crash(void);

/* Printed once by runtime_log_keep. */
#define RUNTIME_LOG_KEPT_LINE "Session: log kept (it holds diagnostics)"

/* Keeps this run's log whatever Detailed logging says, without marking a crash: it holds diagnostics. */
void runtime_log_keep(void);

/* Records the file this run writes; called by runtime_log_start. */
void runtime_log_set_session_path(const char *path);
const char *runtime_log_session_path(void);

/* Idempotent: discards this run's log when the decision above says so. Registered by
 * runtime_log_install_cleanup for normal exits and called explicitly before hard exits. */
void runtime_log_finalize(void);
void runtime_log_set_final_report(void (*report)(void));
void runtime_log_install_cleanup(void);

#ifdef __cplusplus
}
#endif
#endif
