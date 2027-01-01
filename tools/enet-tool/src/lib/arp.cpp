// PLC Enet Tool - ARP: passive listener and active scan

#include <string.h>
#include <stdio.h>

#include "bytes.hpp"
#include "net.hpp"
#include "raw.hpp"
#include "arp.hpp"
#include "trace.hpp"

#define ETHERTYPE_ARP   0x0806
#define ETHERTYPE_IPV4  0x0800
#define ETHERTYPE_VLAN  0x8100

// ARP payload for IPv4 over Ethernet (28 bytes, big-endian)
//   0  u16  hardware type (1 = Ethernet)
//   2  u16  protocol type (0x0800 = IPv4)
//   4  u8   hardware address length (6)
//   5  u8   protocol address length (4)
//   6  u16  operation (1 = request, 2 = reply)
//   8  6    sender MAC
//  14  4    sender IP
//  18  6    target MAC
//  24  4    target IP
#define ARP_PAYLOAD_SIZE 28

int arp_build_request(uint8_t *frame, int cap, const uint8_t our_mac[6], uint32_t sender_ip, uint32_t target_ip)
{
    if (cap < ARP_FRAME_SIZE)
        return 0;

    memset(frame, 0, ARP_FRAME_SIZE);

    // Ethernet header
    memset(frame + 0, 0xFF, 6);                    // broadcast
    memcpy(frame + 6, our_mac, 6);
    write_u16_be(frame + 12, ETHERTYPE_ARP);

    uint8_t *a = frame + 14;
    write_u16_be(a + 0, 1);
    write_u16_be(a + 2, ETHERTYPE_IPV4);
    write_u8(a + 4, 6);
    write_u8(a + 5, 4);
    write_u16_be(a + 6, ARP_OP_REQUEST);
    memcpy(a + 8, our_mac, 6);
    write_u32_be(a + 14, sender_ip);
    // target MAC stays zero
    write_u32_be(a + 24, target_ip);

    return ARP_FRAME_SIZE;
}

bool arp_parse(const uint8_t *frame, int len, ArpPacket *out)
{
    if (len < 14)
        return false;

    int      offset = 12;
    uint16_t type = read_u16_be(frame + offset);

    if (type == ETHERTYPE_VLAN)
    {
        if (len < 18)
            return false;
        offset += 4;
        type = read_u16_be(frame + offset);
    }
    if (type != ETHERTYPE_ARP)
        return false;

    const uint8_t *a = frame + offset + 2;
    if (len - (offset + 2) < ARP_PAYLOAD_SIZE)
        return false;

    if (read_u16_be(a + 0) != 1 || read_u16_be(a + 2) != ETHERTYPE_IPV4 || a[4] != 6 || a[5] != 4)
        return false;

    memcpy(out->eth_dst, frame + 0, 6);
    memcpy(out->eth_src, frame + 6, 6);
    out->op = read_u16_be(a + 6);
    memcpy(out->sender_mac, a + 8, 6);
    out->sender_ip = read_u32_be(a + 14);
    memcpy(out->target_mac, a + 18, 6);
    out->target_ip = read_u32_be(a + 24);

    return out->op == ARP_OP_REQUEST || out->op == ARP_OP_REPLY;
}

ArpKind arp_kind(const ArpPacket *p)
{
    if (p->op == ARP_OP_REQUEST && p->sender_ip == 0)
        return ARP_KIND_PROBE;
    if (p->sender_ip != 0 && p->sender_ip == p->target_ip)
        return ARP_KIND_ANNOUNCE;
    return (p->op == ARP_OP_REPLY) ? ARP_KIND_REPLY : ARP_KIND_REQUEST;
}

const char *arp_kind_name(ArpKind kind)
{
    switch (kind)
    {
    case ARP_KIND_REQUEST:  return "request";
    case ARP_KIND_REPLY:    return "reply";
    case ARP_KIND_PROBE:    return "probe";
    case ARP_KIND_ANNOUNCE: return "announce";
    }
    return "?";
}

