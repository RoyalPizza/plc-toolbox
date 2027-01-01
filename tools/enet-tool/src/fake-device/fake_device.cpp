// PLC Enet Tool - fake EtherNet/IP device for testing without hardware
//
// Answers on port 44818:
//   UDP  ListIdentity (with the random reply delay real devices use)
//   TCP  RegisterSession / UnRegisterSession / SendRRData with unconnected CIP requests:
//          Get_Attribute_Single  TCP/IP object (0xF5) attributes 1, 2, 3, 5, 6
//                                Ethernet Link object (0xF6) attribute 3 (MAC)
//          Set_Attribute_Single  TCP/IP object attribute 3 (Configuration Control)
//        Anything else gets the CIP error a real device would send.
//   TCP  ListIdentity too, as real devices do
// With --listen it takes one address, so several can run side by side, e.g. on 127.0.0.2 and 127.0.0.3.
// With --request it acts like a device fresh out of the box: no IP, asks for one with BOOTP or DHCP
// (from UDP port 68, every 2 s) until the server answers.
// Settings live in memory while it runs, so 'disable-bootp' followed by 'tcpip' shows the change.
//
// Exit codes: 0 = stopped, 1 = usage error, 2 = runtime error (e.g. port in use)

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

#include "bytes.hpp"
#include "net.hpp"
#include "enip.hpp"
#include "cip.hpp"
#include "bootp.hpp"
#include "trace.hpp"

#define EXIT_OK      0
#define EXIT_USAGE   1
#define EXIT_RUNTIME 2

#define MAX_CLIENTS  16
#define MAX_PENDING  64
#define CLIENT_BUF   2048

// CIP general status codes the device answers with
#define ST_OK                    0x00
#define ST_PATH_UNKNOWN          0x05
#define ST_SERVICE_NOT_SUPPORTED 0x08
#define ST_INVALID_VALUE         0x09
#define ST_NOT_SETTABLE          0x0E
#define ST_DEVICE_STATE_CONFLICT 0x10
#define ST_NOT_ENOUGH_DATA       0x13
#define ST_ATTR_NOT_SUPPORTED    0x14
#define ST_TOO_MUCH_DATA         0x15

// ---------------------------------------------------------------------------------------------
// device state

struct Device
{
    char     name[33];
    uint16_t device_type;
    uint32_t serial;
    uint32_t ip;
    uint32_t mask;
    uint32_t gateway;
    char     hostname[65];
    uint8_t  mac[6];
    uint32_t control;              // Configuration Control (attribute 3)
    bool     protected_mode;
    int      duplicates;
    uint32_t next_session;
    uint32_t listen;               // the PC address it answers on, 0 = all

    // BOOTP/DHCP client (--request)
    int      request;              // 0 none, 1 bootp, 2 dhcp
    uint32_t server;               // where requests go (0xFFFFFFFF = broadcast)
    int      client_state;         // 0 asking, 1 requesting, 2 bound
    uint32_t xid;
    uint32_t next_request_ms;
    uint32_t offer_ip;
    uint32_t offer_server_id;
    bool     decline;              // refuse the first address, as if it were in use
    uint32_t relay;                // giaddr in its requests
};

static Device g_dev;

// ---------------------------------------------------------------------------------------------
// output: timestamped lines on the console, also copied into the trace

