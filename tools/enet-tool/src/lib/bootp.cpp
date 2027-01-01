// PLC Enet Tool - BOOTP/DHCP packets, server and probe

#include <string.h>
#include <stdio.h>

#include "bytes.hpp"
#include "net.hpp"
#include "bootp.hpp"
#include "trace.hpp"

// BOOTP header (RFC 951 / 2131), big-endian
//    0  u8   op (1 request, 2 reply)
//    1  u8   htype (1 = Ethernet)
//    2  u8   hlen (6)
//    3  u8   hops
//    4  u32  xid
//    8  u16  secs
//   10  u16  flags (0x8000 = broadcast)
//   12  u32  ciaddr   client IP (if it already has one)
//   16  u32  yiaddr   "your" IP, given by the server
//   20  u32  siaddr   next server IP
//   24  u32  giaddr   relay agent IP
//   28  16   chaddr   client MAC (first 6 bytes)
//   44  64   sname
//  108  128  file
//  236  4    magic cookie 99.130.83.99, then options (code, length, data), 255 = end, 0 = pad

#define MAGIC_COOKIE 0x63825363

#define OPT_PAD          0
#define OPT_MASK         1
#define OPT_ROUTER       3
#define OPT_HOSTNAME     12
#define OPT_REQUESTED_IP 50
#define OPT_LEASE        51
#define OPT_OVERLOAD     52
#define OPT_MSG_TYPE     53
#define OPT_SERVER_ID    54
#define OPT_VENDOR_CLASS 60
#define OPT_END          255

static void copy_option_text(const uint8_t *p, int len, char *out, int cap)
{
    int n = (len < cap - 1) ? len : cap - 1;
    for (int i = 0; i < n; i++)
        out[i] = (p[i] >= 32 && p[i] < 127) ? (char)p[i] : '?';
    out[n] = 0;
}

bool bootp_parse(const uint8_t *buf, int len, BootpPacket *out)
{
    memset(out, 0, sizeof(*out));

    if (len < BOOTP_FIXED_SIZE)
        return false;
    if (buf[0] != BOOTP_OP_REQUEST && buf[0] != BOOTP_OP_REPLY)
        return false;
    if (buf[1] != 1 || buf[2] != 6)
        return false;

    out->op     = buf[0];
    out->xid    = read_u32_be(buf + 4);
    out->secs   = read_u16_be(buf + 8);
    out->flags  = read_u16_be(buf + 10);
    out->ciaddr = read_u32_be(buf + 12);
    out->yiaddr = read_u32_be(buf + 16);
    out->siaddr = read_u32_be(buf + 20);
    out->giaddr = read_u32_be(buf + 24);
    memcpy(out->mac, buf + 28, 6);

    // no cookie: plain BOOTP with an empty or RFC 951 vendor area
    if (len < BOOTP_FIXED_SIZE + 4 || read_u32_be(buf + BOOTP_FIXED_SIZE) != MAGIC_COOKIE)
        return true;

    int at = BOOTP_FIXED_SIZE + 4;
    while (at < len)
    {
        int code = buf[at++];
        if (code == OPT_PAD)
            continue;
        if (code == OPT_END)
            break;
        if (at >= len)
            return false;
        int n = buf[at++];
        if (at + n > len)
            return false;

        const uint8_t *v = buf + at;
        switch (code)
        {
        case OPT_MSG_TYPE:     if (n >= 1) out->dhcp_type    = v[0];                 break;
        case OPT_REQUESTED_IP: if (n >= 4) out->requested_ip = read_u32_be(v);       break;
        case OPT_SERVER_ID:    if (n >= 4) out->server_id    = read_u32_be(v);       break;
        case OPT_MASK:         if (n >= 4) out->mask         = read_u32_be(v);       break;
        case OPT_ROUTER:       if (n >= 4) out->router       = read_u32_be(v);       break;
        case OPT_LEASE:        if (n >= 4) out->lease_s      = read_u32_be(v);       break;
        case OPT_HOSTNAME:     copy_option_text(v, n, out->hostname, sizeof(out->hostname));         break;
        case OPT_VENDOR_CLASS: copy_option_text(v, n, out->vendor_class, sizeof(out->vendor_class)); break;
        }
        at += n;
    }
    return true;
}

