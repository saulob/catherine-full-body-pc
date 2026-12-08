#ifndef CFB_BROKEN_PIPE_H
#define CFB_BROKEN_PIPE_H
/* A peer closing its end of a connection must fail the write (EPIPE), not end the process. Windows has no SIGPIPE:
 * such a send already fails with an error. */
#ifdef _WIN32
static inline void ignore_broken_pipe(void) {}
#else
#include <signal.h>
#include <stddef.h>
static inline void ignore_broken_pipe(void) {
    struct sigaction ignore = {0};
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGPIPE, &ignore, NULL);
}
#endif
#endif
