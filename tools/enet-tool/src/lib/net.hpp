// PLC Enet Tool - network layer
//
// The only part of the library that talks to Winsock / IP Helper.
// IP addresses are uint32_t in host order: 192.168.1.10 == 0xC0A8010A.

#ifndef NET_HPP
#define NET_HPP

#include <stdint.h>

typedef uintptr_t NetSocket;                       // same size as a Winsock SOCKET
#define NET_INVALID_SOCKET ((NetSocket)~(uintptr_t)0)

#define NET_MAX_ADAPTERS 64

// One entry per IPv4 address on an up adapter. An adapter with two addresses shows up twice.
struct NetAdapter
{
    int      index;                // position in the list, used by --nic
    char     name[128];            // friendly name, e.g. "Ethernet"
    char     description[256];     // driver description
    char     guid[64];             // "{...}" adapter GUID, used to open it with Npcap
    uint32_t ip;
    uint32_t mask;
    uint32_t gateway;              // 0 if none
    uint8_t  mac[8];
    int      mac_len;
};

bool net_init(void);
void net_shutdown(void);

// Returns the number of adapters written to out, or -1 on error.
int net_list_adapters(NetAdapter *out, int max);

// UDP socket bound to local_ip:local_port (port 0 = any). Non-blocking.
// Returns NET_INVALID_SOCKET on error.
NetSocket net_udp_open(uint32_t local_ip, uint16_t local_port, bool broadcast);

// Returns bytes sent, or -1 on error.
int net_udp_send(NetSocket s, uint32_t ip, uint16_t port, const void *buf, int len);

// Non-blocking. Returns bytes received, 0 if nothing is waiting, -1 on error.
int net_udp_recv(NetSocket s, void *buf, int cap, uint32_t *from_ip, uint16_t *from_port);

// Non-blocking TCP. Start a connect, poll it until it's done, then send / receive.
// Returns NET_INVALID_SOCKET on an immediate error.
NetSocket net_tcp_connect_start(uint32_t ip, uint16_t port);

// 1 = connected, 0 = still connecting, -1 = failed (see net_last_error)
int net_tcp_connect_poll(NetSocket s);

// Non-blocking TCP server side (used by the fake device): listen, then accept until it returns
// NET_INVALID_SOCKET (nothing waiting). Accepted sockets are non-blocking.
NetSocket net_tcp_listen(uint32_t ip, uint16_t port);
NetSocket net_tcp_accept(NetSocket listener, uint32_t *from_ip, uint16_t *from_port);

// Sends all len bytes (waits briefly if the send buffer is full). False on error.
bool net_tcp_send(NetSocket s, const void *buf, int len);

// Non-blocking. Returns bytes received, 0 if nothing is waiting, -1 on error or if the peer closed.
int net_tcp_recv(NetSocket s, void *buf, int cap);

void net_close(NetSocket s);

uint32_t net_time_ms(void);
void     net_sleep_ms(int ms);

// "a.b.c.d" <-> uint32_t. net_ip_to_string needs a buffer of at least 16 chars.
bool net_parse_ip(const char *text, uint32_t *ip);

// This PC talking to itself (127.0.0.1), for testing with the fake device. Never touches a real network.
#define NET_LOOPBACK_IP 0x7F000001
void net_loopback_adapter(NetAdapter *out);

// Where to send a broadcast from this adapter: 255.255.255.255, or 127.255.255.255 on loopback.
uint32_t net_broadcast_ip(uint32_t nic_ip);

// A real subnet mask: ones, then zeros, and not empty.
bool net_is_mask(uint32_t mask);

// An address a device can have: not 0.x, 127.x (except on loopback), multicast, or the first or last of its subnet.
bool net_is_host_ip(uint32_t ip, uint32_t mask, uint32_t nic_ip);
void net_ip_to_string(uint32_t ip, char *buf, int cap);

// MAC text: parses "00-00-BC-12-34-56", "00:00:bc:12:34:56" or "0000BC123456";
// formats as "00-00-BC-12-34-56" (buffer of at least 18 chars; len 0..8 bytes).
bool net_parse_mac(const char *text, uint8_t mac[6]);
void net_mac_to_string(const uint8_t *mac, int len, char *buf, int cap);

// Full path of the running exe (GetModuleFileNameW). False if it doesn't fit.
bool net_exe_path(wchar_t *path, int cap);

// Text of the last error from any net_ function.
const char *net_last_error(void);

#endif
