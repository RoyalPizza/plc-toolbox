// PLC Enet Tool - EtherNet/IP encapsulation, ListIdentity, discovery

#include <string.h>
#include <stdio.h>

#include "bytes.hpp"
#include "net.hpp"
#include "enip.hpp"
#include "trace.hpp"

// Encapsulation header (24 bytes, little-endian)
//   0  u16  command
//   2  u16  length of the data after the header
//   4  u32  session handle
//   8  u32  status
//  12  u8[8] sender context (ListIdentity: bytes 0-1 = max response delay in ms)
//  20  u32  options

void enip_write_header(uint8_t *buf, uint16_t command, uint16_t length, uint32_t session)
{
    memset(buf, 0, ENIP_HEADER_SIZE);
    write_u16_le(buf + 0, command);
    write_u16_le(buf + 2, length);
    write_u32_le(buf + 4, session);
}

void enip_read_header(const uint8_t *buf, EnipHeader *out)
{
    out->command = read_u16_le(buf + 0);
    out->length  = read_u16_le(buf + 2);
    out->session = read_u32_le(buf + 4);
    out->status  = read_u32_le(buf + 8);
}

const char *enip_status_text(uint32_t status)
{
    switch (status)
    {
    case 0x0000: return "success";
    case 0x0001: return "invalid or unsupported command";
    case 0x0002: return "no memory resources";
    case 0x0003: return "incorrect data";
    case 0x0064: return "invalid session handle";
    case 0x0065: return "invalid length";
    case 0x0069: return "unsupported protocol revision";
    case 0x006A: return "encapsulated CIP service not allowed on this port";
    }
    return "unknown encapsulation status";
}

int enip_build_list_identity(uint8_t *buf, int cap, uint16_t max_delay_ms)
{
    if (cap < ENIP_HEADER_SIZE)
        return 0;

    memset(buf, 0, ENIP_HEADER_SIZE);
    write_u16_le(buf + 0, ENIP_CMD_LIST_IDENTITY);
    write_u16_le(buf + 12, max_delay_ms);
    memcpy(buf + 14, "PLCET", 5);              // rest of the sender context is ours; devices echo it

    return ENIP_HEADER_SIZE;
}

// CIP Identity item (after the 2-byte type and 2-byte length)
//   0  u16  encapsulation protocol version
//   2  16   socket address, big-endian: family, port, address, 8 zero bytes
//  18  u16  vendor id
//  20  u16  device type
//  22  u16  product code
//  24  u8   revision major
//  25  u8   revision minor
//  26  u16  status
//  28  u32  serial number
//  32  u8   product name length, then the name
//  ..  u8   state
#define IDENTITY_FIXED_SIZE 33

static bool parse_identity_item(const uint8_t *p, int len, EnipIdentity *out)
{
    if (len < IDENTITY_FIXED_SIZE)
        return false;

    out->encap_version = read_u16_le(p + 0);
    out->reported_port = read_u16_be(p + 4);
    out->reported_ip   = read_u32_be(p + 6);
    out->vendor_id     = read_u16_le(p + 18);
    out->device_type   = read_u16_le(p + 20);
    out->product_code  = read_u16_le(p + 22);
    out->rev_major     = read_u8(p + 24);
    out->rev_minor     = read_u8(p + 25);
    out->status        = read_u16_le(p + 26);
    out->serial        = read_u32_le(p + 28);

    int name_len = read_u8(p + 32);
    if (IDENTITY_FIXED_SIZE + name_len > len)
        return false;

    int copy = (name_len < 32) ? name_len : 32;
    for (int i = 0; i < copy; i++)
    {
        char c = (char)p[IDENTITY_FIXED_SIZE + i];
        out->product_name[i] = (c >= 32 && c < 127) ? c : '?';
    }
    out->product_name[copy] = 0;

    int state_at = IDENTITY_FIXED_SIZE + name_len;
    out->state = (state_at < len) ? read_u8(p + state_at) : 0xFF;

    return true;
}