// Writes the fixed header shared by requests and replies. Returns the offset of the first option.
static int write_header(uint8_t *buf, uint8_t op, uint32_t xid, uint16_t flags, uint32_t ciaddr,
                        uint32_t yiaddr, uint32_t siaddr, uint32_t giaddr, const uint8_t mac[6])
{
    memset(buf, 0, BOOTP_MIN_SIZE);
    buf[0] = op;
    buf[1] = 1;
    buf[2] = 6;
    write_u32_be(buf + 4, xid);
    write_u16_be(buf + 10, flags);
    write_u32_be(buf + 12, ciaddr);
    write_u32_be(buf + 16, yiaddr);
    write_u32_be(buf + 20, siaddr);
    write_u32_be(buf + 24, giaddr);
    memcpy(buf + 28, mac, 6);
    write_u32_be(buf + BOOTP_FIXED_SIZE, MAGIC_COOKIE);
    return BOOTP_FIXED_SIZE + 4;
}

static int put_u8_option(uint8_t *buf, int at, uint8_t code, uint8_t value)
{
    buf[at] = code;
    buf[at + 1] = 1;
    buf[at + 2] = value;
    return at + 3;
}

static int put_u32_option(uint8_t *buf, int at, uint8_t code, uint32_t value)
{
    buf[at] = code;
    buf[at + 1] = 4;
    write_u32_be(buf + at + 2, value);
    return at + 6;
}

int bootp_build_reply(uint8_t *buf, int cap, const BootpPacket *request, int reply_type,
                      uint32_t your_ip, uint32_t server_ip, uint32_t mask, uint32_t gateway)
{
    if (cap < BOOTP_MIN_SIZE)
        return 0;

    bool nak = (reply_type == DHCP_NAK);
    int  at = write_header(buf, BOOTP_OP_REPLY, request->xid, request->flags, 0,
                           nak ? 0 : your_ip, nak ? 0 : server_ip, request->giaddr, request->mac);

    if (reply_type != BOOTP_PLAIN)
    {
        at = put_u8_option(buf, at, OPT_MSG_TYPE, (uint8_t)reply_type);
        at = put_u32_option(buf, at, OPT_SERVER_ID, server_ip);
    }
    if (!nak)
    {
        if (reply_type != BOOTP_PLAIN)
            at = put_u32_option(buf, at, OPT_LEASE, 0xFFFFFFFF);  // infinite: no renewals to go wrong
        at = put_u32_option(buf, at, OPT_MASK, mask);
        if (gateway)
            at = put_u32_option(buf, at, OPT_ROUTER, gateway);
    }
    buf[at++] = OPT_END;

    return (at < BOOTP_MIN_SIZE) ? BOOTP_MIN_SIZE : at;
}

int bootp_build_request(uint8_t *buf, int cap, const uint8_t mac[6], uint32_t xid, int dhcp_type,
                        uint32_t requested_ip, uint32_t server_id, const char *vendor_class)
{
    if (cap < BOOTP_MIN_SIZE)
        return 0;

    int at = write_header(buf, BOOTP_OP_REQUEST, xid, BOOTP_FLAG_BROADCAST, 0, 0, 0, 0, mac);

    if (dhcp_type != BOOTP_PLAIN)
    {
        at = put_u8_option(buf, at, OPT_MSG_TYPE, (uint8_t)dhcp_type);
        if (requested_ip)
            at = put_u32_option(buf, at, OPT_REQUESTED_IP, requested_ip);
        if (server_id)
            at = put_u32_option(buf, at, OPT_SERVER_ID, server_id);
        if (vendor_class)
        {
            int n = (int)strlen(vendor_class);
            if (n > 32)
                n = 32;
            buf[at] = OPT_VENDOR_CLASS;
            buf[at + 1] = (uint8_t)n;
            memcpy(buf + at + 2, vendor_class, n);
            at += 2 + n;
        }
    }
    buf[at++] = OPT_END;

    return (at < BOOTP_MIN_SIZE) ? BOOTP_MIN_SIZE : at;
}

const char *bootp_type_name(int dhcp_type, uint8_t op)
{
    switch (dhcp_type)
    {
    case BOOTP_PLAIN:   return (op == BOOTP_OP_REPLY) ? "BOOTREPLY" : "BOOTREQUEST";
    case DHCP_DISCOVER: return "DHCPDISCOVER";
    case DHCP_OFFER:    return "DHCPOFFER";
    case DHCP_REQUEST:  return "DHCPREQUEST";
    case DHCP_DECLINE:  return "DHCPDECLINE";
    case DHCP_ACK:      return "DHCPACK";
    case DHCP_NAK:      return "DHCPNAK";
    case DHCP_RELEASE:  return "DHCPRELEASE";
    case DHCP_INFORM:   return "DHCPINFORM";
    }
    return "DHCP (unknown type)";
}

// ---------------------------------------------------------------------------------------------
// probe

