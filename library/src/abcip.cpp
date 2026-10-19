// Allen-Bradley EtherNet/IP. Section 12 of docs/library-design.md is the design;
// docs/protocol-ethernet-ip.md is the wire reference, cited here as [proto 4.2].
//
// The shape, top to bottom: little-endian cursor writers, address and tag-path
// builders, the type table, the encapsulation frame, the CIP request/reply, then
// the seven entries the protocol table wants. Connected class-3 messaging on one
// persistent TCP connection per device, symbolic addressing, atomic tags only.

#include "abcip.h"
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
//  Constants.
// ---------------------------------------------------------------------------

#define AB_PORT           44818
#define AB_MAX_PACKET     4004      // Large Forward Open ceiling plus CPF slack
#define AB_MAX_ROUTE      32
#define AB_MAX_PATH       (2 * MAX_NAME + 8)

#define AB_CONNECT_MS     3000
#define AB_REQUEST_MS     2000      // the same number section 5.8 already uses
#define AB_IDLE_MS        30000     // NOP before the target's session timeout

#define AB_LARGE_SIZE     4000
#define AB_SMALL_SIZE     500

#define AB_VENDOR_ID      0x0F1C    // ours; only has to match at Forward Close
#define AB_SERIAL         0x504C4342u

// Encapsulation commands [proto 2.2].
#define ENCAP_NOP         0x0000
#define ENCAP_REGISTER    0x0065
#define ENCAP_UNREGISTER  0x0066
#define ENCAP_SENDRRDATA  0x006F
#define ENCAP_SENDUNIT    0x0070

// CIP services. Scoped to the class they are sent to [proto 3.4].
#define CIP_MULTIPLE      0x0A
#define CIP_READ_TAG      0x4C
#define CIP_WRITE_TAG     0x4D
#define CIP_FORWARD_OPEN  0x54
#define CIP_LARGE_OPEN    0x5B
#define CIP_FORWARD_CLOSE 0x4E
#define CIP_GET_INST_LIST 0x55

// ---------------------------------------------------------------------------
//  Per-device state. Section 12.5. Heap, one per connected PLC, hung off
//  Plc.state and freed by disconnect.
// ---------------------------------------------------------------------------

struct AbState {
    unsigned int session;
    unsigned int conn_id_ot;        // what we send on [proto 4.2]
    unsigned int conn_id_to;
    unsigned int conn_serial;
    unsigned int seq;               // connection sequence count [proto 2.7]
    int          max_packet;        // what Forward Open granted

    unsigned char route[AB_MAX_ROUTE];
    int           route_len;

    // The poll in flight. One poll_begin can span several round trips, so
    // sent_upto walks the group while member_tag maps this packet's members
    // back to tag indices.
    int     sent_upto;
    int     member_count;
    int     member_tag[MAX_TAGS];
    Value   results[MAX_TAGS];
    int64_t deadline_ms;
    int     awaiting;

    int64_t last_tx_ms;

    unsigned char tx[AB_MAX_PACKET];
    unsigned char rx[AB_MAX_PACKET];
    int           rx_len;
};

static AbState *state_of(Plc *plc)
{
    return (AbState *)plc->state;
}

// ---------------------------------------------------------------------------
//  Little-endian cursors. Everything on the wire is little-endian [proto 1].
// ---------------------------------------------------------------------------

static void w8(unsigned char *b, int *n, unsigned v)
{
    b[(*n)++] = (unsigned char)(v & 0xFF);
}

static void w16(unsigned char *b, int *n, unsigned v)
{
    w8(b, n, v);
    w8(b, n, v >> 8);
}

static void w32(unsigned char *b, int *n, unsigned v)
{
    w16(b, n, v);
    w16(b, n, v >> 16);
}

static unsigned r16(const unsigned char *b, int off)
{
    return (unsigned)b[off] | ((unsigned)b[off + 1] << 8);
}

static unsigned r32(const unsigned char *b, int off)
{
    return r16(b, off) | (r16(b, off + 2) << 16);
}

// ---------------------------------------------------------------------------
//  Status text. Only the codes a poller actually meets are named; the rest
//  print as a number, which is more use than "unknown error".
// ---------------------------------------------------------------------------

static const char *cip_general_text(int gs)
{
    switch (gs) {
    case 0x00: return "success";
    case 0x01: return "connection failure";
    case 0x02: return "resource unavailable";
    case 0x03: return "invalid parameter value";
    case 0x04: return "path segment error (no such tag)";
    case 0x05: return "path destination unknown";
    case 0x06: return "partial transfer";
    case 0x08: return "service not supported";
    case 0x09: return "invalid attribute value";
    case 0x0A: return "attribute list error";
    case 0x0C: return "object state conflict";
    case 0x0E: return "attribute not settable";
    case 0x0F: return "privilege violation";
    case 0x10: return "device state conflict";
    case 0x11: return "reply data too large";
    case 0x13: return "not enough data";
    case 0x14: return "attribute not supported";
    case 0x15: return "too much data";
    case 0x16: return "object does not exist";
    case 0x1A: return "routing failure, request too large";
    case 0x1B: return "routing failure, response too large";
    case 0x1E: return "embedded service error";
    case 0x20: return "invalid parameter";
    case 0x26: return "path size invalid";
    default:   return 0;
    }
}

static const char *cip_ext_text(int gs, unsigned ext)
{
    if (gs == 0xFF) {
        switch (ext) {                                          // [proto 12.3]
        case 0x2104: return "offset beyond the end of the tag";
        case 0x2105: return "element count runs past the end of the tag";
        case 0x2106: return "insufficient packet space for the response";
        case 0x2107: return "the data type does not match the tag";
        default:     return 0;
        }
    }
    switch (ext) {                                              // [proto 12.2]
    case 0x0100: return "connection already in use";
    case 0x0103: return "transport class or trigger not supported";
    case 0x0106: return "ownership conflict";
    case 0x0107: return "target connection not found";
    case 0x0108: return "invalid network connection parameter";
    case 0x0109: return "invalid connection size";
    case 0x0110: return "target device not configured";
    case 0x0111: return "RPI not supported";
    case 0x0113: return "the processor is out of connections";
    case 0x0114: return "vendor id or product code mismatch";
    case 0x0115: return "product type mismatch";
    case 0x0116: return "revision mismatch";
    case 0x0117: return "invalid connection point";
    case 0x011A: return "out of connection resources";
    case 0x0203: return "connection timed out";
    case 0x0204: return "unconnected request timed out (wrong slot?)";
    case 0x0205: return "parameter error in the request";
    case 0x0206: return "message too large";
    case 0x0311: return "invalid port in the route path";
    case 0x0312: return "invalid link address in the route path (wrong slot?)";
    case 0x0315: return "invalid segment type in the route path";
    case 0x0316: return "forward close did not match an open connection";
    case 0x0318: return "link address to self is invalid";
    default:     return 0;
    }
}