int enip_build_list_identity_reply(uint8_t *buf, int cap, const EnipIdentity *id, const uint8_t context[8])
{
    int name_len = (int)strlen(id->product_name);
    if (name_len > 32)
        name_len = 32;

    int item_len = IDENTITY_FIXED_SIZE + name_len + 1;          // + state
    int data_len = 2 + 4 + item_len;                            // item count, item type + length, item
    if (cap < ENIP_HEADER_SIZE + data_len)
        return 0;

    enip_write_header(buf, ENIP_CMD_LIST_IDENTITY, (uint16_t)data_len, 0);
    memcpy(buf + 12, context, 8);

    uint8_t *p = buf + ENIP_HEADER_SIZE;
    write_u16_le(p + 0, 1);
    write_u16_le(p + 2, ENIP_ITEM_CIP_IDENTITY);
    write_u16_le(p + 4, (uint16_t)item_len);

    uint8_t *i = p + 6;
    memset(i, 0, item_len);
    write_u16_le(i + 0, id->encap_version);
    write_u16_be(i + 2, 2);                                     // sin_family AF_INET
    write_u16_be(i + 4, id->reported_port);
    write_u32_be(i + 6, id->reported_ip);
    write_u16_le(i + 18, id->vendor_id);
    write_u16_le(i + 20, id->device_type);
    write_u16_le(i + 22, id->product_code);
    write_u8(i + 24, id->rev_major);
    write_u8(i + 25, id->rev_minor);
    write_u16_le(i + 26, id->status);
    write_u32_le(i + 28, id->serial);
    write_u8(i + 32, (uint8_t)name_len);
    memcpy(i + IDENTITY_FIXED_SIZE, id->product_name, name_len);
    write_u8(i + IDENTITY_FIXED_SIZE + name_len, id->state);

    return ENIP_HEADER_SIZE + data_len;
}

bool enip_parse_list_identity(const uint8_t *buf, int len, EnipIdentity *out)
{
    if (len < ENIP_HEADER_SIZE)
        return false;
    if (read_u16_le(buf + 0) != ENIP_CMD_LIST_IDENTITY)
        return false;
    if (read_u32_le(buf + 8) != 0)                     // status
        return false;

    int data_len = read_u16_le(buf + 2);
    if (ENIP_HEADER_SIZE + data_len > len)
        return false;

    const uint8_t *p   = buf + ENIP_HEADER_SIZE;
    const uint8_t *end = p + data_len;

    if (end - p < 2)
        return false;
    int item_count = read_u16_le(p);
    p += 2;

    for (int i = 0; i < item_count; i++)
    {
        if (end - p < 4)
            return false;
        int item_type = read_u16_le(p + 0);
        int item_len  = read_u16_le(p + 2);
        p += 4;
        if (end - p < item_len)
            return false;

        if (item_type == ENIP_ITEM_CIP_IDENTITY)
        {
            memset(out, 0, sizeof(*out));
            return parse_identity_item(p, item_len, out);
        }
        p += item_len;
    }

    return false;
}

bool enip_discovery_start(EnipDiscovery *d, uint32_t nic_ip, uint32_t target_ip, int max_delay_ms, int timeout_ms)
{
    memset(d, 0, sizeof(*d));
    d->sock       = NET_INVALID_SOCKET;
    d->unicast    = (target_ip != 0);
    d->timeout_ms = (uint32_t)timeout_ms;

    d->sock = net_udp_open(nic_ip, 0, !d->unicast);
    if (d->sock == NET_INVALID_SOCKET)
    {
        snprintf(d->error, sizeof(d->error), "%s", net_last_error());
        return false;
    }

    uint8_t request[ENIP_HEADER_SIZE];
    int     len = enip_build_list_identity(request, sizeof(request), (uint16_t)max_delay_ms);

    uint32_t to = d->unicast ? target_ip : net_broadcast_ip(nic_ip);
    d->start_ms = net_time_ms();
    {
        char nic[16], target[16];
        net_ip_to_string(nic_ip, nic, sizeof(nic));
        net_ip_to_string(to, target, sizeof(target));
        trace("enip", "discovery start: from %s to %s:%d, max delay %d ms, timeout %d ms, %s", nic, target, ENIP_PORT,
              max_delay_ms, timeout_ms, d->unicast ? "unicast" : "broadcast");
    }

    if (net_udp_send(d->sock, to, ENIP_PORT, request, len) != len)
    {
        snprintf(d->error, sizeof(d->error), "%s", net_last_error());
        enip_discovery_stop(d);
        return false;
    }

    return true;
}