static bool probe_send(BootpProbe *p)
{
    uint8_t packet[BOOTP_MAX_SIZE];
    int     len;

    if (p->send_bootp)
    {
        len = bootp_build_request(packet, sizeof(packet), p->mac, p->xid_bootp, BOOTP_PLAIN, 0, 0, NULL);
        if (net_udp_send(p->sock, p->broadcast_ip, BOOTP_SERVER_PORT, packet, len) != len)
        {
            snprintf(p->error, sizeof(p->error), "%s", net_last_error());
            return false;
        }
    }
    if (p->send_dhcp)
    {
        len = bootp_build_request(packet, sizeof(packet), p->mac, p->xid_dhcp, DHCP_DISCOVER, 0, 0, NULL);
        if (net_udp_send(p->sock, p->broadcast_ip, BOOTP_SERVER_PORT, packet, len) != len)
        {
            snprintf(p->error, sizeof(p->error), "%s", net_last_error());
            return false;
        }
    }
    return true;
}

bool bootp_probe_start(BootpProbe *p, uint32_t nic_ip, const uint8_t mac[6], bool send_bootp, bool send_dhcp, int timeout_ms)
{
    memset(p, 0, sizeof(*p));
    p->sock       = NET_INVALID_SOCKET;
    p->broadcast_ip = net_broadcast_ip(nic_ip);
    p->send_bootp = send_bootp;
    p->send_dhcp  = send_dhcp;
    p->timeout_ms = (uint32_t)timeout_ms;
    memcpy(p->mac, mac, 6);

    // transaction ids only need to differ from other clients'
    p->xid_bootp = net_time_ms() * 2654435761u;
    p->xid_dhcp  = p->xid_bootp ^ 0x5A5A5A5A;

    p->sock = net_udp_open(nic_ip, BOOTP_CLIENT_PORT, true);
    if (p->sock == NET_INVALID_SOCKET)
    {
        snprintf(p->error, sizeof(p->error), "%s", net_last_error());
        return false;
    }

    p->start_ms = net_time_ms();
    {
        char mac_text[20];
        net_mac_to_string(mac, 6, mac_text, sizeof(mac_text));
        trace("bootp", "probe start as %s: bootp %d, dhcp %d, xids 0x%08X / 0x%08X, timeout %d ms", mac_text, send_bootp,
              send_dhcp, p->xid_bootp, p->xid_dhcp, timeout_ms);
    }
    if (!probe_send(p))
    {
        bootp_probe_stop(p);
        return false;
    }
    return true;
}

bool bootp_probe_poll(BootpProbe *p)
{
    if (p->sock == NET_INVALID_SOCKET)
        return false;

    uint32_t elapsed = net_time_ms() - p->start_ms;

    if (!p->resent && elapsed >= BOOTP_PROBE_RESEND_MS && elapsed < p->timeout_ms)
    {
        p->resent = true;
        if (!probe_send(p))
            return false;
    }

    for (;;)
    {
        uint8_t  packet[1500];
        uint32_t from_ip = 0;
        int      got = net_udp_recv(p->sock, packet, sizeof(packet), &from_ip, NULL);

        if (got == 0)
            break;
        if (got < 0)
        {
            snprintf(p->error, sizeof(p->error), "%s", net_last_error());
            return false;
        }

        BootpPacket r;
        if (!bootp_parse(packet, got, &r) || r.op != BOOTP_OP_REPLY || memcmp(r.mac, p->mac, 6) != 0)
            continue;
        if (!((p->send_bootp && r.xid == p->xid_bootp) || (p->send_dhcp && r.xid == p->xid_dhcp)))
            continue;

        // one entry per server and reply type (the resend can bring a second copy)
        bool duplicate = false;
        for (int i = 0; i < p->count; i++)
        {
            if (p->replies[i].from_ip == from_ip && p->replies[i].reply.xid == r.xid)
                duplicate = true;
        }
        if (duplicate || p->count >= BOOTP_PROBE_MAX_REPLIES)
            continue;

        BootpProbeReply *e = &p->replies[p->count++];
        e->from_ip = from_ip;
        e->time_ms = net_time_ms() - p->start_ms;
        e->reply   = r;
        {
            char from[16], yi[16];
            net_ip_to_string(from_ip, from, sizeof(from));
            net_ip_to_string(r.yiaddr, yi, sizeof(yi));
            trace("bootp", "probe reply %d: %s from %s offers %s, lease %u", p->count, bootp_type_name(r.dhcp_type, r.op),
                  from, yi, r.lease_s);
        }
    }

    return net_time_ms() - p->start_ms < p->timeout_ms;
}

