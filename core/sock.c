/* Thin socket layer: hides the differences between Winsock and POSIX.
 * Only talks to 127.0.0.1 (Tor, or the same machine in tests). */
#include "internal.h"

#include <string.h>

#ifndef _WIN32
#  include <arpa/inet.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <signal.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

int sock_init(void)
{
#ifdef _WIN32
    static int done = 0;
    if (done) return 0;
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return -1;
    done = 1;
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    return 0;
}

int sock_set_nonblock(tc_sock s)
{
#ifdef _WIN32
    u_long one = 1;
    return ioctlsocket(s, FIONBIO, &one) == 0 ? 0 : -1;
#else
    int fl = fcntl(s, F_GETFL, 0);
    return (fl >= 0 && fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0) ? 0 : -1;
#endif
}

static void loopback(struct sockaddr_in *a, uint16_t port)
{
    memset(a, 0, sizeof *a);
    a->sin_family = AF_INET;
    a->sin_port = htons(port);
    a->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
}

tc_sock sock_listen_local(uint16_t *port)
{
    tc_sock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == TC_BADSOCK) return TC_BADSOCK;
#ifdef _WIN32
    BOOL excl = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&excl, sizeof excl);
#else
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
    struct sockaddr_in a;
    loopback(&a, *port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, 16) != 0) {
        sock_close(s);
        return TC_BADSOCK;
    }
    socklen_t al = sizeof a;
    getsockname(s, (struct sockaddr *)&a, &al);
    *port = ntohs(a.sin_port);
    sock_set_nonblock(s);
    return s;
}

tc_sock sock_accept(tc_sock l)
{
    tc_sock s = accept(l, NULL, NULL);
    if (s == TC_BADSOCK) return TC_BADSOCK;
    sock_set_nonblock(s);
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    return s;
}

tc_sock sock_connect_local(uint16_t port, int nonblock)
{
    tc_sock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == TC_BADSOCK) return TC_BADSOCK;
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    if (nonblock) sock_set_nonblock(s);
    struct sockaddr_in a;
    loopback(&a, port);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) {
#ifdef _WIN32
        int e = WSAGetLastError();
        if (!(nonblock && (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS))) { sock_close(s); return TC_BADSOCK; }
#else
        if (!(nonblock && errno == EINPROGRESS)) { sock_close(s); return TC_BADSOCK; }
#endif
    }
    return s;
}

int sock_connect_result(tc_sock s)
{
    int err = 0;
    socklen_t l = sizeof err;
    if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &l) != 0) return -1;
    return err == 0 ? 0 : -1;
}

long sock_send(tc_sock s, const void *p, size_t n)
{
#ifdef _WIN32
    int r = send(s, (const char *)p, (int)(n > 0x7fffffff ? 0x7fffffff : n), 0);
    if (r == SOCKET_ERROR) return WSAGetLastError() == WSAEWOULDBLOCK ? -1 : -2;
    return r;
#else
    ssize_t r = send(s, p, n, MSG_NOSIGNAL);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? -1 : -2;
    return (long)r;
#endif
}

long sock_recv(tc_sock s, void *p, size_t n)
{
#ifdef _WIN32
    int r = recv(s, (char *)p, (int)(n > 0x7fffffff ? 0x7fffffff : n), 0);
    if (r == SOCKET_ERROR) return WSAGetLastError() == WSAEWOULDBLOCK ? -1 : -2;
    return r;
#else
    ssize_t r = recv(s, p, n, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? -1 : -2;
    return (long)r;
#endif
}

void sock_close(tc_sock s)
{
    if (s == TC_BADSOCK) return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}
