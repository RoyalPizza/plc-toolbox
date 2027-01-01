// PLC Enet Tool - network layer (Winsock + IP Helper)

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net.hpp"
#include "trace.hpp"

// "a.b.c.d:port" for trace lines (rotating buffers)
static const char *addr_text(uint32_t ip, uint16_t port)
{
    static char buffers[4][24];
    static int  next;
    char       *b = buffers[next++ & 3];
    char        ip_text[16];
    net_ip_to_string(ip, ip_text, sizeof(ip_text));
    snprintf(b, 24, "%s:%u", ip_text, port);
    return b;
}

static char g_error[256];

static void set_error(const char *what, int code)
{
    char text[200] = "";

    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)code,
                   MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), text, sizeof(text), NULL);

    // strip the trailing CR/LF FormatMessage adds
    int len = (int)strlen(text);
    while (len > 0 && (text[len - 1] == '\r' || text[len - 1] == '\n' || text[len - 1] == ' '))
        text[--len] = 0;

    snprintf(g_error, sizeof(g_error), "%s: %s (%d)", what, text, code);
    trace("net", "ERROR %s", g_error);
}

const char *net_last_error(void)
{
    return g_error;
}

bool net_init(void)
{
    WSADATA wsa;
    int     result = WSAStartup(MAKEWORD(2, 2), &wsa);

    if (result != 0)
    {
        set_error("WSAStartup", result);
        return false;
    }
    trace("net", "WSAStartup ok: version %d.%d, %s", LOBYTE(wsa.wVersion), HIBYTE(wsa.wVersion), wsa.szDescription);
    return true;
}

void net_shutdown(void)
{
    trace("net", "WSACleanup");
    WSACleanup();
}

int net_list_adapters(NetAdapter *out, int max)
{
    ULONG                 flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                  GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG                 size = 16 * 1024;
    IP_ADAPTER_ADDRESSES *list = NULL;
    ULONG                 result = ERROR_BUFFER_OVERFLOW;

    // the list can grow between calls, so retry a few times
    for (int tries = 0; tries < 4 && result == ERROR_BUFFER_OVERFLOW; tries++)
    {
        free(list);
        list = (IP_ADAPTER_ADDRESSES *)malloc(size);
        if (!list)
        {
            snprintf(g_error, sizeof(g_error), "out of memory");
            return -1;
        }
        result = GetAdaptersAddresses(AF_INET, flags, NULL, list, &size);
    }

    if (result == ERROR_NO_DATA)
    {
        free(list);
        return 0;
    }
    if (result != NO_ERROR)
    {
        free(list);
        set_error("GetAdaptersAddresses", (int)result);
        return -1;
    }

    int count = 0;

    for (IP_ADAPTER_ADDRESSES *a = list; a; a = a->Next)
    {
        char friendly[128];
        WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, friendly, sizeof(friendly), NULL, NULL);
        friendly[sizeof(friendly) - 1] = 0;            // a name too long for the buffer isn't terminated
        trace("net", "adapter '%s' %s: if type %lu, oper status %d, ifindex %lu", friendly, a->AdapterName,
              a->IfType, (int)a->OperStatus, a->IfIndex);

        if (a->OperStatus != IfOperStatusUp)
        {
            trace("net", "  skipped: not up");
            continue;
        }
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
        {
            trace("net", "  skipped: loopback");
            continue;
        }

        uint32_t gateway = 0;
        for (IP_ADAPTER_GATEWAY_ADDRESS_LH *g = a->FirstGatewayAddress; g; g = g->Next)
        {
            if (g->Address.lpSockaddr->sa_family == AF_INET)
            {
                gateway = ntohl(((SOCKADDR_IN *)g->Address.lpSockaddr)->sin_addr.s_addr);
                break;
            }
        }

        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next)
        {
            if (u->Address.lpSockaddr->sa_family != AF_INET)
                continue;
            if (count >= max)
                break;

            NetAdapter *n = &out[count];
            memset(n, 0, sizeof(*n));

            n->index = count;
            WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, n->name, sizeof(n->name), NULL, NULL);
            WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, n->description, sizeof(n->description), NULL, NULL);
            n->name[sizeof(n->name) - 1] = 0;
            n->description[sizeof(n->description) - 1] = 0;
            snprintf(n->guid, sizeof(n->guid), "%s", a->AdapterName);

            n->ip = ntohl(((SOCKADDR_IN *)u->Address.lpSockaddr)->sin_addr.s_addr);

            int prefix = u->OnLinkPrefixLength;
            n->mask = (prefix <= 0) ? 0 : (prefix >= 32) ? 0xFFFFFFFF : (0xFFFFFFFF << (32 - prefix));

            n->gateway = gateway;

            n->mac_len = (a->PhysicalAddressLength <= sizeof(n->mac)) ? (int)a->PhysicalAddressLength : 0;
            memcpy(n->mac, a->PhysicalAddress, n->mac_len);

            char ip_text[16], mask_text[16], gw_text[16], mac_text[32];
            net_ip_to_string(n->ip, ip_text, sizeof(ip_text));
            net_ip_to_string(n->mask, mask_text, sizeof(mask_text));
            net_ip_to_string(n->gateway, gw_text, sizeof(gw_text));
            net_mac_to_string(n->mac, n->mac_len, mac_text, sizeof(mac_text));
            trace("net", "  listed as index %d: %s/%s gateway %s mac %s (%s)", count, ip_text, mask_text, gw_text,
                  mac_text, n->description);

            count++;
        }
    }

    free(list);
    trace("net", "net_list_adapters: %d usable IPv4 address(es)", count);
    return count;
}