void bootp_probe_stop(BootpProbe *p)
{
    net_close(p->sock);
    p->sock = NET_INVALID_SOCKET;
}

// ---------------------------------------------------------------------------------------------
// server

bool bootp_server_start(BootpServer *s, uint32_t nic_ip, uint32_t mask, uint32_t gateway,
                        const BootpAssignment *assignments, int count)
{
    memset(s, 0, sizeof(*s));
    s->sock    = NET_INVALID_SOCKET;
    s->nic_ip  = nic_ip;
    s->mask    = mask;
    s->gateway = gateway;

    if (count > BOOTP_MAX_ASSIGNMENTS)
        count = BOOTP_MAX_ASSIGNMENTS;
    memcpy(s->assignments, assignments, count * sizeof(BootpAssignment));
    s->assignment_count = count;

    s->sock = net_udp_open(nic_ip, BOOTP_SERVER_PORT, true);
    if (s->sock == NET_INVALID_SOCKET)
    {
        snprintf(s->error, sizeof(s->error), "%s", net_last_error());
        return false;
    }

    s->start_ms = net_time_ms();
    {
        char nic[16], m[16], g[16];
        net_ip_to_string(nic_ip, nic, sizeof(nic));
        net_ip_to_string(mask, m, sizeof(m));
        net_ip_to_string(gateway, g, sizeof(g));
        trace("bootp", "server start on %s:%d, mask %s, gateway %s, %d assignment(s)", nic, BOOTP_SERVER_PORT, m, g, count);
    }
    return true;
}

const char *bootp_action_text(BootpAction action)
{
    switch (action)
    {
    case BOOTP_ACTION_IGNORED:      return "ignored (not assigned)";
    case BOOTP_ACTION_REPLIED:      return "BOOTREPLY sent";
    case BOOTP_ACTION_OFFERED:      return "DHCPOFFER sent";
    case BOOTP_ACTION_ACKED:        return "DHCPACK sent";
    case BOOTP_ACTION_NAKED:        return "DHCPNAK sent (asked for a different address)";
    case BOOTP_ACTION_OTHER_SERVER: return "ignored (accepting another server's offer)";
    case BOOTP_ACTION_DECLINED:     return "device DECLINED the address: it's already in use on the network";
    case BOOTP_ACTION_LOGGED:       return "logged";
    case BOOTP_ACTION_SEND_FAILED:  return "the reply couldn't be sent";
    }
    return "?";
}

bool bootp_server_add(BootpServer *s, const uint8_t mac[6], uint32_t ip)
{
    if (s->assignment_count >= BOOTP_MAX_ASSIGNMENTS)
    {
        snprintf(s->error, sizeof(s->error), "at most %d assignments", BOOTP_MAX_ASSIGNMENTS);
        return false;
    }
    for (int i = 0; i < s->assignment_count; i++)
    {
        if (memcmp(s->assignments[i].mac, mac, 6) == 0 || s->assignments[i].ip == ip)
        {
            snprintf(s->error, sizeof(s->error), "that MAC or IP is already assigned");
            return false;
        }
    }

    BootpAssignment *a = &s->assignments[s->assignment_count++];
    memcpy(a->mac, mac, 6);
    a->ip   = ip;
    a->done = false;
    {
        char mac_text[20], ip_text[16];
        net_mac_to_string(mac, 6, mac_text, sizeof(mac_text));
        net_ip_to_string(ip, ip_text, sizeof(ip_text));
        trace("bootp", "assignment added: %s -> %s (%d total)", mac_text, ip_text, s->assignment_count);
    }
    return true;
}

void bootp_server_remove(BootpServer *s, int index)
{
    if (index < 0 || index >= s->assignment_count)
        return;
    memmove(&s->assignments[index], &s->assignments[index + 1], (s->assignment_count - index - 1) * sizeof(BootpAssignment));
    s->assignment_count--;
    trace("bootp", "assignment %d removed (%d left)", index, s->assignment_count);
}

static int find_assignment(const BootpServer *s, const uint8_t mac[6])
{
    for (int i = 0; i < s->assignment_count; i++)
    {
        if (memcmp(s->assignments[i].mac, mac, 6) == 0)
            return i;
    }
    return -1;
}