// Fills buf with the best description available for a CIP failure.
static void cip_error_text(int gs, unsigned ext, char *buf, int size)
{
    const char *g = cip_general_text(gs);
    const char *e = ext ? cip_ext_text(gs, ext) : 0;

    if (g && e)      snprintf(buf, (size_t)size, "%s - %s", g, e);
    else if (e)      snprintf(buf, (size_t)size, "status 0x%02X - %s", gs, e);
    else if (g && ext) snprintf(buf, (size_t)size, "%s (extended 0x%04X)", g, ext);
    else if (g)      snprintf(buf, (size_t)size, "%s", g);
    else if (ext)    snprintf(buf, (size_t)size, "status 0x%02X, extended 0x%04X", gs, ext);
    else             snprintf(buf, (size_t)size, "status 0x%02X", gs);
}

static const char *encap_status_text(unsigned s)
{
    switch (s) {                                                // [proto 2.3]
    case 0x0001: return "invalid or unsupported command";
    case 0x0002: return "insufficient memory in the target";
    case 0x0003: return "malformed request";
    case 0x0064: return "invalid session handle (the session was dropped)";
    case 0x0065: return "invalid length";
    case 0x0069: return "unsupported protocol revision";
    default:     return 0;
    }
}

// ---------------------------------------------------------------------------
//  Types. Section 12.8: a lossless widening is accepted, anything else is a
//  mismatch. Nothing is ever coerced.
// ---------------------------------------------------------------------------

struct CipType {
    unsigned    code;
    const char *name;
    int         size;
};

static const CipType g_cip_types[] = {
    { 0xC1, "BOOL",  1 }, { 0xC2, "SINT",  1 }, { 0xC3, "INT",   2 },
    { 0xC4, "DINT",  4 }, { 0xC5, "LINT",  8 }, { 0xC6, "USINT", 1 },
    { 0xC7, "UINT",  2 }, { 0xC8, "UDINT", 4 }, { 0xC9, "ULINT", 8 },
    { 0xCA, "REAL",  4 }, { 0xCB, "LREAL", 8 }, { 0xD0, "STRING", 0 },
    { 0xD1, "BYTE",  1 }, { 0xD2, "WORD",  2 }, { 0xD3, "DWORD", 4 },
    { 0xD4, "LWORD", 8 }, { 0xDA, "SHORT_STRING", 0 },
};
#define CIP_TYPE_COUNT ((int)(sizeof(g_cip_types) / sizeof(g_cip_types[0])))

static const CipType *cip_type_find(unsigned code)
{
    for (int i = 0; i < CIP_TYPE_COUNT; i++)
        if (g_cip_types[i].code == code)
            return &g_cip_types[i];
    return 0;
}

const char *abcip_cip_type_name(unsigned code)
{
    static char buf[32];
    const CipType *t = cip_type_find(code);

    if (t)
        return t->name;
    if ((code & 0x00FF) == 0x00A0 || (code & 0xFF00) == 0xA000)
        return "a structure";
    snprintf(buf, sizeof(buf), "CIP type 0x%04X", code);
    return buf;
}

int abcip_type_ok(unsigned cip, unsigned char our)
{
    switch (our) {
    case TAG_BOOL:
        return cip == 0xC1;
    case TAG_INT:                       // SINT, INT, USINT, BYTE
        return cip == 0xC2 || cip == 0xC3 || cip == 0xC6 || cip == 0xD1;
    case TAG_DINT:                      // the above, plus DINT, UINT, WORD, DWORD
        return cip == 0xC2 || cip == 0xC3 || cip == 0xC4 || cip == 0xC6 ||
               cip == 0xC7 || cip == 0xD1 || cip == 0xD2 || cip == 0xD3;
    case TAG_REAL:
        return cip == 0xCA;
    default:
        return 0;
    }
}

unsigned abcip_cip_type_for(unsigned char our)
{
    switch (our) {
    case TAG_BOOL: return 0xC1;
    case TAG_INT:  return 0xC3;
    case TAG_DINT: return 0xC4;
    case TAG_REAL: return 0xCA;
    default:       return 0;
    }
}

int abcip_decode_value(unsigned cip, const unsigned char *d, int avail,
                       unsigned char our, Value *out)
{
    out->type = our;
    out->good = 0;
    out->i    = 0;
    out->f    = 0.0f;

    if (!abcip_type_ok(cip, our)) {
        plc_set_error("declared %s, PLC reports %s",
                      plc_type_name(our), abcip_cip_type_name(cip));
        return -1;
    }

    const CipType *t = cip_type_find(cip);
    if (!t || t->size <= 0 || t->size > avail) {
        plc_set_error("short read: %s needs %d bytes, %d arrived",
                      abcip_cip_type_name(cip), t ? t->size : 0, avail);
        return -1;
    }

    switch (cip) {
    case 0xC1:                                  // BOOL: a whole byte [proto 11.1]
        out->i = d[0] ? 1 : 0;
        break;
    case 0xC2:
        out->i = (int)(signed char)d[0];
        break;
    case 0xC6: case 0xD1:
        out->i = (int)d[0];
        break;
    case 0xC3:
        out->i = (int)(short)(unsigned short)r16(d, 0);
        break;
    case 0xC7: case 0xD2:
        out->i = (int)r16(d, 0);
        break;
    case 0xC4: case 0xD3:
        out->i = (int)(int32_t)r32(d, 0);
        break;
    case 0xCA: {
        unsigned bits = r32(d, 0);
        memcpy(&out->f, &bits, sizeof(float));
        break;
    }
    default:
        plc_set_error("no decoder for %s", abcip_cip_type_name(cip));
        return -1;
    }

    out->good = 1;
    return 0;
}