void net_loopback_adapter(NetAdapter *out)
{
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "loopback");
    snprintf(out->description, sizeof(out->description), "this PC only, for testing");
    out->ip   = NET_LOOPBACK_IP;
    out->mask = 0xFF000000;
}

static bool is_loopback(uint32_t ip)
{
    return (ip >> 24) == 127;
}

uint32_t net_broadcast_ip(uint32_t nic_ip)
{
    return is_loopback(nic_ip) ? 0x7FFFFFFF : 0xFFFFFFFF;
}

bool net_is_mask(uint32_t mask)
{
    uint32_t host_bits = ~mask;
    return mask != 0 && (host_bits & (host_bits + 1)) == 0;
}

bool net_is_host_ip(uint32_t ip, uint32_t mask, uint32_t nic_ip)
{
    if ((ip >> 24) == 0 || ip >= 0xE0000000 || (is_loopback(ip) && !is_loopback(nic_ip)))
        return false;
    uint32_t host_bits = ~mask;
    return host_bits < 3 || ((ip & host_bits) != 0 && (ip & host_bits) != host_bits);
}

NetSocket net_udp_open(uint32_t local_ip, uint16_t local_port, bool broadcast)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
    {
        set_error("socket", WSAGetLastError());
        return NET_INVALID_SOCKET;
    }

    if (broadcast)
    {
        BOOL on = TRUE;
        if (setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof(on)) == SOCKET_ERROR)
        {
            set_error("setsockopt SO_BROADCAST", WSAGetLastError());
            closesocket(s);
            return NET_INVALID_SOCKET;
        }
    }

    SOCKADDR_IN addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(local_port);
    addr.sin_addr.s_addr = htonl(local_ip);

    if (bind(s, (SOCKADDR *)&addr, sizeof(addr)) == SOCKET_ERROR)
    {
        set_error("bind", WSAGetLastError());
        closesocket(s);
        return NET_INVALID_SOCKET;
    }

    u_long nonblocking = 1;
    if (ioctlsocket(s, FIONBIO, &nonblocking) == SOCKET_ERROR)
    {
        set_error("ioctlsocket FIONBIO", WSAGetLastError());
        closesocket(s);
        return NET_INVALID_SOCKET;
    }

    SOCKADDR_IN bound;
    int         bound_len = sizeof(bound);
    getsockname(s, (SOCKADDR *)&bound, &bound_len);
    trace("net", "udp socket %llu bound to %s%s", (unsigned long long)s,
          addr_text(ntohl(bound.sin_addr.s_addr), ntohs(bound.sin_port)), broadcast ? " (broadcast on)" : "");
    return (NetSocket)s;
}

int net_udp_send(NetSocket s, uint32_t ip, uint16_t port, const void *buf, int len)
{
    SOCKADDR_IN addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(port);
    addr.sin_addr.s_addr = htonl(ip);

    int sent = sendto((SOCKET)s, (const char *)buf, len, 0, (SOCKADDR *)&addr, sizeof(addr));
    if (sent == SOCKET_ERROR)
    {
        set_error("sendto", WSAGetLastError());
        return -1;
    }
    if (trace_on())
    {
        char label[64];
        snprintf(label, sizeof(label), "udp %llu sent to %s", (unsigned long long)s, addr_text(ip, port));
        trace_hex("net", label, buf, sent);
    }
    return sent;
}