bool arp_parse_range(const char *text, uint32_t *first, uint32_t *last)
{
    char        ip_text[32];
    const char *slash = strchr(text, '/');
    const char *dash = strchr(text, '-');

    if (slash)
    {
        int len = (int)(slash - text);
        if (len >= (int)sizeof(ip_text))
            return false;
        memcpy(ip_text, text, len);
        ip_text[len] = 0;

        // prefix: 16..32, digits only
        const char *p = slash + 1;
        int         prefix = 0;
        if (*p < '0' || *p > '9')
            return false;
        while (*p >= '0' && *p <= '9' && prefix <= 32)
            prefix = prefix * 10 + (*p++ - '0');
        if (*p != 0 || prefix < 16 || prefix > 32)
            return false;

        uint32_t ip = 0;
        if (!net_parse_ip(ip_text, &ip))
            return false;
        uint32_t mask = (prefix == 32) ? 0xFFFFFFFF : ~(0xFFFFFFFFu >> prefix);
        *first = ip & mask;
        *last = *first | ~mask;
        return true;
    }

    if (dash)
    {
        int len = (int)(dash - text);
        if (len >= (int)sizeof(ip_text))
            return false;
        memcpy(ip_text, text, len);
        ip_text[len] = 0;
        return net_parse_ip(ip_text, first) && net_parse_ip(dash + 1, last) && *first <= *last;
    }

    if (!net_parse_ip(text, first))
        return false;
    *last = *first;
    return true;
}

// Rockwell Automation MAC prefixes (MA-L) from docs/downloaded/ieee-oui.csv
static const uint8_t rockwell_ouis[][3] = {
    { 0x00, 0x00, 0xBC }, { 0x00, 0x1D, 0x9C }, { 0x08, 0x61, 0x95 }, { 0x18, 0x4C, 0x08 },
    { 0x34, 0xC0, 0xF9 }, { 0x40, 0x41, 0x01 }, { 0x44, 0xCC, 0x6E }, { 0x5C, 0x21, 0x67 },
    { 0x5C, 0x88, 0x16 }, { 0x68, 0xC8, 0xEB }, { 0xBC, 0xF4, 0x99 }, { 0xE4, 0x8E, 0xBB },
    { 0xE4, 0x90, 0x69 }, { 0xF4, 0x54, 0x33 },
};

const char *arp_mac_vendor(const uint8_t mac[6])
{
    for (int i = 0; i < (int)(sizeof(rockwell_ouis) / sizeof(rockwell_ouis[0])); i++)
    {
        if (memcmp(mac, rockwell_ouis[i], 3) == 0)
            return "Rockwell Automation";
    }
    return NULL;
}

// Adds or updates an (IP, MAC) pair. Returns false only if the table is full.
static bool record_host(ArpHost *hosts, int *count, uint32_t ip, const uint8_t mac[6], ArpKind kind, uint32_t now_ms)
{
    for (int i = 0; i < *count; i++)
    {
        if (hosts[i].ip == ip && memcmp(hosts[i].mac, mac, 6) == 0)
        {
            hosts[i].last_ms = now_ms;
            hosts[i].packets++;
            return true;
        }
    }

    if (*count >= ARP_MAX_HOSTS)
        return false;

    ArpHost *h = &hosts[(*count)++];
    h->ip       = ip;
    memcpy(h->mac, mac, 6);
    h->kind     = kind;
    h->first_ms = now_ms;
    h->last_ms  = now_ms;
    h->packets  = 1;
    return true;
}

// ---------------------------------------------------------------------------------------------
// listener

bool arp_listen_start(ArpListen *l, const NetAdapter *nic, int timeout_ms)
{
    memset(l, 0, sizeof(*l));
    memcpy(l->our_mac, nic->mac, 6);
    l->timeout_ms = (uint32_t)timeout_ms;

    l->raw = raw_open(nic->guid, "arp");
    if (!l->raw)
    {
        snprintf(l->error, sizeof(l->error), "%s", raw_last_error());
        return false;
    }

    l->start_ms = net_time_ms();
    trace("arp", "listen start on %s, timeout %d ms", nic->guid, timeout_ms);
    return true;
}

bool arp_listen_poll(ArpListen *l)
{
    if (!l->raw)
        return false;

    uint8_t frame[256];

    for (;;)
    {
        int got = raw_recv(l->raw, frame, sizeof(frame));
        if (got == 0)
            break;
        if (got < 0)
        {
            snprintf(l->error, sizeof(l->error), "%s", raw_last_error());
            return false;
        }

        ArpPacket p;
        if (!arp_parse(frame, got, &p))
            continue;
        l->frames++;
        {
            char smac[20], sip[16], tip[16];
            net_mac_to_string(p.sender_mac, 6, smac, sizeof(smac));
            net_ip_to_string(p.sender_ip, sip, sizeof(sip));
            net_ip_to_string(p.target_ip, tip, sizeof(tip));
            trace("arp", "listen: %s from %s (%s) for %s", arp_kind_name(arp_kind(&p)), smac, sip, tip);
        }

        if (memcmp(p.sender_mac, l->our_mac, 6) == 0)
            continue;

        ArpKind  kind = arp_kind(&p);
        uint32_t ip = (kind == ARP_KIND_PROBE) ? p.target_ip : p.sender_ip;
        record_host(l->hosts, &l->count, ip, p.sender_mac, kind, net_time_ms() - l->start_ms);
    }

    if (l->timeout_ms && net_time_ms() - l->start_ms >= l->timeout_ms)
        return false;
    return true;
}