// Sends a reply: to the relay agent if there is one, otherwise broadcast to the client port.
static bool send_reply(BootpServer *s, const BootpPacket *request, int reply_type, uint32_t ip)
{
    uint8_t reply[BOOTP_MAX_SIZE];
    int     len = bootp_build_reply(reply, sizeof(reply), request, reply_type, ip, s->nic_ip, s->mask, s->gateway);

    uint32_t to_ip   = request->giaddr ? request->giaddr : net_broadcast_ip(s->nic_ip);
    uint16_t to_port = request->giaddr ? BOOTP_SERVER_PORT : BOOTP_CLIENT_PORT;

    {
        char ip_text[16];
        net_ip_to_string(ip, ip_text, sizeof(ip_text));
        trace("bootp", "sending %s (yiaddr %s) xid 0x%08X to %s port %u", bootp_type_name(reply_type, BOOTP_OP_REPLY),
              ip_text, request->xid, request->giaddr ? "relay agent" : "broadcast", to_port);
    }
    if (net_udp_send(s->sock, to_ip, to_port, reply, len) != len)
    {
        snprintf(s->error, sizeof(s->error), "%s", net_last_error());
        return false;
    }
    return true;
}

int bootp_server_poll(BootpServer *s, BootpEvent *events, int max)
{
    if (s->sock == NET_INVALID_SOCKET)
        return -1;

    int count = 0;

    while (count < max)
    {
        uint8_t  packet[1500];
        uint32_t from_ip = 0;
        int      got = net_udp_recv(s->sock, packet, sizeof(packet), &from_ip, NULL);

        if (got == 0)
            break;
        if (got < 0)
        {
            snprintf(s->error, sizeof(s->error), "%s", net_last_error());
            return -1;
        }

        BootpEvent *e = &events[count];
        memset(e, 0, sizeof(*e));
        if (!bootp_parse(packet, got, &e->request) || e->request.op != BOOTP_OP_REQUEST)
            continue;

        e->time_ms    = net_time_ms() - s->start_ms;
        {
            const BootpPacket *r = &e->request;
            char mac[20], ciaddr[16], req[16], sid[16];
            net_mac_to_string(r->mac, 6, mac, sizeof(mac));
            net_ip_to_string(r->ciaddr, ciaddr, sizeof(ciaddr));
            net_ip_to_string(r->requested_ip, req, sizeof(req));
            net_ip_to_string(r->server_id, sid, sizeof(sid));
            trace("bootp", "request: %s from %s, xid 0x%08X, flags 0x%04X, secs %u, ciaddr %s, requested %s, server id %s, "
                  "host \"%s\", class \"%s\"", bootp_type_name(r->dhcp_type, r->op), mac, r->xid, r->flags, r->secs,
                  ciaddr, req, sid, r->hostname, r->vendor_class);
        }
        e->from_ip    = from_ip;
        e->assignment = find_assignment(s, e->request.mac);
        e->action     = BOOTP_ACTION_IGNORED;
        count++;

        if (e->assignment < 0)
        {
            trace("bootp", "  not an assigned MAC: ignored");
            continue;
        }

        BootpAssignment   *a = &s->assignments[e->assignment];
        const BootpPacket *r = &e->request;
        e->ip = a->ip;

        switch (r->dhcp_type)
        {
        case BOOTP_PLAIN:
            if (!send_reply(s, r, BOOTP_PLAIN, a->ip))
            {
                e->action = BOOTP_ACTION_SEND_FAILED;
                break;
            }
            a->done = true;
            e->action = BOOTP_ACTION_REPLIED;
            break;

        case DHCP_DISCOVER:
            if (!send_reply(s, r, DHCP_OFFER, a->ip))
            {
                e->action = BOOTP_ACTION_SEND_FAILED;
                break;
            }
            e->action = BOOTP_ACTION_OFFERED;
            break;

        case DHCP_REQUEST:
        {
            if (r->server_id && r->server_id != s->nic_ip)
            {
                e->action = BOOTP_ACTION_OTHER_SERVER;
                break;
            }
            uint32_t wanted = r->requested_ip ? r->requested_ip : r->ciaddr;
            if (wanted == a->ip)
            {
                if (!send_reply(s, r, DHCP_ACK, a->ip))
                {
                    e->action = BOOTP_ACTION_SEND_FAILED;
                    break;
                }
                a->done = true;
                e->action = BOOTP_ACTION_ACKED;
            }
            else
            {
                e->action = send_reply(s, r, DHCP_NAK, 0) ? BOOTP_ACTION_NAKED : BOOTP_ACTION_SEND_FAILED;
            }
            break;
        }

        case DHCP_DECLINE:
            a->done = false;
            e->action = BOOTP_ACTION_DECLINED;
            break;

        default:
            e->action = BOOTP_ACTION_LOGGED;
            break;
        }
    }

    return count;
}

void bootp_server_stop(BootpServer *s)
{
    net_close(s->sock);
    s->sock = NET_INVALID_SOCKET;
}
