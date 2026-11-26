/* Focused test of ignore_broken_pipe(): after the loader's setup, a write to a connection whose peer has closed fails
 * with an error and the process keeps running. Windows: loopback TCP, the peer resets the connection. POSIX: a forked
 * child writes to a socketpair whose other end is closed. No network beyond loopback. */
#include "broken_pipe.h"
#include <stdio.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

#ifdef _WIN32
static void test_send_to_reset_connection_fails(void) {
    WSADATA wsa;
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(address);
    CHECK(listener != INVALID_SOCKET);
    CHECK(bind(listener, (struct sockaddr *)&address, sizeof(address)) == 0);
    CHECK(getsockname(listener, (struct sockaddr *)&address, &length) == 0);
    CHECK(listen(listener, 1) == 0);
    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(connect(client, (struct sockaddr *)&address, sizeof(address)) == 0);
    SOCKET peer = accept(listener, NULL, NULL);
    CHECK(peer != INVALID_SOCKET);
    struct linger reset = {1, 0};
    setsockopt(peer, SOL_SOCKET, SO_LINGER, (const char *)&reset, sizeof(reset));
    closesocket(peer);

    ignore_broken_pipe();
    int sent = 0, error = 0;
    for (int attempt = 0; attempt < 200; ++attempt) {
        sent = send(client, "x", 1, 0);
        if (sent == SOCKET_ERROR) { error = WSAGetLastError(); break; }
        Sleep(1);
    }
    CHECK(sent == SOCKET_ERROR);
    CHECK(error == WSAECONNRESET || error == WSAECONNABORTED);
    closesocket(client);
    closesocket(listener);
    WSACleanup();
}
#else
/* The child's exit status: 0 when the write failed with EPIPE, killed by SIGPIPE otherwise. */
static void write_to_closed_peer(int ignore) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds)) _exit(90);
    if (ignore) ignore_broken_pipe();
    close(fds[0]);
    ssize_t sent = -1;
    int error = 0;
    for (int attempt = 0; attempt < 200; ++attempt) {
        sent = write(fds[1], "x", 1);
        error = errno;
        if (sent < 0) break;
        usleep(1000);
    }
    _exit(sent < 0 && error == EPIPE ? 0 : 91);
}
static int run_child(int ignore) {
    pid_t child = fork();
    if (child == 0) write_to_closed_peer(ignore);
    int status = 0;
    waitpid(child, &status, 0);
    return status;
}
static void test_send_to_reset_connection_fails(void) {
    const int unprotected = run_child(0);
    CHECK(WIFSIGNALED(unprotected) && WTERMSIG(unprotected) == SIGPIPE);
    const int protected_status = run_child(1);
    CHECK(WIFEXITED(protected_status) && WEXITSTATUS(protected_status) == 0);
}
#endif

int main(void) {
    test_send_to_reset_connection_fails();
    printf("broken pipe tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