void arp_listen_stop(ArpListen *l)
{
    raw_close(l->raw);
    l->raw = NULL;
}

// ---------------------------------------------------------------------------------------------
// scan

bool arp_scan_start(ArpScan *s, const NetAdapter *nic, uint32_t sender_ip, uint32_t first_ip, uint32_t last_ip, int wait_ms)
{
    memset(s, 0, sizeof(*s));
    memcpy(s->our_mac, nic->mac, 6);
    s->sender_ip = sender_ip;
    s->first_ip  = first_ip;
    s->wait_ms   = (uint32_t)wait_ms;

    if (nic->mac_len != 6)
    {
        snprintf(s->error, sizeof(s->error), "adapter has no Ethernet MAC address");
        return false;
    }
    if (last_ip < first_ip || last_ip - first_ip >= ARP_SCAN_MAX)
    {
        snprintf(s->error, sizeof(s->error), "range must be 1..%d addresses", ARP_SCAN_MAX);
        return false;
    }
    s->total = last_ip - first_ip + 1;

    s->raw = raw_open(nic->guid, "arp");
    if (!s->raw)
    {
        snprintf(s->error, sizeof(s->error), "%s", raw_last_error());
        return false;
    }

    s->start_ms = net_time_ms();
    {
        char a[16], b[16], snd[16];
        net_ip_to_string(first_ip, a, sizeof(a));
        net_ip_to_string(last_ip, b, sizeof(b));
        net_ip_to_string(sender_ip, snd, sizeof(snd));
        trace("arp", "scan start: %s - %s (%u addresses) as %s on %s", a, b, s->total, snd, nic->guid);
    }
    return true;
}

bool arp_scan_poll(ArpScan *s)
{
    if (!s->raw)
        return false;

    uint32_t now = net_time_ms();

    // send at ARP_SCAN_RATE requests per second
    if (s->sent < s->total)
    {
        uint32_t due = (now - s->start_ms + 1) * ARP_SCAN_RATE / 1000;
        if (due > s->total)
            due = s->total;

        while (s->sent < due)
        {
            uint8_t frame[ARP_FRAME_SIZE];
            int     len = arp_build_request(frame, sizeof(frame), s->our_mac, s->sender_ip, s->first_ip + s->sent);
            if (!raw_send(s->raw, frame, len))
            {
                snprintf(s->error, sizeof(s->error), "%s", raw_last_error());
                return false;
            }
            s->sent++;
        }
        if (s->sent == s->total)
        {
            s->done_sending_ms = net_time_ms();
            trace("arp", "scan: all %u requests sent", s->total);
        }
    }

    uint8_t frame[256];

    for (;;)
    {
        int got = raw_recv(s->raw, frame, sizeof(frame));
        if (got == 0)
            break;
        if (got < 0)
        {
            snprintf(s->error, sizeof(s->error), "%s", raw_last_error());
            return false;
        }

        ArpPacket p;
        if (!arp_parse(frame, got, &p))
            continue;

        // a reply to one of our requests, from an address in the range
        if (p.op != ARP_OP_REPLY || memcmp(p.target_mac, s->our_mac, 6) != 0 || p.target_ip != s->sender_ip)
            continue;
        if (p.sender_ip < s->first_ip || p.sender_ip - s->first_ip >= s->total)
            continue;

        record_host(s->hosts, &s->count, p.sender_ip, p.sender_mac, ARP_KIND_REPLY, net_time_ms() - s->start_ms);
        {
            char smac[20], sip[16];
            net_mac_to_string(p.sender_mac, 6, smac, sizeof(smac));
            net_ip_to_string(p.sender_ip, sip, sizeof(sip));
            trace("arp", "scan reply: %s is at %s", sip, smac);
        }
    }

    if (s->sent == s->total && net_time_ms() - s->done_sending_ms >= s->wait_ms)
        return false;
    return true;
}

void arp_scan_stop(ArpScan *s)
{
    raw_close(s->raw);
    s->raw = NULL;
}