static void log_line(const char *fmt, ...)
{
    char    text[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    time_t    now = time(NULL);
    struct tm local;
    localtime_s(&local, &now);
    printf("%02d:%02d:%02d %s\n", local.tm_hour, local.tm_min, local.tm_sec, text);
    fflush(stdout);
    trace("fake", "%s", text);
}

static const char *ip_str(uint32_t ip)
{
    static char buffers[4][16];
    static int  next;
    char       *b = buffers[next++ & 3];
    net_ip_to_string(ip, b, 16);
    return b;
}

static const char *method_upper(int request)
{
    return request == 2 ? "DHCP" : "BOOTP";
}

// ---------------------------------------------------------------------------------------------
// ListIdentity (UDP)

struct Pending
{
    bool     used;
    uint32_t send_ms;
    uint32_t ip;
    uint16_t port;
    uint8_t  data[128];
    int      len;
};

static Pending g_pending[MAX_PENDING];

// The ListIdentity reply, the same over UDP and TCP. Returns its length.
static int build_identity(uint8_t *reply, int cap, const uint8_t context[8])
{
    EnipIdentity id;
    memset(&id, 0, sizeof(id));
    id.encap_version = 1;
    id.reported_ip   = g_dev.ip;
    id.reported_port = ENIP_PORT;
    id.vendor_id     = 1;
    id.device_type   = g_dev.device_type;
    id.product_code  = 0x0041;
    id.rev_major     = 1;
    id.rev_minor     = 4;
    id.status        = 0x0030;
    id.serial        = g_dev.serial;
    id.state         = 3;
    snprintf(id.product_name, sizeof(id.product_name), "%s", g_dev.name);
    return enip_build_list_identity_reply(reply, cap, &id, context);
}

static void on_list_identity(const uint8_t *packet, int len, uint32_t from_ip, uint16_t from_port)
{
    if (len < ENIP_HEADER_SIZE || read_u16_le(packet) != ENIP_CMD_LIST_IDENTITY)
        return;

    int max_delay = read_u16_le(packet + 12);
    if (max_delay == 0)
        max_delay = 2000;
    if (max_delay < 500)
        max_delay = 500;
    int delay = rand() % max_delay;

    uint8_t reply[128];
    int     reply_len = build_identity(reply, sizeof(reply), packet + 12);

    log_line("ListIdentity from %s:%u, replying in %.3f s", ip_str(from_ip), from_port, delay / 1000.0);

    for (int copy = 0; copy < g_dev.duplicates; copy++)
    {
        for (int i = 0; i < MAX_PENDING; i++)
        {
            if (g_pending[i].used)
                continue;
            g_pending[i].used    = true;
            g_pending[i].send_ms = net_time_ms() + (uint32_t)delay;
            g_pending[i].ip      = from_ip;
            g_pending[i].port    = from_port;
            memcpy(g_pending[i].data, reply, reply_len);
            g_pending[i].len     = reply_len;
            break;
        }
    }
}

static void send_pending(NetSocket udp)
{
    uint32_t now = net_time_ms();
    for (int i = 0; i < MAX_PENDING; i++)
    {
        if (g_pending[i].used && (int32_t)(now - g_pending[i].send_ms) >= 0)
        {
            net_udp_send(udp, g_pending[i].ip, g_pending[i].port, g_pending[i].data, g_pending[i].len);
            g_pending[i].used = false;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// CIP (TCP)

// CIP STRING padded to an even length. Returns the bytes written.
static int put_cip_string(uint8_t *p, const char *text)
{
    int n = (int)strlen(text);
    write_u16_le(p, (uint16_t)n);
    memcpy(p + 2, text, n);
    int len = 2 + n;
    if (len & 1)
        p[len++] = 0;
    return len;
}

// Get_Attribute_Single. Writes the value into data and its length into len; returns the CIP status.
static uint8_t get_attribute(int class_id, int instance, int attribute, uint8_t *data, int *len)
{
    *len = 0;
    if (instance != 1)
        return ST_PATH_UNKNOWN;

    if (class_id == CIP_CLASS_TCPIP)
    {
        switch (attribute)
        {
        case CIP_TCPIP_STATUS:
            write_u32_le(data, g_dev.ip ? CIP_STATUS_FROM_BOOTP_DHCP_NV : CIP_STATUS_NOT_CONFIGURED);
            *len = 4;
            return ST_OK;
        case CIP_TCPIP_CAPABILITY:
            write_u32_le(data, CIP_CAP_BOOTP_CLIENT | CIP_CAP_DHCP_CLIENT | CIP_CAP_SETTABLE | CIP_CAP_ACD);
            *len = 4;
            return ST_OK;
        case CIP_TCPIP_CONTROL:
            write_u32_le(data, g_dev.control);
            *len = 4;
            return ST_OK;
        case 4:   // physical link object: path to Ethernet Link instance 1
            write_u16_le(data, 2);
            data[2] = 0x20; data[3] = 0xF6; data[4] = 0x24; data[5] = 0x01;
            *len = 6;
            return ST_OK;
        case CIP_TCPIP_INTERFACE_CONFIG:
            write_u32_le(data + 0, g_dev.ip);
            write_u32_le(data + 4, g_dev.mask);
            write_u32_le(data + 8, g_dev.gateway);
            write_u32_le(data + 12, 0);
            write_u32_le(data + 16, 0);
            *len = 20 + put_cip_string(data + 20, "");
            return ST_OK;
        case CIP_TCPIP_HOSTNAME:
            *len = put_cip_string(data, g_dev.hostname);
            return ST_OK;
        }
        return ST_ATTR_NOT_SUPPORTED;
    }

    if (class_id == CIP_CLASS_ETHERNET_LINK)
    {
        if (attribute == CIP_ELINK_MAC)
        {
            memcpy(data, g_dev.mac, 6);
            *len = 6;
            return ST_OK;
        }
        return ST_ATTR_NOT_SUPPORTED;
    }

    return ST_PATH_UNKNOWN;
}

static uint8_t set_attribute(int class_id, int instance, int attribute, const uint8_t *data, int len)
{
    if (class_id != CIP_CLASS_TCPIP || instance != 1)
        return ST_PATH_UNKNOWN;
    if (attribute != CIP_TCPIP_CONTROL)
        return (attribute == 1 || attribute == 2 || attribute == 4) ? ST_NOT_SETTABLE : ST_ATTR_NOT_SUPPORTED;
    if (len < 4)
        return ST_NOT_ENOUGH_DATA;
    if (len > 4)
        return ST_TOO_MUCH_DATA;

    uint32_t value = read_u32_le(data);
    if ((value & CIP_CONTROL_METHOD_MASK) > CIP_CONTROL_DHCP)
        return ST_INVALID_VALUE;
    if (g_dev.protected_mode)
        return ST_DEVICE_STATE_CONFLICT;
    g_dev.control = value;
    return ST_OK;
}

// Handles one encapsulation packet from a client. Returns the reply length (0 = no reply).
static int on_tcp_packet(const uint8_t *packet, int len, uint8_t *reply, int cap)
{
    EnipHeader h;
    enip_read_header(packet, &h);

    if (h.command == ENIP_CMD_REGISTER_SESSION)
    {
        g_dev.next_session++;
        log_line("  RegisterSession -> session 0x%08X", g_dev.next_session);
        enip_write_header(reply, ENIP_CMD_REGISTER_SESSION, 4, g_dev.next_session);
        memcpy(reply + 12, packet + 12, 8);
        memcpy(reply + ENIP_HEADER_SIZE, packet + ENIP_HEADER_SIZE, (len >= ENIP_HEADER_SIZE + 4) ? 4 : 0);
        if (len < ENIP_HEADER_SIZE + 4)
            write_u16_le(reply + ENIP_HEADER_SIZE, 1);
        return ENIP_HEADER_SIZE + 4;
    }

    if (h.command == ENIP_CMD_LIST_IDENTITY)
    {
        log_line("  ListIdentity over TCP");
        return build_identity(reply, cap, packet + 12);
    }

    if (h.command == ENIP_CMD_UNREGISTER_SESSION)
    {
        log_line("  UnRegisterSession");
        return 0;
    }

    if (h.command == ENIP_CMD_SEND_RR_DATA)
    {
        CipRequest request;
        if (!cip_parse_request(packet, len, &request))
        {
            // no usable unconnected data item: encapsulation status "incorrect data"
            enip_write_header(reply, h.command, 0, h.session);
            write_u32_le(reply + 8, 0x0003);
            memcpy(reply + 12, packet + 12, 8);
            return ENIP_HEADER_SIZE;
        }

        uint8_t data[256];
        int     data_len = 0;
        uint8_t status;

        if (request.class_id < 0 || request.instance < 0)
            status = ST_PATH_UNKNOWN;
        else if (request.service == CIP_SERVICE_GET_ATTRIBUTE_SINGLE && request.attribute >= 0)
            status = get_attribute(request.class_id, request.instance, request.attribute, data, &data_len);
        else if (request.service == CIP_SERVICE_SET_ATTRIBUTE_SINGLE && request.attribute >= 0)
        {
            status = set_attribute(request.class_id, request.instance, request.attribute, request.data, request.data_len);
            char hex[64] = "";
            for (int i = 0; i < request.data_len && i < 16; i++)
                snprintf(hex + i * 2, sizeof(hex) - i * 2, "%02x", request.data[i]);
            log_line("  Set 0x%02X/%d/%d = %s -> status 0x%02X (Configuration Control now 0x%08X)", request.class_id,
                     request.instance, request.attribute, hex, status, g_dev.control);
        }
        else
            status = ST_SERVICE_NOT_SUPPORTED;

        return cip_build_reply(reply, cap, &request, status, data, data_len);
    }

    // anything else: encapsulation status "invalid command"
    enip_write_header(reply, h.command, 0, h.session);
    write_u32_le(reply + 8, 0x0001);
    memcpy(reply + 12, packet + 12, 8);
    return ENIP_HEADER_SIZE;
}

struct Client
{
    NetSocket sock;
    uint8_t   buf[CLIENT_BUF];
    int       len;
};

static Client g_clients[MAX_CLIENTS];

static void close_client(Client *c)
{
    log_line("TCP connection closed");
    net_close(c->sock);
    c->sock = NET_INVALID_SOCKET;
    c->len = 0;
}

static void poll_tcp(NetSocket listener)
{
    for (;;)
    {
        uint32_t  from_ip;
        uint16_t  from_port;
        NetSocket s = net_tcp_accept(listener, &from_ip, &from_port);
        if (s == NET_INVALID_SOCKET)
            break;

        int i = 0;
        while (i < MAX_CLIENTS && g_clients[i].sock != NET_INVALID_SOCKET)
            i++;
        if (i == MAX_CLIENTS)
        {
            log_line("TCP connection from %s:%u refused: too many connections", ip_str(from_ip), from_port);
            net_close(s);
            continue;
        }
        g_clients[i].sock = s;
        g_clients[i].len = 0;
        log_line("TCP connection from %s:%u", ip_str(from_ip), from_port);
    }

    for (int i = 0; i < MAX_CLIENTS; i++)
    {
        Client *c = &g_clients[i];
        if (c->sock == NET_INVALID_SOCKET)
            continue;

        int got = net_tcp_recv(c->sock, c->buf + c->len, CLIENT_BUF - c->len);
        if (got < 0 || (got == 0 && c->len == CLIENT_BUF))
        {
            close_client(c);
            continue;
        }
        c->len += got;

        // handle every complete encapsulation packet
        while (c->len >= ENIP_HEADER_SIZE)
        {
            int need = ENIP_HEADER_SIZE + read_u16_le(c->buf + 2);
            if (need > CLIENT_BUF)
            {
                close_client(c);
                break;
            }
            if (c->len < need)
                break;

            uint8_t reply[600];
            int     reply_len = on_tcp_packet(c->buf, need, reply, sizeof(reply));
            if (reply_len > 0)
                net_tcp_send(c->sock, reply, reply_len);

            memmove(c->buf, c->buf + need, c->len - need);
            c->len -= need;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// BOOTP/DHCP client (--request)

static void client_tick(NetSocket sock)
{
    if (g_dev.client_state == 2 || (int32_t)(net_time_ms() - g_dev.next_request_ms) < 0)
        return;

    uint8_t packet[BOOTP_MAX_SIZE];
    int     len;
    const char *kind;

    if (g_dev.client_state == 0)
    {
        int type = (g_dev.request == 2) ? DHCP_DISCOVER : BOOTP_PLAIN;
        len = bootp_build_request(packet, sizeof(packet), g_dev.mac, g_dev.xid, type, 0, 0, "FAK");
        kind = (g_dev.request == 2) ? "DISCOVER" : "BOOTP";
    }
    else
    {
        len = bootp_build_request(packet, sizeof(packet), g_dev.mac, g_dev.xid, DHCP_REQUEST, g_dev.offer_ip,
                                  g_dev.offer_server_id, "FAK");
        kind = "REQUEST";
    }

    write_u32_be(packet + 24, g_dev.relay);
    net_udp_send(sock, g_dev.server, BOOTP_SERVER_PORT, packet, len);
    log_line("sent %s to %s:%d", kind, ip_str(g_dev.server), BOOTP_SERVER_PORT);
    g_dev.next_request_ms = net_time_ms() + 2000;
}

// Says the address is taken, as a device does when its conflict check finds another one, then starts over.
static void client_decline(NetSocket sock, const BootpPacket *ack)
{
    uint8_t packet[BOOTP_MAX_SIZE];
    int     len = bootp_build_request(packet, sizeof(packet), g_dev.mac, g_dev.xid, DHCP_DECLINE, ack->yiaddr,
                                      ack->server_id, "FAK");
    net_udp_send(sock, g_dev.server, BOOTP_SERVER_PORT, packet, len);
    log_line("sent DECLINE: %s is in use", ip_str(ack->yiaddr));
    g_dev.decline         = false;
    g_dev.client_state    = 0;
    g_dev.next_request_ms = net_time_ms() + 2000;
}

static void client_reply(NetSocket sock, const uint8_t *packet, int len, uint32_t from_ip)
{
    BootpPacket r;
    if (!bootp_parse(packet, len, &r) || r.op != BOOTP_OP_REPLY || r.xid != g_dev.xid ||
        memcmp(r.mac, g_dev.mac, 6) != 0 || g_dev.client_state == 2)
        return;
    if (g_dev.server != 0xFFFFFFFF && from_ip != g_dev.server && r.server_id != g_dev.server)
        return;

    log_line("got %s from %s: %s", r.dhcp_type ? bootp_type_name(r.dhcp_type, r.op) + 4 : "BOOTREPLY", ip_str(from_ip),
             ip_str(r.yiaddr));

    if (r.dhcp_type == DHCP_OFFER && g_dev.client_state == 0)
    {
        g_dev.offer_ip        = r.yiaddr;
        g_dev.offer_server_id = r.server_id;
        g_dev.client_state    = 1;
        g_dev.next_request_ms = net_time_ms();
    }
    else if (r.dhcp_type == DHCP_ACK && g_dev.decline)
    {
        client_decline(sock, &r);
    }
    else if (r.dhcp_type == BOOTP_PLAIN || r.dhcp_type == DHCP_ACK)
    {
        g_dev.ip           = r.yiaddr;
        g_dev.mask         = r.mask;
        g_dev.gateway      = r.router;
        g_dev.client_state = 2;
        log_line("configured: IP %s, mask %s, gateway %s (still %s until someone disables it)", ip_str(g_dev.ip),
                 ip_str(g_dev.mask), ip_str(g_dev.gateway), method_upper(g_dev.request));
    }
    else if (r.dhcp_type == DHCP_NAK)
    {
        g_dev.client_state    = 0;
        g_dev.xid             = (uint32_t)rand() << 16 ^ (uint32_t)rand();
        g_dev.next_request_ms = net_time_ms() + 2000;
    }
}

// ---------------------------------------------------------------------------------------------
// command line

static void print_usage(void)
{
    printf("PLC Enet Tool fake device: pretends to be an Allen-Bradley EtherNet/IP device for testing.\n");
    printf("\n");
    printf("usage: plc_enet_fake_device [options]\n");
    printf("\n");
    printf("  --name <text>        product name, max 32 chars (default \"Fake 843ES Encoder\")\n");
    printf("  --type <n>           CIP device type, e.g. 0x22 encoder, 0x0C adapter (default 0x22)\n");
    printf("  --serial <n>         serial number (default 0x0012AB34)\n");
    printf("  --ip <ip>            IP the device reports as its own (default 192.168.1.50)\n");
    printf("  --mask <mask>        (default 255.255.255.0)\n");
    printf("  --gateway <ip>       (default 0.0.0.0)\n");
    printf("  --hostname <text>    (default empty)\n");
    printf("  --mac <mac>          (default 00-00-BC-12-34-56)\n");
    printf("  --config <m>         starting method: static, bootp or dhcp (default bootp)\n");
    printf("  --protected          refuse Set_Attribute_Single (device state conflict), like an 843ES with I/O running\n");
    printf("  --duplicates <n>     replies per ListIdentity, to test de-duplication (default 1)\n");
    printf("  --request <m>        bootp or dhcp: start with no IP and ask for one\n");
    printf("  --server <ip>        with --request: server to ask (255.255.255.255 = broadcast; a home router may answer too)\n");
    printf("  --decline            with --request dhcp: refuse the first address, as if it were in use\n");
    printf("  --relay <ip>         with --request: requests say they came through this relay agent\n");
    printf("  --listen <ip>        PC address to answer on (default 127.0.0.1); several can run on 127.0.0.2, ...\n");
    printf("                       0.0.0.0: the real network too, where other people's tools will find it\n");
    printf("  help                 show this help\n");
    printf("\n");
    printf("Then, from another terminal (--nic loopback stays on this PC):\n");
    printf("  plc_enet_tool_cli discover --nic loopback\n");
    printf("  plc_enet_tool_cli tcpip --ip 127.0.0.1\n");
    printf("  plc_enet_tool_cli disable-bootp --ip 127.0.0.1\n");
    printf("  plc_enet_tool_cli bootp-server --nic loopback --assign 00-00-BC-12-34-56=127.0.0.2   (with --request)\n");
}

static bool parse_number(const char *text, long min, long max, long *out)
{
    char *end = NULL;
    long  value = strtol(text, &end, 0);
    if (end == text || *end != 0 || value < min || value > max)
        return false;
    *out = value;
    return true;
}

static bool parse_method(const char *text, int *method)
{
    if (strcmp(text, "static") == 0)
        *method = CIP_CONTROL_STATIC;
    else if (strcmp(text, "bootp") == 0)
        *method = CIP_CONTROL_BOOTP;
    else if (strcmp(text, "dhcp") == 0)
        *method = CIP_CONTROL_DHCP;
    else
        return false;
    return true;
}

#define SHOWED_HELP -1

// Returns EXIT_OK to run, SHOWED_HELP, or an exit code.
static int parse_args(int argc, char **argv)
{
    snprintf(g_dev.name, sizeof(g_dev.name), "Fake 843ES Encoder");
    g_dev.device_type  = 0x22;
    g_dev.serial       = 0x0012AB34;
    g_dev.listen       = 0x7F000001; // not on the real network unless asked
    g_dev.ip           = 0xC0A80132;
    g_dev.mask         = 0xFFFFFF00;
    g_dev.control      = CIP_CONTROL_BOOTP;
    g_dev.duplicates   = 1;
    g_dev.next_session = 0x1000;
    const uint8_t mac[6] = { 0x00, 0x00, 0xBC, 0x12, 0x34, 0x56 };
    memcpy(g_dev.mac, mac, 6);

    bool have_server = false;

    for (int i = 1; i < argc; i++)
    {
        const char *arg = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;
        long        n;
        int         method;

        if (strcmp(arg, "help") == 0 || strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0)
        {
            print_usage();
            return SHOWED_HELP;
        }
        if (strcmp(arg, "--protected") == 0)
        {
            g_dev.protected_mode = true;
            continue;
        }
        if (strcmp(arg, "--decline") == 0)
        {
            g_dev.decline = true;
            continue;
        }

        if (!value)
        {
            printf("error: %s needs a value\n", arg);
            return EXIT_USAGE;
        }
        i++;

        if (strcmp(arg, "--name") == 0)
            snprintf(g_dev.name, sizeof(g_dev.name), "%s", value);
        else if (strcmp(arg, "--type") == 0 && parse_number(value, 0, 0xFFFF, &n))
            g_dev.device_type = (uint16_t)n;
        else if (strcmp(arg, "--serial") == 0 && parse_number(value, 0, 0x7FFFFFFF, &n))
            g_dev.serial = (uint32_t)n;
        else if (strcmp(arg, "--ip") == 0 && net_parse_ip(value, &g_dev.ip))
            ;
        else if (strcmp(arg, "--mask") == 0 && net_parse_ip(value, &g_dev.mask))
            ;
        else if (strcmp(arg, "--gateway") == 0 && net_parse_ip(value, &g_dev.gateway))
            ;
        else if (strcmp(arg, "--hostname") == 0)
            snprintf(g_dev.hostname, sizeof(g_dev.hostname), "%s", value);
        else if (strcmp(arg, "--mac") == 0 && net_parse_mac(value, g_dev.mac))
            ;
        else if (strcmp(arg, "--config") == 0 && parse_method(value, &method))
            g_dev.control = (uint32_t)method;
        else if (strcmp(arg, "--duplicates") == 0 && parse_number(value, 1, 10, &n))
            g_dev.duplicates = (int)n;
        else if (strcmp(arg, "--request") == 0 && (strcmp(value, "bootp") == 0 || strcmp(value, "dhcp") == 0))
            g_dev.request = (value[0] == 'd') ? 2 : 1;
        else if (strcmp(arg, "--server") == 0 && net_parse_ip(value, &g_dev.server))
            have_server = true;
        else if (strcmp(arg, "--relay") == 0 && net_parse_ip(value, &g_dev.relay))
            ;
        else if (strcmp(arg, "--listen") == 0 && net_parse_ip(value, &g_dev.listen))
            ;
        else
        {
            printf("error: %s %s is not valid (see 'help')\n", arg, value);
            return EXIT_USAGE;
        }
    }

    if (g_dev.request && !have_server)
    {
        printf("error: --request needs --server (the PC's IP, or 255.255.255.255 to broadcast)\n");
        return EXIT_USAGE;
    }

    if (g_dev.request)
    {
        // out of the box: no address yet, asking with the chosen method
        g_dev.ip = g_dev.mask = g_dev.gateway = 0;
        g_dev.control = (g_dev.request == 2) ? CIP_CONTROL_DHCP : CIP_CONTROL_BOOTP;
        g_dev.xid = (uint32_t)rand() << 16 ^ (uint32_t)rand();
    }
    return EXIT_OK;
}

int main(int argc, char **argv)
{
    trace_open_next_to_exe("plc_enet_fake_device");
    srand((unsigned)time(NULL) ^ net_time_ms());

    int result = parse_args(argc, argv);
    if (result != EXIT_OK)
    {
        trace_close();
        return (result == SHOWED_HELP) ? EXIT_OK : result;
    }

    if (!net_init())
    {
        printf("error: %s\n", net_last_error());
        return EXIT_RUNTIME;
    }

    for (int i = 0; i < MAX_CLIENTS; i++)
        g_clients[i].sock = NET_INVALID_SOCKET;

    // no address reuse: a second copy fails loudly instead of sharing the port
    NetSocket udp = net_udp_open(g_dev.listen, ENIP_PORT, false);
    NetSocket listener = (udp != NET_INVALID_SOCKET) ? net_tcp_listen(g_dev.listen, ENIP_PORT) : NET_INVALID_SOCKET;
    if (udp == NET_INVALID_SOCKET || listener == NET_INVALID_SOCKET)
    {
        printf("error: can't use port %d: %s\n", ENIP_PORT, net_last_error());
        printf("hint: another fake device (or other EtherNet/IP software) may already be running.\n");
        net_close(udp);
        net_shutdown();
        trace_close();
        return EXIT_RUNTIME;
    }

    NetSocket dhcp = NET_INVALID_SOCKET;
    if (g_dev.request)
    {
        dhcp = net_udp_open(g_dev.listen, BOOTP_CLIENT_PORT, true);
        if (dhcp == NET_INVALID_SOCKET)
        {
            printf("error: can't use port %d: %s\n", BOOTP_CLIENT_PORT, net_last_error());
            printf("hint: bootp-probe or another fake device may be using it.\n");
            net_close(udp);
            net_close(listener);
            net_shutdown();
            trace_close();
            return EXIT_RUNTIME;
        }
        char mac[20];
        net_mac_to_string(g_dev.mac, 6, mac, sizeof(mac));
        log_line("fake device '%s' MAC %s: no IP yet, asking %s with %s. Answers CIP on TCP %d. Ctrl+C to stop.",
                 g_dev.name, mac, ip_str(g_dev.server), method_upper(g_dev.request), ENIP_PORT);
    }
    else
    {
        log_line("fake device '%s' on UDP+TCP %d, reports IP %s, config %s%s. Ctrl+C to stop.", g_dev.name, ENIP_PORT,
                 ip_str(g_dev.ip), g_dev.control == CIP_CONTROL_STATIC ? "static" : g_dev.control == CIP_CONTROL_DHCP ? "dhcp" : "bootp",
                 g_dev.protected_mode ? ", protected" : "");
    }

    for (;;)
    {
        uint8_t  packet[1500];
        uint32_t from_ip;
        uint16_t from_port;
        int      got;

        while ((got = net_udp_recv(udp, packet, sizeof(packet), &from_ip, &from_port)) > 0)
            on_list_identity(packet, got, from_ip, from_port);
        send_pending(udp);

        poll_tcp(listener);

        if (dhcp != NET_INVALID_SOCKET)
        {
            client_tick(dhcp);
            while ((got = net_udp_recv(dhcp, packet, sizeof(packet), &from_ip, &from_port)) > 0)
                client_reply(dhcp, packet, got, from_ip);
        }

        net_sleep_ms(2);
    }
}