int net_udp_recv(NetSocket s, void *buf, int cap, uint32_t *from_ip, uint16_t *from_port)
{
    for (;;)
    {
        SOCKADDR_IN addr;
        int         addr_len = sizeof(addr);
        int         got = recvfrom((SOCKET)s, (char *)buf, cap, 0, (SOCKADDR *)&addr, &addr_len);

        if (got == SOCKET_ERROR)
        {
            int code = WSAGetLastError();
            if (code == WSAEWOULDBLOCK)
                return 0;
            // An ICMP "port unreachable" from an earlier send shows up here on Windows. Skip it.
            if (code == WSAECONNRESET)
            {
                trace("net", "udp %llu: ICMP port unreachable from an earlier send (ignored)", (unsigned long long)s);
                continue;
            }
            // Datagram bigger than the buffer: it's dropped, nothing we want is that big.
            if (code == WSAEMSGSIZE)
            {
                trace("net", "udp %llu: datagram bigger than %d bytes dropped", (unsigned long long)s, cap);
                continue;
            }
            set_error("recvfrom", code);
            return -1;
        }

        if (from_ip)
            *from_ip = ntohl(addr.sin_addr.s_addr);
        if (from_port)
            *from_port = ntohs(addr.sin_port);
        if (trace_on())
        {
            char label[64];
            snprintf(label, sizeof(label), "udp %llu received from %s", (unsigned long long)s,
                     addr_text(ntohl(addr.sin_addr.s_addr), ntohs(addr.sin_port)));
            trace_hex("net", label, buf, got);
        }
        return got;
    }
}

NetSocket net_tcp_connect_start(uint32_t ip, uint16_t port)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
    {
        set_error("socket", WSAGetLastError());
        return NET_INVALID_SOCKET;
    }

    u_long nonblocking = 1;
    ioctlsocket(s, FIONBIO, &nonblocking);

    BOOL on = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));

    SOCKADDR_IN addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(port);
    addr.sin_addr.s_addr = htonl(ip);

    if (connect(s, (SOCKADDR *)&addr, sizeof(addr)) == SOCKET_ERROR)
    {
        int code = WSAGetLastError();
        if (code != WSAEWOULDBLOCK)
        {
            set_error("connect", code);
            closesocket(s);
            return NET_INVALID_SOCKET;
        }
    }
    trace("net", "tcp socket %llu connecting to %s", (unsigned long long)s, addr_text(ip, port));
    return (NetSocket)s;
}

NetSocket net_tcp_listen(uint32_t ip, uint16_t port)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
    {
        set_error("socket", WSAGetLastError());
        return NET_INVALID_SOCKET;
    }

    SOCKADDR_IN addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(port);
    addr.sin_addr.s_addr = htonl(ip);

    if (bind(s, (SOCKADDR *)&addr, sizeof(addr)) == SOCKET_ERROR)
    {
        set_error("bind", WSAGetLastError());
        closesocket(s);
        return NET_INVALID_SOCKET;
    }
    if (listen(s, 8) == SOCKET_ERROR)
    {
        set_error("listen", WSAGetLastError());
        closesocket(s);
        return NET_INVALID_SOCKET;
    }

    u_long nonblocking = 1;
    ioctlsocket(s, FIONBIO, &nonblocking);
    trace("net", "tcp socket %llu listening on %s", (unsigned long long)s, addr_text(ip, port));
    return (NetSocket)s;
}

NetSocket net_tcp_accept(NetSocket listener, uint32_t *from_ip, uint16_t *from_port)
{
    SOCKADDR_IN addr;
    int         addr_len = sizeof(addr);
    SOCKET      s = accept((SOCKET)listener, (SOCKADDR *)&addr, &addr_len);

    if (s == INVALID_SOCKET)
    {
        int code = WSAGetLastError();
        if (code != WSAEWOULDBLOCK)
            set_error("accept", code);
        return NET_INVALID_SOCKET;
    }

    u_long nonblocking = 1;
    ioctlsocket(s, FIONBIO, &nonblocking);
    BOOL on = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));

    if (from_ip)
        *from_ip = ntohl(addr.sin_addr.s_addr);
    if (from_port)
        *from_port = ntohs(addr.sin_port);
    trace("net", "tcp socket %llu accepted from %s", (unsigned long long)s,
          addr_text(ntohl(addr.sin_addr.s_addr), ntohs(addr.sin_port)));
    return (NetSocket)s;
}