static bool already_found(const EnipDiscovery *d, const EnipIdentity *id)
{
    for (int i = 0; i < d->count; i++)
    {
        if (d->devices[i].from_ip == id->from_ip && d->devices[i].serial == id->serial)
            return true;
    }
    return false;
}

bool enip_discovery_poll(EnipDiscovery *d)
{
    if (d->sock == NET_INVALID_SOCKET)
        return false;

    uint8_t packet[1500];

    for (;;)
    {
        uint32_t from_ip = 0;
        int      got = net_udp_recv(d->sock, packet, sizeof(packet), &from_ip, NULL);

        if (got == 0)
            break;
        if (got < 0)
        {
            snprintf(d->error, sizeof(d->error), "%s", net_last_error());
            return false;
        }

        EnipIdentity id;
        if (!enip_parse_list_identity(packet, got, &id))
        {
            d->ignored++;
            char from[16];
            net_ip_to_string(from_ip, from, sizeof(from));
            trace("enip", "ignored %d-byte packet from %s: not a valid ListIdentity reply", got, from);
            continue;
        }

        id.from_ip  = from_ip;
        id.reply_ms = net_time_ms() - d->start_ms;
        id.raw_len  = (got < ENIP_MAX_RAW) ? got : ENIP_MAX_RAW;
        memcpy(id.raw, packet, id.raw_len);

        if (already_found(d, &id))
        {
            d->duplicates++;
            trace("enip", "duplicate reply (same source and serial) ignored");
            continue;
        }
        if (d->count < ENIP_MAX_DEVICES)
        {
            d->devices[d->count++] = id;
            char from[16], reported[16];
            net_ip_to_string(id.from_ip, from, sizeof(from));
            net_ip_to_string(id.reported_ip, reported, sizeof(reported));
            trace("enip", "device %d: from %s (reports %s:%u), encap v%u, vendor %u, type 0x%02X, product code %u, "
                  "rev %u.%03u, status 0x%04X, serial %08X, name \"%s\", state 0x%02X, after %u ms",
                  d->count, from, reported, id.reported_port, id.encap_version, id.vendor_id, id.device_type,
                  id.product_code, id.rev_major, id.rev_minor, id.status, id.serial, id.product_name, id.state, id.reply_ms);
        }
    }

    if (d->unicast && d->count > 0)
    {
        trace("enip", "discovery done: unicast reply received");
        return false;
    }
    if (net_time_ms() - d->start_ms >= d->timeout_ms)
    {
        trace("enip", "discovery done: %d device(s), %d duplicate(s), %d ignored", d->count, d->duplicates, d->ignored);
        return false;
    }
    return true;
}

void enip_discovery_stop(EnipDiscovery *d)
{
    net_close(d->sock);
    d->sock = NET_INVALID_SOCKET;
}

const char *enip_vendor_name(uint16_t vendor_id)
{
    switch (vendor_id)
    {
    case 1: return "Rockwell/Allen-Bradley";
    }
    return NULL;
}

// CIP device types (CIP Networks Library Vol 1), short names for display (20 chars max).
// Only the ones this tool is likely to see.
const char *enip_device_type_name(uint16_t device_type)
{
    switch (device_type)
    {
    case 0x00: return "Generic Device";
    case 0x02: return "AC Drive";
    case 0x07: return "Discrete I/O";
    case 0x0C: return "Comms Adapter";
    case 0x0E: return "PLC";
    case 0x13: return "DC Drive";
    case 0x18: return "HMI";
    case 0x22: return "Encoder";
    case 0x23: return "Safety Discrete I/O";
    case 0x25: return "CIP Motion Drive";
    case 0x2A: return "Safety Analog I/O";
    case 0x2B: return "Generic (keyable)";
    case 0x2C: return "Managed Switch";
    case 0x2F: return "CIP Motion Encoder";
    }
    return NULL;
}
