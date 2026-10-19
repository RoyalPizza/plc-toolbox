// Sockets. Winsock for now; the #ifdef for BSD arrives with task 12.
//
// The one shape decision: connect blocks with a timeout, everything after it is
// non-blocking. The tick loop cannot afford to wait on a read (section 5.7), and
// a connect that did not wait would need a state machine the protocol surface
// has no room for.

#include "net.h"

#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#pragma comment(lib, "ws2_32.lib")

static char g_net_error[256] = "no error";

void (*g_net_trace)(int sock, int sending, const unsigned char *buf, int len) = 0;

const char *net_error(void)
{
    return g_net_error;
}

static void set_net_error(const char *what)
{
    int   code = WSAGetLastError();
    char *text = 0;

    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                   FORMAT_MESSAGE_IGNORE_INSERTS,
                   0, (DWORD)code, 0, (char *)&text, 0, 0);

    // FormatMessage leaves a trailing CRLF and a full stop on almost everything.
    if (text) {
        for (char *p = text; *p; p++)
            if (*p == '\r' || *p == '\n')
                { *p = 0; break; }
        snprintf(g_net_error, sizeof(g_net_error), "%s: %s (%d)", what, text, code);
        LocalFree(text);
    } else {
        snprintf(g_net_error, sizeof(g_net_error), "%s: winsock error %d", what, code);
    }
}

// WSAStartup once, on first use. There is no matching WSACleanup: the library
// has no shutdown call, the counts are per-process, and letting the process exit
// clean it up is what every Windows program does anyway.
static int net_startup(void)
{
    static int started = 0;
    WSADATA    wsa;

    if (started)
        return 0;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        snprintf(g_net_error, sizeof(g_net_error), "WSAStartup failed");
        return -1;
    }
    started = 1;
    return 0;
}

static int set_nonblocking(SOCKET s, int on)
{
    u_long mode = on ? 1 : 0;
    return ioctlsocket(s, FIONBIO, &mode) == 0 ? 0 : -1;
}

int net_connect(const char *ip, int port, int timeout_ms)
{
    if (net_startup() < 0)
        return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        snprintf(g_net_error, sizeof(g_net_error), "'%s' is not an IPv4 address", ip);
        return -1;
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        set_net_error("socket");
        return -1;
    }

    // Connect non-blocking and select on it, so the timeout is ours rather than
    // whatever the stack feels like -- the default is upwards of 20 seconds.
    if (set_nonblocking(s, 1) < 0) {
        set_net_error("ioctlsocket");
        closesocket(s);
        return -1;
    }

    int rc = connect(s, (struct sockaddr *)&addr, (int)sizeof(addr));
    if (rc != 0) {
        if (WSAGetLastError() != WSAEWOULDBLOCK) {
            set_net_error("connect");
            closesocket(s);
            return -1;
        }

        fd_set  wr, ex;
        timeval tv;
        FD_ZERO(&wr); FD_SET(s, &wr);
        FD_ZERO(&ex); FD_SET(s, &ex);
        tv.tv_sec  = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;

        rc = select(0, 0, &wr, &ex, &tv);
        if (rc == 0) {
            snprintf(g_net_error, sizeof(g_net_error),
                     "connect timed out after %d ms", timeout_ms);
            closesocket(s);
            return -1;
        }
        if (rc < 0 || FD_ISSET(s, &ex)) {
            int err = 0, len = (int)sizeof(err);
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &len);
            WSASetLastError(err);
            set_net_error("connect");
            closesocket(s);
            return -1;
        }
    }

    // Nagle off. Every message here is a whole request that the peer cannot
    // answer until it has all of it, so holding it back to coalesce is pure
    // added latency on a poll.
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, (int)sizeof(one));

    return (int)s;
}

void net_close(int sock)
{
    if (sock >= 0)
        closesocket((SOCKET)sock);
}

int net_send(int sock, const unsigned char *buf, int len)
{
    int sent = 0;

    if (g_net_trace)
        g_net_trace(sock, 1, buf, len);

    while (sent < len) {
        int n = send((SOCKET)sock, (const char *)buf + sent, len - sent, 0);
        if (n > 0) {
            sent += n;
            continue;
        }
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK) {
            // A few KB into a socket buffer of tens: this is the case that does
            // not happen. Yielding rather than spinning keeps it honest anyway.
            net_sleep(1);
            continue;
        }
        set_net_error("send");
        return -1;
    }
    return sent;
}

int net_recv(int sock, unsigned char *buf, int max)
{
    int n = recv((SOCKET)sock, (char *)buf, max, 0);

    if (n > 0) {
        if (g_net_trace)
            g_net_trace(sock, 0, buf, n);
        return n;
    }
    if (n == 0) {
        snprintf(g_net_error, sizeof(g_net_error), "the peer closed the connection");
        return -1;
    }
    if (WSAGetLastError() == WSAEWOULDBLOCK)
        return 0;

    set_net_error("recv");
    return -1;
}

void net_sleep(int ms)
{
    Sleep((DWORD)ms);
}