// The natural tag type for an atomic CIP type, when browse has to choose one.
// -1 for anything section 12.8 will not accept.
static int tag_type_for_cip(unsigned cip)
{
    switch (cip) {
    case 0xC1:                       return TAG_BOOL;
    case 0xC2: case 0xC3: case 0xC6: return TAG_INT;
    case 0xC4: case 0xC7:
    case 0xD2: case 0xD3:            return TAG_DINT;
    case 0xD1:                       return TAG_INT;
    case 0xCA:                       return TAG_REAL;
    default:                         return -1;
    }
}

// ---------------------------------------------------------------------------
//  The device address. Section 12.3.
// ---------------------------------------------------------------------------

static int all_digits(const char *s, int len)
{
    if (len <= 0)
        return 0;
    for (int i = 0; i < len; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    return 1;
}

int abcip_parse_address(const char *addr, char *ip, int ip_size,
                        unsigned char *route, int route_max)
{
    const char *p = addr;
    int         n = 0;

    while (*p == ' ')
        p++;

    // The IP is everything up to the first slash.
    const char *slash = strchr(p, '/');
    int         iplen = slash ? (int)(slash - p) : (int)strlen(p);
    while (iplen > 0 && p[iplen - 1] == ' ')
        iplen--;

    if (iplen <= 0 || iplen >= ip_size) {
        plc_set_error("bad address \"%s\": no IP address in it", addr);
        return -1;
    }
    memcpy(ip, p, (size_t)iplen);
    ip[iplen] = 0;

    // A bare IP is /1/0 -- backplane, slot 0 -- which is right for every
    // CompactLogix and for a ControlLogix with the processor in slot 0.
    if (!slash) {
        if (route_max < 2) {
            plc_set_error("bad address \"%s\": no room for the route path", addr);
            return -1;
        }
        route[n++] = 0x01;
        route[n++] = 0x00;
        return n;
    }

    // After that, elements alternate port and link address.
    const char *e = slash + 1;
    for (;;) {
        const char *port_s = e;
        const char *sep    = strchr(port_s, '/');
        int         port_l = sep ? (int)(sep - port_s) : (int)strlen(port_s);

        if (!sep) {
            plc_set_error("bad address \"%s\": route path ends mid-element "
                          "(ports and link addresses come in pairs)", addr);
            return -1;
        }
        if (!all_digits(port_s, port_l)) {
            plc_set_error("bad address \"%s\": '%.*s' is not a port number",
                          addr, port_l, port_s);
            return -1;
        }

        int port = atoi(port_s);
        if (port < 1 || port > 14) {
            plc_set_error("bad address \"%s\": port %d is out of range 1-14",
                          addr, port);
            return -1;
        }

        const char *link_s = sep + 1;
        const char *nxt    = strchr(link_s, '/');
        int         link_l = nxt ? (int)(nxt - link_s) : (int)strlen(link_s);

        if (link_l <= 0) {
            plc_set_error("bad address \"%s\": empty link address after port %d",
                          addr, port);
            return -1;
        }

        if (all_digits(link_s, link_l) && atoi(link_s) <= 255) {
            if (n + 2 > route_max)
                goto too_long;
            route[n++] = (unsigned char)port;
            route[n++] = (unsigned char)atoi(link_s);
        } else {
            // Extended link address: an IP written as text, most often
            // [proto 6.1]. Padded to an even length.
            int pad = (link_l & 1) ? 1 : 0;
            if (n + 2 + link_l + pad > route_max)
                goto too_long;
            route[n++] = (unsigned char)(port | 0x10);
            route[n++] = (unsigned char)link_l;
            memcpy(route + n, link_s, (size_t)link_l);
            n += link_l;
            if (pad)
                route[n++] = 0;
        }

        if (!nxt)
            break;
        e = nxt + 1;
    }

    if (n == 0) {
        plc_set_error("bad address \"%s\": the route path is empty", addr);
        return -1;
    }
    return n;

too_long:
    plc_set_error("bad address \"%s\": the route path is longer than %d bytes",
                  addr, route_max);
    return -1;
}

// ---------------------------------------------------------------------------
//  A tag name becomes a request path. Section 12.6.
//
//  Components split on '.', each one an ANSI extended symbol segment; a [n]
//  suffix becomes a member segment per index. "Program:MainProgram" needs no
//  special case -- it is a component that happens to contain a colon.
// ---------------------------------------------------------------------------

static int put_member(unsigned char *out, int *n, int max, unsigned index)
{
    if (index <= 0xFF) {
        if (*n + 2 > max) return -1;
        w8(out, n, 0x28);
        w8(out, n, index);
    } else if (index <= 0xFFFF) {
        if (*n + 4 > max) return -1;
        w8(out, n, 0x29);
        w8(out, n, 0x00);
        w16(out, n, index);
    } else {
        if (*n + 6 > max) return -1;
        w8(out, n, 0x2A);
        w8(out, n, 0x00);
        w32(out, n, index);
    }
    return 0;
}

int abcip_build_tag_path(const char *name, unsigned char *out, int max)
{
    int i = 0, n = 0;

    if (!name || !name[0]) {
        plc_set_error("empty tag name");
        return -1;
    }

    for (;;) {
        int start = i;
        while (name[i] && name[i] != '.' && name[i] != '[')
            i++;

        int len = i - start;
        if (len <= 0) {
            plc_set_error("bad tag name \"%s\": empty name component", name);
            return -1;
        }
        if (len > 255) {
            plc_set_error("bad tag name \"%s\": component is longer than 255 bytes", name);
            return -1;
        }

        int pad = (len & 1) ? 1 : 0;
        if (n + 2 + len + pad > max) {
            plc_set_error("bad tag name \"%s\": the request path is too long", name);
            return -1;
        }
        w8(out, &n, 0x91);
        w8(out, &n, (unsigned)len);
        memcpy(out + n, name + start, (size_t)len);
        n += len;
        if (pad)
            w8(out, &n, 0);

        // Zero or more [i] or [i,j] groups.
        while (name[i] == '[') {
            i++;
            for (;;) {
                int dstart = i;
                while (name[i] >= '0' && name[i] <= '9')
                    i++;
                if (i == dstart) {
                    plc_set_error("bad tag name \"%s\": expected an array index", name);
                    return -1;
                }
                if (put_member(out, &n, max, (unsigned)strtoul(name + dstart, 0, 10)) < 0) {
                    plc_set_error("bad tag name \"%s\": the request path is too long", name);
                    return -1;
                }
                if (name[i] == ',') {
                    i++;
                    continue;
                }
                if (name[i] == ']') {
                    i++;
                    break;
                }
                plc_set_error("bad tag name \"%s\": expected ',' or ']' in the index", name);
                return -1;
            }
        }

        if (name[i] == '.') {
            i++;
            if (!name[i]) {
                plc_set_error("bad tag name \"%s\": it ends with a dot", name);
                return -1;
            }
            continue;
        }
        if (!name[i])
            break;

        plc_set_error("bad tag name \"%s\": unexpected '%c'", name, name[i]);
        return -1;
    }

    return n;      // always even: every segment above pads itself
}

// ---------------------------------------------------------------------------
//  The encapsulation frame. [proto 2]
// ---------------------------------------------------------------------------

static int encap_send(Plc *plc, AbState *st, unsigned cmd,
                      const unsigned char *data, int len)
{
    unsigned char hdr[24];
    int           n = 0;

    memset(hdr, 0, sizeof(hdr));
    w16(hdr, &n, cmd);
    w16(hdr, &n, (unsigned)len);
    w32(hdr, &n, st->session);
    // status, sender context and options all stay zero: requests are strictly
    // serialised on this socket, so there is nothing to correlate [proto 2.1].

    if (net_send(plc->sock, hdr, 24) < 0) {
        plc_set_error("plc '%s': %s", plc->name, net_error());
        return -1;
    }
    if (len > 0 && net_send(plc->sock, data, len) < 0) {
        plc_set_error("plc '%s': %s", plc->name, net_error());
        return -1;
    }

    st->last_tx_ms = plc_monotonic_ms();
    return 0;
}

// Non-blocking. 0 = not yet, 1 = a whole frame is in st->rx, -1 = broken.
static int encap_poll(Plc *plc, AbState *st)
{
    for (;;) {
        int want;

        if (st->rx_len < 24) {
            want = 24 - st->rx_len;
        } else {
            int total = 24 + (int)r16(st->rx, 2);
            if (total > AB_MAX_PACKET) {
                plc_set_error("plc '%s': reply of %d bytes is larger than the buffer",
                              plc->name, total);
                return -1;
            }
            want = total - st->rx_len;
            if (want <= 0)
                return 1;
        }

        int got = net_recv(plc->sock, st->rx + st->rx_len, want);
        if (got < 0) {
            plc_set_error("plc '%s': %s", plc->name, net_error());
            return -1;
        }
        if (got == 0)
            return 0;
        st->rx_len += got;
    }
}

// Checks the encapsulation status once a frame is in.
static int encap_check(Plc *plc, AbState *st)
{
    unsigned s = r32(st->rx, 8);
    if (s == 0)
        return 0;

    const char *text = encap_status_text(s);
    if (text) plc_set_error("plc '%s': %s", plc->name, text);
    else      plc_set_error("plc '%s': encapsulation status 0x%08X", plc->name, s);
    return -1;
}

// Send and wait. Only connect, write, and browse use this -- the tick loop's
// polling path never blocks.
static int encap_round_trip(Plc *plc, AbState *st, unsigned cmd,
                            const unsigned char *data, int len)
{
    st->rx_len = 0;
    if (encap_send(plc, st, cmd, data, len) < 0)
        return -1;

    int64_t deadline = plc_monotonic_ms() + AB_REQUEST_MS;
    for (;;) {
        int r = encap_poll(plc, st);
        if (r < 0)
            return -1;
        if (r == 1)
            break;
        if (plc_monotonic_ms() >= deadline) {
            plc_set_error("plc '%s': no reply within %d ms", plc->name, AB_REQUEST_MS);
            return -1;
        }
        net_sleep(1);
    }
    return encap_check(plc, st);
}

// ---------------------------------------------------------------------------
//  CIP inside the frame. [proto 2.7, 3.2]
// ---------------------------------------------------------------------------

// Wraps a CIP message in SendUnitData and sends it on the connection.
static int cip_send_connected(Plc *plc, AbState *st,
                              const unsigned char *cip, int cip_len)
{
    int n = 0;

    if (cip_len + 22 > AB_MAX_PACKET) {
        plc_set_error("plc '%s': request of %d bytes does not fit", plc->name, cip_len);
        return -1;
    }

    w32(st->tx, &n, 0);                     // interface handle: CIP
    w16(st->tx, &n, 0);                     // timeout: the connection has its own
    w16(st->tx, &n, 2);                     // two CPF items
    w16(st->tx, &n, 0x00A1); w16(st->tx, &n, 4); w32(st->tx, &n, st->conn_id_ot);
    w16(st->tx, &n, 0x00B1); w16(st->tx, &n, (unsigned)(cip_len + 2));
    st->seq++;
    w16(st->tx, &n, st->seq);
    memcpy(st->tx + n, cip, (size_t)cip_len);
    n += cip_len;

    return encap_send(plc, st, ENCAP_SENDUNIT, st->tx, n);
}

// Wraps a CIP message in SendRRData -- unconnected, for the opens only.
static int cip_send_unconnected(Plc *plc, AbState *st,
                                const unsigned char *cip, int cip_len)
{
    int n = 0;

    w32(st->tx, &n, 0);
    w16(st->tx, &n, 5);                     // encapsulation timeout, seconds
    w16(st->tx, &n, 2);
    w16(st->tx, &n, 0x0000); w16(st->tx, &n, 0);
    w16(st->tx, &n, 0x00B2); w16(st->tx, &n, (unsigned)cip_len);
    memcpy(st->tx + n, cip, (size_t)cip_len);
    n += cip_len;

    return encap_round_trip(plc, st, ENCAP_SENDRRDATA, st->tx, n);
}

// Finds the CIP message inside the CPF item list of a reply.
static int cip_reply(Plc *plc, AbState *st, int connected,
                     const unsigned char **cip, int *cip_len)
{
    int total = 24 + (int)r16(st->rx, 2);
    int n     = 24 + 4 + 2;                 // header, interface handle, timeout
    unsigned want = connected ? 0x00B1u : 0x00B2u;

    if (n + 2 > total)
        goto bad;

    int items = (int)r16(st->rx, n);
    n += 2;

    for (int i = 0; i < items; i++) {
        if (n + 4 > total)
            goto bad;
        unsigned type = r16(st->rx, n);
        int      len  = (int)r16(st->rx, n + 2);
        n += 4;
        if (n + len > total)
            goto bad;

        if (type == want) {
            const unsigned char *p = st->rx + n;
            if (connected) {
                if (len < 2)
                    goto bad;
                p   += 2;                   // the sequence count [proto 2.7]
                len -= 2;
            }
            *cip     = p;
            *cip_len = len;
            return 0;
        }
        n += len;
    }

bad:
    plc_set_error("plc '%s': malformed reply", plc->name);
    return -1;
}

// Splits a CIP reply into its general status and its data. The additional
// status is variable length, so the data offset is not fixed [proto 3.2].
static int cip_status(const unsigned char *cip, int len, unsigned *ext,
                      const unsigned char **data, int *data_len)
{
    if (len < 4)
        return -1;

    int add = cip[3];
    int off = 4 + add * 2;
    if (off > len)
        return -1;

    *ext      = (add >= 1) ? r16(cip, 4) : 0;
    *data     = cip + off;
    *data_len = len - off;
    return cip[2];
}

// ---------------------------------------------------------------------------
//  Connect. Section 12.10: all three steps must pass. A session that registers
//  proves only that the Ethernet module is alive -- a missing, faulted, or
//  wrongly addressed processor surfaces at the Forward Open and nowhere before.
// ---------------------------------------------------------------------------

static int forward_open(Plc *plc, AbState *st, int size)
{
    unsigned char cip[192];
    int           c = 0;
    int           large = (size > 511);

    w8(cip, &c, large ? CIP_LARGE_OPEN : CIP_FORWARD_OPEN);
    w8(cip, &c, 2);
    w8(cip, &c, 0x20); w8(cip, &c, 0x06);           // Connection Manager
    w8(cip, &c, 0x24); w8(cip, &c, 0x01);

    st->conn_serial++;

    w8 (cip, &c, 0x06);                     // 2^6 = 64 ms per tick
    w8 (cip, &c, 157);                      // ~10 s
    w32(cip, &c, 0);                        // O->T id: the target assigns it
    w32(cip, &c, 0x50000000u + st->conn_serial);    // T->O id: ours
    w16(cip, &c, st->conn_serial);
    w16(cip, &c, AB_VENDOR_ID);
    w32(cip, &c, AB_SERIAL);
    w8 (cip, &c, 7);                        // timeout multiplier x512
    w8 (cip, &c, 0); w8(cip, &c, 0); w8(cip, &c, 0);

    // Point-to-point, low priority, variable size, both directions [proto 4.2].
    w32(cip, &c, 1000000);                  // O->T RPI, microseconds
    if (large) w32(cip, &c, 0x42000000u | (unsigned)size);
    else       w16(cip, &c, 0x4200u | (unsigned)size);
    w32(cip, &c, 1000000);                  // T->O RPI
    if (large) w32(cip, &c, 0x42000000u | (unsigned)size);
    else       w16(cip, &c, 0x4200u | (unsigned)size);

    w8(cip, &c, 0xA3);                      // server, application trigger, class 3

    // Connection path: the route, then the Message Router.
    w8(cip, &c, (unsigned)((st->route_len + 4) / 2));
    memcpy(cip + c, st->route, (size_t)st->route_len);
    c += st->route_len;
    w8(cip, &c, 0x20); w8(cip, &c, 0x02);
    w8(cip, &c, 0x24); w8(cip, &c, 0x01);

    if (cip_send_unconnected(plc, st, cip, c) < 0)
        return -1;

    const unsigned char *rep;
    int                  rep_len;
    if (cip_reply(plc, st, 0, &rep, &rep_len) < 0)
        return -1;

    unsigned             ext;
    const unsigned char *d;
    int                  dl;
    int gs = cip_status(rep, rep_len, &ext, &d, &dl);

    if (gs != 0) {
        char text[160];
        cip_error_text(gs, ext, text, (int)sizeof(text));
        plc_set_error("plc '%s': Forward Open refused: %s", plc->name, text);
        return -1;
    }
    if (dl < 26) {
        plc_set_error("plc '%s': short Forward Open reply", plc->name);
        return -1;
    }

    st->conn_id_ot = r32(d, 0);             // what we send on [proto 4.2]
    st->conn_id_to = r32(d, 4);
    st->max_packet = size;
    st->seq        = 0;
    return 0;
}

int abcip_connect(Plc *plc)
{
    char          ip[MAX_ADDRESS];
    unsigned char route[AB_MAX_ROUTE];
    int           route_len;

    route_len = abcip_parse_address(plc->address, ip, (int)sizeof(ip),
                                    route, (int)sizeof(route));
    if (route_len < 0)
        return -1;                          // the reason is already set

    int sock = net_connect(ip, AB_PORT, AB_CONNECT_MS);
    if (sock < 0) {
        plc_set_error("plc '%s': %s", plc->name, net_error());
        return -1;
    }

    AbState *st = (AbState *)calloc(1, sizeof(AbState));
    if (!st) {
        net_close(sock);
        plc_set_error("plc '%s': out of memory", plc->name);
        return -1;
    }

    plc->sock  = sock;
    plc->state = st;
    memcpy(st->route, route, (size_t)route_len);
    st->route_len  = route_len;
    st->last_tx_ms = plc_monotonic_ms();

    // RegisterSession [proto 2.4].
    unsigned char reg[4];
    int           n = 0;
    w16(reg, &n, 1);                        // protocol version
    w16(reg, &n, 0);                        // options
    if (encap_round_trip(plc, st, ENCAP_REGISTER, reg, n) < 0)
        goto failed;
    st->session = r32(st->rx, 4);

    // Forward Open: large, then standard. A smaller connection is only slower,
    // never broken -- the batching in poll_begin splits either way (12.4).
    if (forward_open(plc, st, AB_LARGE_SIZE) < 0) {
        if (forward_open(plc, st, AB_SMALL_SIZE) < 0)
            goto failed;
    }
    return 0;

failed:
    net_close(sock);
    free(st);
    plc->sock  = -1;
    plc->state = 0;
    return -1;
}

void abcip_disconnect(Plc *plc)
{
    AbState *st = state_of(plc);

    if (st) {
        // Both are best-effort: closing the socket achieves the same thing. The
        // Forward Close is still worth attempting, because a processor has a
        // bounded connection pool and an abandoned connection sits in it until
        // its watchdog expires [proto 4.3].
        if (st->conn_id_ot) {
            unsigned char cip[64];
            int           c = 0;
            w8(cip, &c, CIP_FORWARD_CLOSE);
            w8(cip, &c, 2);
            w8(cip, &c, 0x20); w8(cip, &c, 0x06);
            w8(cip, &c, 0x24); w8(cip, &c, 0x01);
            w8 (cip, &c, 0x06);
            w8 (cip, &c, 157);
            w16(cip, &c, st->conn_serial);
            w16(cip, &c, AB_VENDOR_ID);
            w32(cip, &c, AB_SERIAL);
            w8 (cip, &c, (unsigned)((st->route_len + 4) / 2));
            w8 (cip, &c, 0);
            memcpy(cip + c, st->route, (size_t)st->route_len);
            c += st->route_len;
            w8(cip, &c, 0x20); w8(cip, &c, 0x02);
            w8(cip, &c, 0x24); w8(cip, &c, 0x01);
            cip_send_unconnected(plc, st, cip, c);
        }
        if (st->session)
            encap_send(plc, st, ENCAP_UNREGISTER, 0, 0);
        free(st);
    }

    if (plc->sock >= 0)
        net_close(plc->sock);
    plc->sock  = -1;
    plc->state = 0;
}

// ---------------------------------------------------------------------------
//  Polling. Section 12.7: a group becomes one or more Multiple Service Packets,
//  and poll_read returning 0 is what lets one poll_begin span several ticks.
// ---------------------------------------------------------------------------

static Value bad_value(unsigned char type)
{
    Value v;
    v.type = type;
    v.good = 0;
    v.i    = 0;
    v.f    = 0.0f;
    return v;
}

// Packs from sent_upto and sends one packet.
// 1 = nothing left to send, 0 = sent, -1 = broken.
static int send_batch(Plc *plc, AbState *st, Tag *tags, int count)
{
    unsigned char member[AB_MAX_PACKET];
    int           member_off[MAX_TAGS];
    int           member_len = 0;
    int           n          = 0;

    // MSP overhead: service, path size, the four path bytes, then the count.
    int req_budget = 6 + 2;
    int rep_budget = 2;

    while (st->sent_upto < count) {
        unsigned char path[AB_MAX_PATH];
        int           ti   = st->sent_upto;
        int           plen = abcip_build_tag_path(tags[ti].name, path, (int)sizeof(path));

        if (plen < 0) {
            // Section 12.6: a name that will not parse fails that tag, not the
            // group. results[ti] is already bad; the reason is in the error
            // buffer for whoever looks.
            st->sent_upto++;
            continue;
        }

        int one_req = 2 + 1 + 1 + plen + 2;     // offset, service, size, path, count
        int one_rep = 2 + 4 + 2 + 8;            // offset, reply header, type, value

        if (n > 0 && (req_budget + one_req > st->max_packet ||
                      rep_budget + one_rep > st->max_packet))
            break;

        if (member_len + one_req > (int)sizeof(member))
            break;

        member_off[n] = member_len;
        member[member_len++] = CIP_READ_TAG;
        member[member_len++] = (unsigned char)(plen / 2);
        memcpy(member + member_len, path, (size_t)plen);
        member_len += plen;
        member[member_len++] = 1;               // one element
        member[member_len++] = 0;

        st->member_tag[n] = ti;
        n++;
        req_budget += one_req;
        rep_budget += one_rep;
        st->sent_upto++;
    }

    st->member_count = n;
    if (n == 0)
        return 1;

    unsigned char cip[AB_MAX_PACKET];
    int           c = 0;

    w8(cip, &c, CIP_MULTIPLE);
    w8(cip, &c, 2);
    w8(cip, &c, 0x20); w8(cip, &c, 0x02);       // Message Router
    w8(cip, &c, 0x24); w8(cip, &c, 0x01);

    w16(cip, &c, (unsigned)n);
    for (int i = 0; i < n; i++)
        w16(cip, &c, (unsigned)(2 + 2 * n + member_off[i]));
    memcpy(cip + c, member, (size_t)member_len);
    c += member_len;

    if (cip_send_connected(plc, st, cip, c) < 0)
        return -1;

    st->rx_len = 0;
    return 0;
}

// Unpacks one Multiple Service Packet reply into results[].
static int take_batch(Plc *plc, AbState *st, Tag *tags)
{
    const unsigned char *cip;
    int                  cip_len;
    if (cip_reply(plc, st, 1, &cip, &cip_len) < 0)
        return -1;

    unsigned             ext;
    const unsigned char *d;
    int                  dl;
    int gs = cip_status(cip, cip_len, &ext, &d, &dl);

    if (gs < 0) {
        plc_set_error("plc '%s': malformed reply", plc->name);
        return -1;
    }
    // 0x1E means at least one member failed, which is not a batch failure --
    // and firmware varies on whether it says so, so every member is checked
    // regardless of what this says [proto 9].
    if (gs != 0 && gs != 0x1E) {
        char text[160];
        cip_error_text(gs, ext, text, (int)sizeof(text));
        plc_set_error("plc '%s': read failed: %s", plc->name, text);
        return -1;
    }
    if (dl < 2) {
        plc_set_error("plc '%s': short reply", plc->name);
        return -1;
    }

    int n = (int)r16(d, 0);
    if (n != st->member_count) {
        plc_set_error("plc '%s': asked for %d values, got %d",
                      plc->name, st->member_count, n);
        return -1;
    }
    if (2 + 2 * n > dl) {
        plc_set_error("plc '%s': short reply", plc->name);
        return -1;
    }

    for (int i = 0; i < n; i++) {
        int off  = (int)r16(d, 2 + 2 * i);
        int next = (i + 1 < n) ? (int)r16(d, 2 + 2 * (i + 1)) : dl;
        if (off < 0 || off >= dl || next > dl || next <= off)
            continue;                           // leave that one bad

        const unsigned char *m     = d + off;
        int                  m_len = next - off;
        int                  ti    = st->member_tag[i];

        unsigned             mext;
        const unsigned char *md;
        int                  mdl;
        int mgs = cip_status(m, m_len, &mext, &md, &mdl);

        if (mgs != 0) {
            char text[160];
            cip_error_text(mgs, mext, text, (int)sizeof(text));
            plc_set_error("tag '%s': %s", tags[ti].name, text);
            continue;
        }
        if (mdl < 2)
            continue;

        // A structure answers with four type bytes rather than two, and section
        // 12.1 does not read structures -- decode_value rejects it by name.
        abcip_decode_value(r16(md, 0), md + 2, mdl - 2, tags[ti].type, &st->results[ti]);
    }
    return 0;
}

int abcip_poll_begin(Plc *plc, Tag *tags, int count)
{
    AbState *st = state_of(plc);

    if (!st) {
        plc_set_error("plc '%s' is not connected", plc->name);
        return -1;
    }
    if (count > MAX_TAGS)
        count = MAX_TAGS;

    st->sent_upto   = 0;
    st->awaiting    = 0;
    st->rx_len      = 0;
    st->deadline_ms = plc_monotonic_ms() + AB_REQUEST_MS;

    for (int i = 0; i < count; i++)
        st->results[i] = bad_value(tags[i].type);

    int r = send_batch(plc, st, tags, count);
    if (r < 0)
        return -1;
    if (r == 0)
        st->awaiting = 1;
    return 0;
}

int abcip_poll_read(Plc *plc, Tag *tags, int count, Value *out)
{
    AbState *st = state_of(plc);

    if (!st) {
        plc_set_error("plc '%s' is not connected", plc->name);
        return -1;
    }
    if (count > MAX_TAGS)
        count = MAX_TAGS;

    if (st->awaiting) {
        // Section 12.10: the poll timeout the tick loop never had. The engine
        // already treats -1 as a drop, which is exactly the recovery a class-3
        // connection needs -- a late reply would otherwise be matched against
        // the next request's sequence count.
        if (plc_monotonic_ms() > st->deadline_ms) {
            plc_set_error("plc '%s': no reply within %d ms", plc->name, AB_REQUEST_MS);
            return -1;
        }

        int r = encap_poll(plc, st);
        if (r < 0)
            return -1;
        if (r == 0)
            return 0;
        if (encap_check(plc, st) < 0)
            return -1;
        if (take_batch(plc, st, tags) < 0)
            return -1;

        st->awaiting = 0;
        st->rx_len   = 0;
    }

    int r = send_batch(plc, st, tags, count);
    if (r < 0)
        return -1;
    if (r == 0) {
        st->awaiting = 1;
        return 0;
    }

    memcpy(out, st->results, sizeof(Value) * (size_t)count);
    return 1;
}

// ---------------------------------------------------------------------------
//  Write. Section 12.11.
// ---------------------------------------------------------------------------

int abcip_write(Plc *plc, Tag *tag, Value v)
{
    AbState *st = state_of(plc);

    if (!st) {
        plc_set_error("plc '%s' is not connected", plc->name);
        return -1;
    }
    if (st->awaiting) {
        // One request in flight per device (section 5.4). The engine keeps the
        // request queued and tries again next tick.
        plc_set_error("plc '%s' is busy", plc->name);
        return -1;
    }

    unsigned char path[AB_MAX_PATH];
    int           plen = abcip_build_tag_path(tag->name, path, (int)sizeof(path));
    if (plen < 0)
        return -1;

    unsigned char cip[AB_MAX_PATH + 32];
    int           c  = 0;
    unsigned      ct = abcip_cip_type_for(tag->type);

    w8(cip, &c, CIP_WRITE_TAG);
    w8(cip, &c, (unsigned)(plen / 2));
    memcpy(cip + c, path, (size_t)plen);
    c += plen;
    w16(cip, &c, ct);
    w16(cip, &c, 1);                        // one element

    switch (tag->type) {
    case TAG_BOOL: w8 (cip, &c, v.i ? 0xFF : 0x00); break;
    case TAG_INT:  w16(cip, &c, (unsigned)v.i);     break;
    case TAG_DINT: w32(cip, &c, (unsigned)v.i);     break;
    case TAG_REAL: {
        unsigned bits;
        memcpy(&bits, &v.f, sizeof(bits));
        w32(cip, &c, bits);
        break;
    }
    default:
        plc_set_error("tag '%s': no CIP type for %s", tag->name, plc_type_name(tag->type));
        return -1;
    }

    st->rx_len = 0;
    if (cip_send_connected(plc, st, cip, c) < 0)
        return -1;

    int64_t deadline = plc_monotonic_ms() + AB_REQUEST_MS;
    for (;;) {
        int r = encap_poll(plc, st);
        if (r < 0)
            return -1;
        if (r == 1)
            break;
        if (plc_monotonic_ms() >= deadline) {
            plc_set_error("plc '%s': the write was not answered within %d ms",
                          plc->name, AB_REQUEST_MS);
            return -1;
        }
        net_sleep(1);
    }
    if (encap_check(plc, st) < 0)
        return -1;

    const unsigned char *rep;
    int                  rep_len;
    if (cip_reply(plc, st, 1, &rep, &rep_len) < 0)
        return -1;

    unsigned             ext;
    const unsigned char *d;
    int                  dl;
    int gs = cip_status(rep, rep_len, &ext, &d, &dl);
    (void)d; (void)dl;

    if (gs != 0) {
        char text[160];
        cip_error_text(gs, ext, text, (int)sizeof(text));
        plc_set_error("write to '%s' refused: %s", tag->name, text);
        return -1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
//  One raw request, for diagnostics. See abcip.h.
// ---------------------------------------------------------------------------

int abcip_request(Plc *plc, const unsigned char *cip, int len, unsigned *ext,
                  const unsigned char **data, int *data_len)
{
    AbState *st = state_of(plc);

    if (!st) {
        plc_set_error("plc '%s' is not connected", plc->name);
        return -1;
    }
    if (st->awaiting) {
        plc_set_error("plc '%s' is busy", plc->name);
        return -1;
    }

    st->rx_len = 0;
    if (cip_send_connected(plc, st, cip, len) < 0)
        return -1;

    int64_t deadline = plc_monotonic_ms() + AB_REQUEST_MS;
    for (;;) {
        int r = encap_poll(plc, st);
        if (r < 0)
            return -1;
        if (r == 1)
            break;
        if (plc_monotonic_ms() >= deadline) {
            plc_set_error("plc '%s': no reply within %d ms", plc->name, AB_REQUEST_MS);
            return -1;
        }
        net_sleep(1);
    }
    if (encap_check(plc, st) < 0)
        return -1;

    const unsigned char *rep;
    int                  rep_len;
    if (cip_reply(plc, st, 1, &rep, &rep_len) < 0)
        return -1;

    int gs = cip_status(rep, rep_len, ext, data, data_len);
    if (gs < 0) {
        plc_set_error("plc '%s': malformed reply", plc->name);
        return -1;
    }
    if (gs != 0) {
        char text[160];
        cip_error_text(gs, *ext, text, (int)sizeof(text));
        plc_set_error("plc '%s': %s", plc->name, text);
    }
    return gs;
}

// ---------------------------------------------------------------------------
//  Browse. Section 12.9: atomic, non-array, controller-scope tags.
// ---------------------------------------------------------------------------

int abcip_browse(Plc *plc, char names[][MAX_NAME], unsigned char *types, int max)
{
    AbState *st = state_of(plc);

    if (!st) {
        plc_set_error("plc '%s' is not connected", plc->name);
        return -1;
    }

    unsigned instance = 0;
    int found = 0, n_struct = 0, n_array = 0, n_system = 0, n_type = 0;
    int truncated = 0;

    for (;;) {
        unsigned char cip[32];
        int           c = 0;

        w8(cip, &c, CIP_GET_INST_LIST);
        if (instance <= 0xFFFF) {
            w8(cip, &c, 3);
            w8(cip, &c, 0x20); w8(cip, &c, 0x6B);
            w8(cip, &c, 0x25); w8(cip, &c, 0x00); w16(cip, &c, instance);
        } else {
            w8(cip, &c, 4);
            w8(cip, &c, 0x20); w8(cip, &c, 0x6B);
            w8(cip, &c, 0x26); w8(cip, &c, 0x00); w32(cip, &c, instance);
        }
        w16(cip, &c, 2);                    // two attributes
        w16(cip, &c, 1);                    // symbol name
        w16(cip, &c, 2);                    // symbol type

        st->rx_len = 0;
        if (cip_send_connected(plc, st, cip, c) < 0)
            return -1;

        int64_t deadline = plc_monotonic_ms() + AB_REQUEST_MS;
        for (;;) {
            int r = encap_poll(plc, st);
            if (r < 0)
                return -1;
            if (r == 1)
                break;
            if (plc_monotonic_ms() >= deadline) {
                plc_set_error("plc '%s': the browse was not answered within %d ms",
                              plc->name, AB_REQUEST_MS);
                return -1;
            }
            net_sleep(1);
        }
        if (encap_check(plc, st) < 0)
            return -1;

        const unsigned char *rep;
        int                  rep_len;
        if (cip_reply(plc, st, 1, &rep, &rep_len) < 0)
            return -1;

        unsigned             ext;
        const unsigned char *d;
        int                  dl;
        int gs = cip_status(rep, rep_len, &ext, &d, &dl);

        if (gs != 0 && gs != 0x06) {
            char text[160];
            cip_error_text(gs, ext, text, (int)sizeof(text));
            plc_set_error("plc '%s': browse failed: %s", plc->name, text);
            return -1;
        }

        int      n    = 0;
        unsigned last = instance;

        while (n + 6 <= dl) {
            unsigned inst = r32(d, n);      n += 4;
            int      nl   = (int)r16(d, n); n += 2;
            if (n + nl + 2 > dl)
                break;

            char nm[MAX_NAME];
            int  cut = (nl < MAX_NAME - 1) ? nl : MAX_NAME - 1;
            memcpy(nm, d + n, (size_t)cut);
            nm[cut] = 0;
            n += nl;

            unsigned stype = r16(d, n);
            n += 2;
            last = inst;

            // The filters of section 12.9, in the order that reads best.
            if (nm[0] == '_' && nm[1] == '_')          { n_system++; continue; }
            if (strncmp(nm, "Program:", 8) == 0)       { n_system++; continue; }
            if (stype & 0x1000)                        { n_system++; continue; }
            if (stype & 0x8000)                        { n_struct++; continue; }
            if ((stype >> 13) & 0x03)                  { n_array++;  continue; }

            int tt = tag_type_for_cip(stype & 0x00FF);
            if (tt < 0)                                { n_type++;   continue; }

            if (found >= max) {
                truncated = 1;
                continue;
            }
            snprintf(names[found], MAX_NAME, "%s", nm);
            types[found] = (unsigned char)tt;
            found++;
        }

        if (gs != 0x06)
            break;
        if (last == instance && n == 0) {
            plc_set_error("plc '%s': the browse stopped making progress", plc->name);
            return -1;
        }
        instance = last + 1;
    }

    // Section 12.9: report what was left out, so a browse that returns a third
    // of a controller does not look like the whole of it.
    int skipped = n_struct + n_array + n_system + n_type;
    if (truncated)
        plc_set_error("browse: %d tags listed, more than the %d there was room for; "
                      "%d skipped (%d structures, %d arrays, %d system, %d unsupported types)",
                      found, max, skipped, n_struct, n_array, n_system, n_type);
    else if (skipped)
        plc_set_error("browse: %d tags listed, %d skipped "
                      "(%d structures, %d arrays, %d system, %d unsupported types)",
                      found, skipped, n_struct, n_array, n_system, n_type);

    return found;
}

// ---------------------------------------------------------------------------
//  Idle. Section 12.10: the target's encapsulation session inactivity timeout
//  is a device-side setting we do not control, so a project whose only group
//  has a long period would drop between polls without this.
// ---------------------------------------------------------------------------

int abcip_idle(Plc *plc)
{
    AbState *st = state_of(plc);

    if (!st || st->awaiting)
        return 0;
    if (plc_monotonic_ms() - st->last_tx_ms < AB_IDLE_MS)
        return 0;

    // NOP takes no reply, so there is nothing to wait for and nothing to read.
    return encap_send(plc, st, ENCAP_NOP, 0, 0);
}
