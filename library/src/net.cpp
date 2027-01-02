// Sockets. Winsock for now; the #ifdef for BSD arrives with task 12.
//
// Nothing here waits, connecting included: the tick loop also draws the window, so a PLC that
// does not answer must not hold it up (section 5.7).

#include "net.hpp"

#include <stdio.h>
#include <string.h>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#pragma comment(lib, "ws2_32.lib")

static char net_last_error[256] = "no error";

static NetTrace net_trace = nullptr;

void net_set_trace(NetTrace trace)
{
    net_trace = trace;
}

const char* net_error(void)
{
    return net_last_error;
}

static void set_net_error(const char* what)
{
    int code = WSAGetLastError();
    char* text = nullptr;

    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   0, (DWORD)code, 0, (char*)&text, 0, 0);

    // FormatMessage leaves a trailing CRLF and a full stop on almost everything.
    if (text)
    {
        for (char* p = text; *p; p++)
        {
            if (*p == '\r' || *p == '\n')
            {
                *p = 0;
                break;
            }
        }
        snprintf(net_last_error, sizeof(net_last_error), "%s: %s (%d)", what, text, code);
        LocalFree(text);
    }
    else
    {
        snprintf(net_last_error, sizeof(net_last_error), "%s: winsock error %d", what, code);
    }
}

// WSAStartup once, on first use. There is no matching WSACleanup: the library
// has no shutdown call, the counts are per-process, and letting the process exit
// clean it up is what every Windows program does anyway.
static bool net_started = false;

static int net_startup(void)
{
    WSADATA wsa;

    if (net_started)
    {
        return 0;
    }
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        snprintf(net_last_error, sizeof(net_last_error), "WSAStartup failed");
        return -1;
    }
    net_started = true;
    return 0;
}

static int set_nonblocking(SOCKET s, int on)
{
    u_long mode = on ? 1 : 0;
    return ioctlsocket(s, FIONBIO, &mode) == 0 ? 0 : -1;
}

int net_connect_begin(const char* ip, int port)
{
    if (net_startup() < 0)
    {
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1)
    {
        snprintf(net_last_error, sizeof(net_last_error), "'%s' is not an IPv4 address", ip);
        return -1;
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
    {
        set_net_error("socket");
        return -1;
    }
    if (set_nonblocking(s, 1) < 0)
    {
        set_net_error("ioctlsocket");
        closesocket(s);
        return -1;
    }

    // Nagle off. Every message here is a whole request that the peer cannot
    // answer until it has all of it, so holding it back to coalesce is pure
    // added latency on a poll.
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, (int)sizeof(one));

    if (connect(s, (struct sockaddr*)&addr, (int)sizeof(addr)) != 0 &&
        WSAGetLastError() != WSAEWOULDBLOCK)
    {
        set_net_error("connect");
        closesocket(s);
        return -1;
    }
    return (int)s;
}

int net_connect_poll(int sock)
{
    SOCKET s = (SOCKET)sock;
    fd_set writable;
    fd_set failed;
    timeval no_wait = {};
    FD_ZERO(&writable);
    FD_SET(s, &writable);
    FD_ZERO(&failed);
    FD_SET(s, &failed);

    int ready = select(0, nullptr, &writable, &failed, &no_wait);
    if (ready == 0)
    {
        return 0;
    }
    if (ready < 0 || FD_ISSET(s, &failed))
    {
        int code = 0;
        int len = (int)sizeof(code);
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&code, &len);
        WSASetLastError(code);
        set_net_error("connect");
        return -1;
    }
    return 1;
}

void net_close(int sock)
{
    if (sock >= 0)
    {
        closesocket((SOCKET)sock);
    }
}

int net_send(int sock, const unsigned char* buf, int len)
{
    int sent = 0;

    if (net_trace)
    {
        net_trace(sock, 1, buf, len);
    }

    while (sent < len)
    {
        int n = send((SOCKET)sock, (const char*)buf + sent, len - sent, 0);
        if (n > 0)
        {
            sent += n;
            continue;
        }
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
        {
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

int net_send_some(int sock, const unsigned char* buf, int len)
{
    int sent = send((SOCKET)sock, (const char*)buf, len, 0);
    if (sent >= 0)
    {
        return sent;
    }
    if (WSAGetLastError() == WSAEWOULDBLOCK)
    {
        return 0;
    }
    set_net_error("send");
    return -1;
}

int net_recv(int sock, unsigned char* buf, int max)
{
    int n = recv((SOCKET)sock, (char*)buf, max, 0);

    if (n > 0)
    {
        if (net_trace)
        {
            net_trace(sock, 0, buf, n);
        }
        return n;
    }
    if (n == 0)
    {
        snprintf(net_last_error, sizeof(net_last_error), "the peer closed the connection");
        return -1;
    }
    if (WSAGetLastError() == WSAEWOULDBLOCK)
    {
        return 0;
    }

    set_net_error("recv");
    return -1;
}

int net_listen(const char* ip, int port)
{
    if (net_startup() < 0)
    {
        return -1;
    }

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1)
    {
        snprintf(net_last_error, sizeof(net_last_error), "'%s' is not an IPv4 address", ip);
        return -1;
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
    {
        set_net_error("socket");
        return -1;
    }

    // Without this Windows lets a second program take the same port and share the clients.
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, (int)sizeof(one));
    if (set_nonblocking(s, 1) < 0 || bind(s, (sockaddr*)&addr, (int)sizeof(addr)) != 0 ||
        listen(s, SOMAXCONN) != 0)
    {
        set_net_error("listen");
        closesocket(s);
        return -1;
    }
    return (int)s;
}

int net_accept(int listener)
{
    SOCKET s = accept((SOCKET)listener, nullptr, nullptr);
    if (s == INVALID_SOCKET)
    {
        return -1;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, (int)sizeof(one));
    if (set_nonblocking(s, 1) < 0)
    {
        closesocket(s);
        return -1;
    }
    return (int)s;
}

void net_sleep(int ms)
{
    Sleep((DWORD)ms);
}

void net_wait(const int* socks, int count, int ms)
{
    WSAPOLLFD polled[64];
    int used = 0;
    for (int i = 0; i < count && used < 64; i++)
    {
        polled[used].fd = (SOCKET)socks[i];
        polled[used].events = POLLRDNORM;
        polled[used].revents = 0;
        used++;
    }
    if (used == 0 || WSAPoll(polled, (ULONG)used, ms) == SOCKET_ERROR)
    {
        net_sleep(ms);
    }
}

void net_watch(const NetWatch* watches, int count, int ms)
{
    static std::vector<WSAPOLLFD> polled; // kept, so that a loop does not allocate each time round
    polled.resize((size_t)count);
    for (int i = 0; i < count; i++)
    {
        polled[i].fd = (SOCKET)watches[i].sock;
        polled[i].events = (short)(POLLRDNORM | (watches[i].to_send ? POLLWRNORM : 0));
        polled[i].revents = 0;
    }
    if (count == 0 || WSAPoll(polled.data(), (ULONG)count, ms) == SOCKET_ERROR)
    {
        net_sleep(ms);
    }
}