int net_tcp_connect_poll(NetSocket s)
{
    fd_set writable, failed;
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    FD_SET((SOCKET)s, &writable);
    FD_SET((SOCKET)s, &failed);

    TIMEVAL tv = { 0, 0 };
    int ready = select(0, NULL, &writable, &failed, &tv);
    if (ready == SOCKET_ERROR)
    {
        set_error("select", WSAGetLastError());
        return -1;
    }
    if (ready == 0)
        return 0;
    if (FD_ISSET((SOCKET)s, &failed))
    {
        int so_error = 0;
        int so_len = sizeof(so_error);
        getsockopt((SOCKET)s, SOL_SOCKET, SO_ERROR, (char *)&so_error, &so_len);
        set_error("connect", so_error);
        return -1;
    }
    trace("net", "tcp %llu connected", (unsigned long long)s);
    return 1;
}

bool net_tcp_send(NetSocket s, const void *buf, int len)
{
    const char *p = (const char *)buf;
    uint32_t    start = net_time_ms();

    while (len > 0)
    {
        int sent = send((SOCKET)s, p, len, 0);
        if (sent == SOCKET_ERROR)
        {
            int code = WSAGetLastError();
            // our packets are small, so a full send buffer is rare and short-lived
            if (code == WSAEWOULDBLOCK && net_time_ms() - start < 1000)
            {
                Sleep(1);
                continue;
            }
            set_error("send", code);
            return false;
        }
        p += sent;
        len -= sent;
    }
    if (trace_on())
    {
        char label[48];
        snprintf(label, sizeof(label), "tcp %llu sent", (unsigned long long)s);
        trace_hex("net", label, buf, (int)(p - (const char *)buf));
    }
    return true;
}

int net_tcp_recv(NetSocket s, void *buf, int cap)
{
    int n = recv((SOCKET)s, (char *)buf, cap, 0);
    if (n == 0)
    {
        snprintf(g_error, sizeof(g_error), "recv: the device closed the connection");
        trace("net", "tcp %llu: closed by the peer", (unsigned long long)s);
        return -1;
    }
    if (n == SOCKET_ERROR)
    {
        int code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK)
            return 0;
        set_error("recv", code);
        return -1;
    }
    if (trace_on())
    {
        char label[48];
        snprintf(label, sizeof(label), "tcp %llu received", (unsigned long long)s);
        trace_hex("net", label, buf, n);
    }
    return n;
}

void net_close(NetSocket s)
{
    if (s != NET_INVALID_SOCKET)
    {
        trace("net", "socket %llu closed", (unsigned long long)s);
        closesocket((SOCKET)s);
    }
}

uint32_t net_time_ms(void)
{
    return (uint32_t)GetTickCount64();
}

void net_sleep_ms(int ms)
{
    Sleep((DWORD)ms);
}

bool net_parse_ip(const char *text, uint32_t *ip)
{
    uint32_t result = 0;
    int      parts = 0;
    const char *p = text;

    while (parts < 4)
    {
        if (*p < '0' || *p > '9')
            return false;

        int value = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9')
        {
            value = value * 10 + (*p - '0');
            if (++digits > 3 || value > 255)
                return false;
            p++;
        }

        result = (result << 8) | (uint32_t)value;
        parts++;

        if (parts < 4)
        {
            if (*p != '.')
                return false;
            p++;
        }
    }

    if (*p != 0)
        return false;

    *ip = result;
    return true;
}

bool net_exe_path(wchar_t *path, int cap)
{
    DWORD len = GetModuleFileNameW(NULL, path, (DWORD)cap);
    return len > 0 && len < (DWORD)cap;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

bool net_parse_mac(const char *text, uint8_t mac[6])
{
    const char *p = text;

    for (int n = 0; n < 6; n++)
    {
        int hi = hex_value(p[0]);
        int lo = (hi < 0) ? -1 : hex_value(p[1]);
        if (hi < 0 || lo < 0)
            return false;
        mac[n] = (uint8_t)(hi * 16 + lo);
        p += 2;

        if (n < 5 && (*p == '-' || *p == ':'))
            p++;
    }
    return *p == 0;
}

void net_mac_to_string(const uint8_t *mac, int len, char *buf, int cap)
{
    buf[0] = 0;
    for (int i = 0; i < len; i++)
    {
        int used = (int)strlen(buf);
        snprintf(buf + used, cap - used, i ? "-%02X" : "%02X", mac[i]);
    }
}

void net_ip_to_string(uint32_t ip, char *buf, int cap)
{
    snprintf(buf, cap, "%u.%u.%u.%u", (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
}
