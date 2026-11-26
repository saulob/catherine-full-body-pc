/* Windows: the minidump of a fatal exception, written beside the session log after loader.c's own report. A dedicated
 * thread writes it, because MiniDumpWriteDump suspends every other thread, and the crashing thread waits for it for a
 * bounded time, so a dump that cannot be written never keeps the process from ending. */
#ifndef CFB_CRASH_DUMP_H
#define CFB_CRASH_DUMP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The dump's comment stream: it names the process and the log, which is how a dump is matched to its execution. */
#define CFB_CRASH_DUMP_COMMENT_PREFIX "Catherine: Full Body PC crash dump: process "
#define CFB_CRASH_DUMP_LOG_MARK ", log "
enum { CFB_CRASH_DUMP_ATTEMPTS = 20 };

/* The dump of a session log: the log's path with .dmp, "_N" before it from attempt 2; 0 when it does not fit. */
int cfb_crash_dump_path(char *out, size_t size, const char *log_path, int attempt);

/* "Catherine: Full Body PC crash dump: process 88, exception 0xc0000005 on thread 77, log catherine_full_body_004.log";
 * 0 when it does not fit. */
int cfb_crash_dump_comment(char *out, size_t size, unsigned long process, unsigned long code, unsigned long thread,
                           const char *log_name);

#ifdef _WIN32
typedef struct _EXCEPTION_POINTERS EXCEPTION_POINTERS;

/* Loads dbghelp and starts the dump thread; 1 when dumps can be written. Call once, before any fault can be reported. */
int cfb_crash_dump_install(void);

/* Writes the dump of `info`, a fault on `thread`, next to the log of runtime_log_session_path(), and says in that log what
 * became of it. Never overwrites a dump and gives up after a minute. Returns 1 when a dump was written. */
int cfb_crash_dump_write(EXCEPTION_POINTERS *info, unsigned long thread);
#endif

#ifdef __cplusplus
}
#endif
#endif
