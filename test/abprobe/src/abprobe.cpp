// abprobe -- a read-only probe of an Allen-Bradley Logix processor.
//
// Runs the library's abcip protocol against a real processor, step by step, and
// writes everything to a log file: every step's result, every value read, and a
// hex dump of every byte sent and received. Built for one trip to a PLC that the
// developer cannot reach -- the log is the whole of what comes back, so it errs
// on the side of too much.
//
// It never writes. It does not call the write entry, and the packet trace refuses to
// let any request leave the machine unless its service is on a short list of
// reads (guard_send below). A request that is not on the list stops the program
// before a byte of it is sent.
//
// Usage:  abprobe [config.ini]
// The ini defaults to abprobe.ini beside the exe, and the log lands beside the ini.

#include "plc.hpp"
#include "abcip.hpp"
#include "net.hpp"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define MAX_CONFIG_TAGS 64
#define MAX_SYMBOLS 8192
#define MAX_BROWSE 4096
#define MAX_STEPS 64
#define POLL_SET_MAX 64

// ---------------------------------------------------------------------------
//  Configuration, from the ini.
// ---------------------------------------------------------------------------

struct ConfigTag
{
    char name[MAX_NAME];
    int type; // TAG_*, or -1 for auto
};

struct Config
{
    char address[MAX_ADDRESS];
    int poll_seconds;
    int poll_period_ms;
    int idle_seconds;
    int reconnects;
    int tag_count;
    ConfigTag tags[MAX_CONFIG_TAGS];
};

static Config probe_config;

// ---------------------------------------------------------------------------
//  The log. Every line goes to the file; the ones that matter also go to the
//  console. Flushed after every write, so a crash still leaves a usable log.
// ---------------------------------------------------------------------------

static FILE* probe_log;
static int64_t probe_start_ms;
static char probe_log_path[MAX_PATH_CHARS];

static double elapsed_s(void)
{
    return (double)(plc_monotonic_ms() - probe_start_ms) / 1000.0;
}

static void vlog(int to_console, const char* fmt, va_list ap)
{
    char line[2048];
    vsnprintf(line, sizeof(line), fmt, ap);

    if (probe_log)
    {
        fprintf(probe_log, "[%9.3f] %s\n", elapsed_s(), line);
        fflush(probe_log);
    }
    if (to_console)
    {
        printf("%s\n", line);
    }
}

// To the file and the console.
static void say(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(1, fmt, ap);
    va_end(ap);
}

// To the file only.
static void note(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(0, fmt, ap);
    va_end(ap);
}

static void log_hex(const unsigned char* b, int len)
{
    if (!probe_log)
    {
        return;
    }

    for (int off = 0; off < len; off += 16)
    {
        char line[128];
        int n = snprintf(line, sizeof(line), "            %04X  ", off);

        for (int i = 0; i < 16; i++)
        {
            if (off + i < len)
            {
                n += snprintf(line + n, sizeof(line) - n, "%02X ", b[off + i]);
            }
            else
            {
                n += snprintf(line + n, sizeof(line) - n, "   ");
            }
        }
        n += snprintf(line + n, sizeof(line) - n, " ");
        for (int i = 0; i < 16 && off + i < len; i++)
        {
            unsigned char c = b[off + i];
            line[n++] = (c >= 32 && c < 127) ? (char)c : '.';
        }
        line[n] = 0;
        fprintf(probe_log, "%s\n", line);
    }
    fflush(probe_log);
}

// ---------------------------------------------------------------------------
//  Steps, for the summary at the end.
// ---------------------------------------------------------------------------

struct Step
{
    char name[64];
    int ok;
    char detail[256];
};

static Step probe_steps[MAX_STEPS];
static int probe_step_count;

static void step_result(const char* name, int ok, const char* fmt, ...)
{
    char detail[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);

    say("%s  %s: %s", ok ? "PASS" : "FAIL", name, detail);

    if (probe_step_count < MAX_STEPS)
    {
        Step* s = &probe_steps[probe_step_count++];
        snprintf(s->name, sizeof(s->name), "%s", name);
        snprintf(s->detail, sizeof(s->detail), "%s", detail);
        s->ok = ok;
    }
}

static void heading(const char* text)
{
    say("");
    say("==== %s ====", text);
}

// ---------------------------------------------------------------------------
//  Little-endian readers, for decoding replies here.
// ---------------------------------------------------------------------------

static unsigned rd16(const unsigned char* b, int off)
{
    return (unsigned)b[off] | ((unsigned)b[off + 1] << 8);
}

static unsigned rd32(const unsigned char* b, int off)
{
    return rd16(b, off) | (rd16(b, off + 2) << 16);
}

// ---------------------------------------------------------------------------
//  The packet trace and the read-only guard.
//
//  encap_send in abcip.cpp sends the 24-byte encapsulation header and the body
//  as two buffers, so a header that announces a body is remembered and the next
//  buffer is checked as that body.
// ---------------------------------------------------------------------------

static int probe_body_cmd = -1;   // a header just went out announcing this body
static int probe_connected_sends; // SendUnitData frames: one per connected request

static const char* encap_name(unsigned cmd)
{
    switch (cmd)
    {
        case 0x0000:
            return "NOP";
        case 0x0063:
            return "ListIdentity";
        case 0x0065:
            return "RegisterSession";
        case 0x0066:
            return "UnRegisterSession";
        case 0x006F:
            return "SendRRData";
        case 0x0070:
            return "SendUnitData";
        default:
            return "?";
    }
}

// Services a connected request may carry. All reads.
static int connected_service_ok(unsigned svc)
{
    switch (svc)
    {
        case 0x01: // Get_Attributes_All
        case 0x03: // Get_Attribute_List
        case 0x0E: // Get_Attribute_Single
        case 0x4C: // Read Tag
        case 0x52: // Read Tag Fragmented
        case 0x55: // Get_Instance_Attribute_List
            return 1;
        default:
            return 0;
    }
}

static void safety_stop(const char* why, const unsigned char* b, int len)
{
    say("");
    say("SAFETY STOP: %s", why);
    say("The request was never sent (at most its 24-byte header). The program exits here.");
    log_hex(b, len);
    if (probe_log)
    {
        fclose(probe_log);
    }
    exit(3);
}

static void guard_body(unsigned cmd, const unsigned char* b, int len)
{
    char why[160];

    if (cmd == 0x006F)
    {
        // Unconnected: interface 4, timeout 2, item count 2, null item 4,
        // data item header 4, then CIP at 16. Only the opens and the close.
        if (len < 17)
        {
            safety_stop("SendRRData body too short to check", b, len);
        }
        unsigned svc = b[16];
        if (svc != 0x54 && svc != 0x5B && svc != 0x4E)
        {
            snprintf(why, sizeof(why), "unconnected service 0x%02X is not on the read-only list",
                     svc);
            safety_stop(why, b, len);
        }
        return;
    }

    if (cmd == 0x0070)
    {
        // Connected: interface 4, timeout 2, item count 2, address item 8,
        // data item header 4, sequence 2, then CIP at 22.
        if (len < 23)
        {
            safety_stop("SendUnitData body too short to check", b, len);
        }
        probe_connected_sends++;

        unsigned svc = b[22];
        if (svc != 0x0A)
        {
            if (!connected_service_ok(svc))
            {
                snprintf(why, sizeof(why), "connected service 0x%02X is not on the read-only list",
                         svc);
                safety_stop(why, b, len);
            }
            return;
        }

        // Multiple Service Packet: every member is checked.
        const unsigned char* msp = b + 22;
        int mlen = len - 22;
        if (mlen < 2)
        {
            safety_stop("Multiple Service Packet too short to check", b, len);
        }
        int q = 2 + 2 * msp[1];
        if (q + 2 > mlen)
        {
            safety_stop("Multiple Service Packet too short to check", b, len);
        }
        int count = (int)rd16(msp, q);
        if (q + 2 + 2 * count > mlen)
        {
            safety_stop("Multiple Service Packet offsets run off the end", b, len);
        }
        for (int i = 0; i < count; i++)
        {
            int off = q + (int)rd16(msp, q + 2 + 2 * i);
            if (off >= mlen)
            {
                safety_stop("Multiple Service Packet member out of range", b, len);
            }
            if (!connected_service_ok(msp[off]))
            {
                snprintf(why, sizeof(why),
                         "Multiple Service Packet member %d has service 0x%02X, "
                         "not on the read-only list",
                         i, msp[off]);
                safety_stop(why, b, len);
            }
        }
        return;
    }

    if (cmd == 0x0065)
    {
        return;
    }

    snprintf(why, sizeof(why), "a body for encapsulation command 0x%04X", cmd);
    safety_stop(why, b, len);
}

static void guard_send(const unsigned char* b, int len)
{
    if (probe_body_cmd >= 0)
    {
        unsigned cmd = (unsigned)probe_body_cmd;
        probe_body_cmd = -1;
        guard_body(cmd, b, len);
        return;
    }

    if (len < 24)
    {
        safety_stop("a send that does not start with an encapsulation header", b, len);
    }

    unsigned cmd = rd16(b, 0);
    int body = (int)rd16(b, 2);
    if (cmd != 0x0000 && cmd != 0x0063 && cmd != 0x0065 && cmd != 0x0066 && cmd != 0x006F &&
        cmd != 0x0070)
    {
        char why[96];
        snprintf(why, sizeof(why), "encapsulation command 0x%04X is not on the list", cmd);
        safety_stop(why, b, len);
    }

    if (body > 0)
    {
        if (len == 24)
        {
            probe_body_cmd = (int)cmd;
        }
        else
        {
            guard_body(cmd, b + 24, len - 24);
        }
    }
}

// Receive bytes still owed to the frame whose header last arrived. The library
// reads the 24-byte header first and the body after, so a chunk that arrives
// with nothing owed starts a frame.
static int probe_rx_owed;

static void trace(int sock, int sending, const unsigned char* b, int len)
{
    int header = 0;

    if (sending)
    {
        int was_body = probe_body_cmd >= 0;
        guard_send(b, len);
        header = !was_body && len >= 24;
    }
    else if (probe_rx_owed <= 0 && len >= 24)
    {
        header = 1;
        probe_rx_owed = (int)rd16(b, 2) - (len - 24);
    }
    else
    {
        probe_rx_owed -= len;
    }

    if (header)
    {
        unsigned cmd = rd16(b, 0);
        note("%s %d bytes, socket %d: %s (0x%04X) length %u session 0x%08X status 0x%08X",
             sending ? "SEND" : "RECV", len, sock, encap_name(cmd), cmd, rd16(b, 2), rd32(b, 4),
             rd32(b, 8));
    }
    else
    {
        note("%s %d bytes, socket %d", sending ? "SEND" : "RECV", len, sock);
    }
    log_hex(b, len);
}

// ---------------------------------------------------------------------------
//  The ini. [plc] address; [run] numbers; [tags] name = type.
// ---------------------------------------------------------------------------

static char* trim(char* s)
{
    while (*s == ' ' || *s == '\t')
    {
        s++;
    }
    char* e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
    {
        *--e = 0;
    }
    return s;
}

static int load_config(const char* path, Config* c)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->address, sizeof(c->address), "172.24.169.10/1/0");
    c->poll_seconds = 30;
    c->poll_period_ms = 100;
    c->idle_seconds = 90;
    c->reconnects = 3;

    FILE* f = fopen(path, "r");
    if (!f)
    {
        say("cannot open %s", path);
        return -1;
    }

    say("config %s:", path);

    char section[32] = "";
    char raw[512];
    int line_no = 0, errors = 0;

    while (fgets(raw, sizeof(raw), f))
    {
        line_no++;
        note("    | %s", trim(raw));

        char* s = trim(raw);
        if (!*s || *s == ';' || *s == '#')
        {
            continue;
        }

        if (*s == '[')
        {
            char* e = strchr(s, ']');
            if (!e)
            {
                say("%s:%d: section header with no ']'", path, line_no);
                errors++;
                continue;
            }
            *e = 0;
            snprintf(section, sizeof(section), "%s", trim(s + 1));
            continue;
        }

        char* eq = strchr(s, '=');
        if (!eq)
        {
            say("%s:%d: expected name = value", path, line_no);
            errors++;
            continue;
        }
        *eq = 0;
        char* key = trim(s);
        char* val = trim(eq + 1);

        if (_stricmp(section, "plc") == 0 && _stricmp(key, "address") == 0)
        {
            snprintf(c->address, sizeof(c->address), "%s", val);
        }
        else if (_stricmp(section, "run") == 0 && _stricmp(key, "poll_seconds") == 0)
        {
            c->poll_seconds = atoi(val);
        }
        else if (_stricmp(section, "run") == 0 && _stricmp(key, "poll_period_ms") == 0)
        {
            c->poll_period_ms = atoi(val);
        }
        else if (_stricmp(section, "run") == 0 && _stricmp(key, "idle_seconds") == 0)
        {
            c->idle_seconds = atoi(val);
        }
        else if (_stricmp(section, "run") == 0 && _stricmp(key, "reconnects") == 0)
        {
            c->reconnects = atoi(val);
        }
        else if (_stricmp(section, "tags") == 0)
        {
            if (c->tag_count >= MAX_CONFIG_TAGS)
            {
                say("%s:%d: more than %d tags, ignoring the rest", path, line_no, MAX_CONFIG_TAGS);
                continue;
            }
            int type = -1;
            if (_stricmp(val, "auto") != 0 && val[0])
            {
                char upper[16];
                int i = 0;
                for (; val[i] && i < 15; i++)
                {
                    upper[i] = (char)((val[i] >= 'a' && val[i] <= 'z') ? val[i] - 32 : val[i]);
                }
                upper[i] = 0;
                type = plc_type_from_name(upper);
                if (type < 0)
                {
                    say("%s:%d: '%s' is not BOOL, INT, DINT, REAL or auto", path, line_no, val);
                    errors++;
                    continue;
                }
            }
            ConfigTag* t = &c->tags[c->tag_count++];
            snprintf(t->name, sizeof(t->name), "%s", key);
            t->type = type;
        }
        else
        {
            say("%s:%d: unknown setting [%s] %s", path, line_no, section, key);
            errors++;
        }
    }
    fclose(f);

    if (c->poll_period_ms < 10)
    {
        c->poll_period_ms = 10;
    }
    return errors ? -1 : 0;
}

// ---------------------------------------------------------------------------
//  Helpers over the protocol.
// ---------------------------------------------------------------------------

static Plc probe_plc;

static int connect_plc(const char* why)
{
    note("connect (%s)", why);
    probe_rx_owed = 0; // a dropped connection can leave a frame half read
    probe_body_cmd = -1;
    int64_t t0 = plc_monotonic_ms();
    int r = abcip_connect(&probe_plc);
    int64_t ms = plc_monotonic_ms() - t0;

    if (r < 0)
    {
        say("connect failed after %lld ms: %s", (long long)ms, plc_last_error());
        return -1;
    }
    probe_plc.connected = 1;
    note("connected in %lld ms", (long long)ms);
    return 0;
}

static void disconnect_plc(void)
{
    if (probe_plc.connected || probe_plc.state)
    {
        note("disconnect");
        abcip_disconnect(&probe_plc);
    }
    probe_plc.connected = 0;
}

// After a failed poll the device has to be dropped, exactly as the engine does.
static int reconnect_after_failure(void)
{
    say("    the poll failed, so the connection is dropped and reopened (as the engine would)");
    disconnect_plc();
    return connect_plc("after a failed poll");
}

// One whole poll through poll_begin / poll_read. 0 done, -1 the connection failed.
static int poll_once(Tag* tags, int count, Value* out, int64_t* ms, int* packets)
{
    int sends0 = probe_connected_sends;
    int64_t t0 = plc_monotonic_ms();

    if (abcip_poll_begin(&probe_plc, tags, count) < 0)
    {
        return -1;
    }

    for (;;)
    {
        int r = abcip_poll_read(&probe_plc, tags, count, out);
        if (r < 0)
        {
            return -1;
        }
        if (r == 1)
        {
            break;
        }
        net_sleep(1);
    }

    if (ms)
    {
        *ms = plc_monotonic_ms() - t0;
    }
    if (packets)
    {
        *packets = probe_connected_sends - sends0;
    }
    return 0;
}

static void make_tag(Tag* t, const char* name, int type)
{
    memset(t, 0, sizeof(*t));
    snprintf(t->name, sizeof(t->name), "%s", name);
    t->type = (unsigned char)type;
}

// One tag through the library's own read path, logged.
static int read_one(const char* name, int type, Value* out)
{
    Tag t;
    make_tag(&t, name, type);
    plc_set_error("no error");

    int64_t ms;
    if (poll_once(&t, 1, out, &ms, 0) < 0)
    {
        say("    library read %-40s %-4s  CONNECTION FAILED: %s", name, plc_type_name(type),
            plc_last_error());
        reconnect_after_failure();
        return -1;
    }

    char text[64];
    plc_value_text(*out, text, (int)sizeof(text));
    if (out->good)
    {
        say("    library read %-40s %-4s  = %s  (%lld ms)", name, plc_type_name(type), text,
            (long long)ms);
    }
    else
    {
        say("    library read %-40s %-4s  BAD: %s", name, plc_type_name(type), plc_last_error());
    }
    return out->good ? 1 : 0;
}

static const char* cip_type_text(unsigned code)
{
    return abcip_cip_type_name(code);
}

// The tag type the library would use for an atomic CIP type, or -1.
static int tag_type_for_cip(unsigned cip)
{
    switch (cip)
    {
        case 0xC1:
            return TAG_BOOL;
        case 0xC2:
        case 0xC3:
        case 0xC6:
        case 0xD1:
            return TAG_INT;
        case 0xC4:
        case 0xC7:
        case 0xD2:
        case 0xD3:
            return TAG_DINT;
        case 0xCA:
            return TAG_REAL;
        default:
            return -1;
    }
}

// Read Tag, one element, sent raw, so the reply's real type and bytes are seen
// whatever they are -- structures and strings included. Returns the CIP type
// code, or -1.
static int raw_read(const char* name)
{
    unsigned char path[300];
    int plen = abcip_build_tag_path(name, path, (int)sizeof(path));
    if (plen < 0)
    {
        say("    raw read     %-40s  path will not build: %s", name, plc_last_error());
        return -1;
    }

    unsigned char cip[320];
    int c = 0;
    cip[c++] = 0x4C;
    cip[c++] = (unsigned char)(plen / 2);
    memcpy(cip + c, path, (size_t)plen);
    c += plen;
    cip[c++] = 1;
    cip[c++] = 0;

    unsigned ext = 0;
    const unsigned char* d;
    int dl;
    int gs = abcip_request(&probe_plc, cip, c, &ext, &d, &dl);

    if (gs < 0)
    {
        say("    raw read     %-40s  CONNECTION FAILED: %s", name, plc_last_error());
        reconnect_after_failure();
        return -1;
    }
    if (gs != 0 && gs != 0x06)
    {
        say("    raw read     %-40s  status 0x%02X ext 0x%04X: %s", name, gs, ext,
            plc_last_error());
        return -1;
    }
    if (dl < 2)
    {
        say("    raw read     %-40s  reply has no type", name);
        return -1;
    }

    unsigned type = rd16(d, 0);
    if (type == 0x02A0)
    {
        unsigned handle = dl >= 4 ? rd16(d, 2) : 0;
        say("    raw read     %-40s  structure, handle 0x%04X, %d data bytes%s", name, handle,
            dl - 4, gs == 0x06 ? " (partial: more than one packet)" : "");
        if (handle == 0x0FCE && dl >= 8)
        {
            int slen = (int)rd32(d, 4);
            if (slen >= 0 && slen <= dl - 8)
            {
                say("                 looks like a STRING: \"%.*s\"", slen, (const char*)(d + 8));
            }
        }
    }
    else
    {
        say("    raw read     %-40s  %s (0x%04X), %d data bytes", name, cip_type_text(type), type,
            dl - 2);
    }
    note("    reply data:");
    log_hex(d, dl);
    return (int)type;
}

// ---------------------------------------------------------------------------
//  Step: ListIdentity on its own socket. Answered by the Ethernet module
//  itself, before any session -- the first proof that something is there.
// ---------------------------------------------------------------------------

static void decode_identity(const unsigned char* d, int dl, const char* label)
{
    // vendor 2, device type 2, product code 2, revision 2, status 2, serial 4,
    // product name (short string).
    if (dl < 15)
    {
        say("    %s: identity too short (%d bytes)", label, dl);
        return;
    }
    int nl = d[14];
    if (15 + nl > dl)
    {
        nl = dl - 15;
    }
    say("    %s: \"%.*s\"", label, nl, (const char*)(d + 15));
    say("        vendor %u, device type 0x%02X, product code %u, revision %u.%03u, "
        "status 0x%04X, serial 0x%08X",
        rd16(d, 0), rd16(d, 2), rd16(d, 4), d[6], d[7], rd16(d, 8), rd32(d, 10));
}

static void step_list_identity(const char* ip)
{
    heading("1. ListIdentity (the Ethernet module, no session)");

    int sock = net_connect_begin(ip, 44818);
    int64_t give_up = plc_monotonic_ms() + 3000;
    int connected = sock < 0 ? -1 : 0;
    while (connected == 0 && plc_monotonic_ms() < give_up)
    {
        net_sleep(1);
        connected = net_connect_poll(sock);
    }
    if (connected != 1 && sock >= 0)
    {
        net_close(sock);
        sock = -1;
    }
    if (sock < 0)
    {
        step_result("ListIdentity", 0, "TCP connect to %s:44818 failed: %s", ip, net_error());
        return;
    }

    unsigned char hdr[24];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 0x63;
    if (net_send(sock, hdr, 24) < 0)
    {
        step_result("ListIdentity", 0, "send failed: %s", net_error());
        net_close(sock);
        return;
    }

    unsigned char rx[1024];
    int got = 0;
    int64_t until = plc_monotonic_ms() + 3000;
    for (;;)
    {
        int r = net_recv(sock, rx + got, (int)sizeof(rx) - got);
        if (r < 0)
        {
            break;
        }
        got += r;
        if (got >= 24 && got >= 24 + (int)rd16(rx, 2))
        {
            break;
        }
        if (plc_monotonic_ms() > until)
        {
            break;
        }
        net_sleep(5);
    }
    net_close(sock);

    if (got < 24 || got < 24 + (int)rd16(rx, 2))
    {
        step_result("ListIdentity", 0, "no complete reply (%d bytes)", got);
        return;
    }

    // Items count, then item type 0x0C, length, encapsulation version 2,
    // socket address 16, then the identity.
    const unsigned char* p = rx + 24;
    int n = (int)rd16(rx, 2);
    if (n < 2 + 4 + 2 + 16 || rd16(p, 2) != 0x0C)
    {
        step_result("ListIdentity", 0, "reply is not a CIP identity item");
        return;
    }
    const unsigned char* id = p + 2 + 4 + 2 + 16;
    decode_identity(id, n - (2 + 4 + 2 + 16), "module");
    step_result("ListIdentity", 1, "the Ethernet module answered");
}

// ---------------------------------------------------------------------------
//  Step: the processor's own identity, through the connection. If this names a
//  1756-L8x, the route reached the right slot.
// ---------------------------------------------------------------------------

static void step_cpu_identity(void)
{
    heading("3. Processor identity (Get_Attributes_All, Identity object, over the connection)");

    unsigned char cip[] = { 0x01, 0x02, 0x20, 0x01, 0x24, 0x01 };
    unsigned ext = 0;
    const unsigned char* d;
    int dl;
    int gs = abcip_request(&probe_plc, cip, (int)sizeof(cip), &ext, &d, &dl);

    if (gs != 0)
    {
        step_result("processor identity", 0, "status %d: %s", gs, plc_last_error());
        if (gs < 0)
        {
            reconnect_after_failure();
        }
        return;
    }
    log_hex(d, dl);
    decode_identity(d, dl, "processor");
    step_result("processor identity", 1, "%d bytes", dl);
}

// ---------------------------------------------------------------------------
//  Step: the whole symbol table, raw, controller scope and every program. The
//  library's browse filters most of this out on purpose (section 12.9); this
//  shows what it is filtering.
// ---------------------------------------------------------------------------

struct Symbol
{
    char name[MAX_NAME]; // program tags carry their "Program:X." prefix
    unsigned instance;
    unsigned type;
};

static Symbol probe_syms[MAX_SYMBOLS];
static int probe_sym_count;

static const char* symbol_kind(unsigned t, char* buf, int size)
{
    int dims = (int)((t >> 13) & 3);

    if (t & 0x8000)
    {
        snprintf(buf, (size_t)size, "struct template 0x%03X%s%s", t & 0x0FFF, dims ? " array" : "",
                 (t & 0x1000) ? " system" : "");
    }
    else
    {
        snprintf(buf, (size_t)size, "%s%s%s", cip_type_text(t & 0xFF),
                 dims ? (dims == 1   ? " [1-dim]"
                         : dims == 2 ? " [2-dim]"
                                     : " [3-dim]")
                      : "",
                 (t & 0x1000) ? " system" : "");
    }
    return buf;
}

// Lists one scope. prefix is "" for the controller or "Program:X" for a program.
static int browse_scope(const char* prefix)
{
    unsigned char ppath[300];
    int plen = 0;

    if (prefix[0])
    {
        int len = (int)strlen(prefix);
        ppath[plen++] = 0x91;
        ppath[plen++] = (unsigned char)len;
        memcpy(ppath + plen, prefix, (size_t)len);
        plen += len;
        if (len & 1)
        {
            ppath[plen++] = 0;
        }
    }

    unsigned instance = 0;
    int listed = 0;
    int pages = 0;

    for (;;)
    {
        unsigned char cip[340];
        int c = 0;

        cip[c++] = 0x55;
        int psize_at = c++;
        memcpy(cip + c, ppath, (size_t)plen);
        c += plen;
        cip[c++] = 0x20;
        cip[c++] = 0x6B;
        if (instance <= 0xFFFF)
        {
            cip[c++] = 0x25;
            cip[c++] = 0x00;
            cip[c++] = (unsigned char)instance;
            cip[c++] = (unsigned char)(instance >> 8);
        }
        else
        {
            cip[c++] = 0x26;
            cip[c++] = 0x00;
            for (int i = 0; i < 4; i++)
            {
                cip[c++] = (unsigned char)(instance >> (8 * i));
            }
        }
        cip[psize_at] = (unsigned char)((c - 2) / 2);
        cip[c++] = 2;
        cip[c++] = 0; // two attributes
        cip[c++] = 1;
        cip[c++] = 0; // name
        cip[c++] = 2;
        cip[c++] = 0; // type

        unsigned ext = 0;
        const unsigned char* d;
        int dl;
        int gs = abcip_request(&probe_plc, cip, c, &ext, &d, &dl);
        pages++;

        if (gs < 0)
        {
            say("    scope '%s': CONNECTION FAILED: %s", prefix[0] ? prefix : "controller",
                plc_last_error());
            reconnect_after_failure();
            return -1;
        }
        if (gs != 0 && gs != 0x06)
        {
            say("    scope '%s': status 0x%02X ext 0x%04X: %s", prefix[0] ? prefix : "controller",
                gs, ext, plc_last_error());
            return -1;
        }

        int n = 0;
        unsigned last = instance;
        while (n + 6 <= dl)
        {
            unsigned inst = rd32(d, n);
            n += 4;
            int nl = (int)rd16(d, n);
            n += 2;
            if (n + nl + 2 > dl)
            {
                break;
            }
            unsigned type = rd16(d, n + nl);

            char kind[64];
            note("    %-12s inst %6u  type 0x%04X  %-34s  %.*s", prefix[0] ? prefix : "controller",
                 inst, type, symbol_kind(type, kind, (int)sizeof(kind)), nl, (const char*)(d + n));

            if (probe_sym_count < MAX_SYMBOLS)
            {
                Symbol* s = &probe_syms[probe_sym_count++];
                if (prefix[0])
                {
                    snprintf(s->name, sizeof(s->name), "%s.%.*s", prefix, nl,
                             (const char*)(d + n));
                }
                else
                {
                    snprintf(s->name, sizeof(s->name), "%.*s", nl, (const char*)(d + n));
                }
                s->instance = inst;
                s->type = type;
            }
            n += nl + 2;
            last = inst;
            listed++;
        }

        if (gs != 0x06)
        {
            break;
        }
        if (last == instance && listed == 0)
        {
            say("    scope '%s': the listing stopped making progress", prefix);
            return -1;
        }
        instance = last + 1;
    }

    say("    %-30s %5d symbols in %d request%s", prefix[0] ? prefix : "controller scope", listed,
        pages, pages == 1 ? "" : "s");
    return listed;
}

static void step_raw_browse(void)
{
    heading("4. Raw symbol listing (every symbol, unfiltered; full list in the log)");

    probe_sym_count = 0;
    int n = browse_scope("");
    if (n < 0)
    {
        step_result("raw browse", 0, "controller scope failed");
        return;
    }

    int controller_count = probe_sym_count;
    int programs = 0, program_fail = 0;
    for (int i = 0; i < controller_count; i++)
    {
        if (strncmp(probe_syms[i].name, "Program:", 8) != 0)
        {
            continue;
        }
        programs++;
        char prefix[MAX_NAME];
        snprintf(prefix, sizeof(prefix), "%s", probe_syms[i].name);
        if (browse_scope(prefix) < 0)
        {
            program_fail++;
        }
    }

    step_result("raw browse", program_fail == 0,
                "%d controller-scope symbols, %d programs, %d symbols in all%s", controller_count,
                programs, probe_sym_count, program_fail ? " (some programs failed to list)" : "");
}

// ---------------------------------------------------------------------------
//  Step: the library's browse, which is what the GUI and CLI use.
// ---------------------------------------------------------------------------

static char probe_names[MAX_BROWSE][MAX_NAME];
static unsigned char probe_types[MAX_BROWSE];
static int probe_name_count;

static void step_library_browse(void)
{
    heading("5. Library browse (abcip_browse: atomic, non-array, controller scope)");

    plc_set_error("no error");
    int64_t t0 = plc_monotonic_ms();
    int n = abcip_browse(&probe_plc, probe_names, probe_types, MAX_BROWSE);
    int64_t ms = plc_monotonic_ms() - t0;

    if (n < 0)
    {
        probe_name_count = 0;
        step_result("library browse", 0, "%s", plc_last_error());
        reconnect_after_failure();
        return;
    }
    probe_name_count = n;

    for (int i = 0; i < n; i++)
    {
        note("    %-5s %s", plc_type_name(probe_types[i]), probe_names[i]);
    }

    // What the raw listing says the filter should have kept, to compare.
    int expect = 0;
    for (int i = 0; i < probe_sym_count; i++)
    {
        Symbol* s = &probe_syms[i];
        unsigned t = s->type;
        if (strncmp(s->name, "Program:", 8) == 0)
        {
            continue;
        }
        if (s->name[0] == '_' && s->name[1] == '_')
        {
            continue;
        }
        if (t & 0x9000)
        {
            continue;
        }
        if ((t >> 13) & 3)
        {
            continue;
        }
        if (tag_type_for_cip(t & 0xFF) < 0)
        {
            continue;
        }
        expect++;
    }

    say("    library said: %s", plc_last_error());
    step_result("library browse", 1, "%d tags in %lld ms (the raw listing predicts %d)", n,
                (long long)ms, expect);
}

// ---------------------------------------------------------------------------
//  Step: the configured tags. Each one is read raw first, so its real type and
//  bytes are in the log whatever the library makes of it, then through the
//  library the way the engine reads it.
// ---------------------------------------------------------------------------

static Tag probe_poll_set[POLL_SET_MAX];
static int probe_poll_count;

static void step_config_tags(void)
{
    heading("6. The tags in the ini");

    if (probe_config.tag_count == 0)
    {
        say("    none listed under [tags]");
        return;
    }

    int good = 0;
    for (int i = 0; i < probe_config.tag_count; i++)
    {
        ConfigTag* ct = &probe_config.tags[i];
        say("  %s", ct->name);

        int cip = raw_read(ct->name);
        int type = ct->type;
        if (type < 0)
        {
            type = cip >= 0 ? tag_type_for_cip((unsigned)cip) : -1;
            if (type < 0)
            {
                say("    auto: the PLC's type is not one the library reads, so no library read");
                continue;
            }
            say("    auto: reading it as %s", plc_type_name(type));
        }

        Value v;
        if (read_one(ct->name, type, &v) == 1)
        {
            good++;
            if (probe_poll_count < POLL_SET_MAX)
            {
                make_tag(&probe_poll_set[probe_poll_count++], ct->name, type);
            }
        }
    }

    step_result("ini tags", good == probe_config.tag_count,
                "%d of %d read good through the library", good, probe_config.tag_count);
}

// ---------------------------------------------------------------------------
//  Step: every browsed tag through the engine's batched read, MAX_TAGS at a
//  time. This is the multi-packet path at the processor's real packet limits.
// ---------------------------------------------------------------------------

static void step_read_all(void)
{
    heading("7. Every browsed tag through the batched read");

    if (probe_name_count == 0)
    {
        step_result("batched read", 0, "nothing to read (browse found nothing)");
        return;
    }

    static Tag tags[MAX_TAGS];
    static Value vals[MAX_TAGS];
    int good = 0, bad = 0, failed_batches = 0;

    for (int start = 0; start < probe_name_count; start += MAX_TAGS)
    {
        int count = probe_name_count - start;
        if (count > MAX_TAGS)
        {
            count = MAX_TAGS;
        }

        for (int i = 0; i < count; i++)
        {
            make_tag(&tags[i], probe_names[start + i], probe_types[start + i]);
        }

        int64_t ms;
        int packets;
        plc_set_error("no error");
        if (poll_once(tags, count, vals, &ms, &packets) < 0)
        {
            say("    tags %d-%d: CONNECTION FAILED: %s", start, start + count - 1,
                plc_last_error());
            failed_batches++;
            if (reconnect_after_failure() < 0)
            {
                break;
            }
            continue;
        }
        say("    tags %d-%d: %d tags, %d packets, %lld ms", start, start + count - 1, count,
            packets, (long long)ms);

        for (int i = 0; i < count; i++)
        {
            char text[64];
            plc_value_text(vals[i], text, (int)sizeof(text));
            note("    %-5s %-48s %s", plc_type_name(tags[i].type), tags[i].name,
                 vals[i].good ? text : "BAD");
            if (vals[i].good)
            {
                good++;
            }
            else
            {
                bad++;
            }
        }
    }

    // The batch keeps only the last failure's reason, so the bad ones are read
    // again one at a time to get each reason into the log.
    if (bad > 0)
    {
        say("    %d bad; re-reading them one at a time for the reason (up to 20):", bad);
        int shown = 0;
        for (int start = 0; start < probe_name_count && shown < 20; start += MAX_TAGS)
        {
            int count = probe_name_count - start;
            if (count > MAX_TAGS)
            {
                count = MAX_TAGS;
            }
            for (int i = 0; i < count && shown < 20; i++)
            {
                Value v;
                if (read_one(probe_names[start + i], probe_types[start + i], &v) == 0)
                {
                    shown++;
                }
            }
        }
    }

    for (int i = 0;
         i < probe_name_count && probe_poll_count < POLL_SET_MAX && probe_poll_count < 32; i++)
    {
        make_tag(&probe_poll_set[probe_poll_count++], probe_names[i], probe_types[i]);
    }

    step_result("batched read", failed_batches == 0 && bad == 0,
                "%d good, %d bad, %d batch failures", good, bad, failed_batches);
}

// ---------------------------------------------------------------------------
//  Step: reads that are meant to fail, or that go where browse does not, so
//  the real status codes are in the log.
// ---------------------------------------------------------------------------

static void step_edge_reads(void)
{
    heading("8. Edge cases: missing tags, wrong types, arrays, programs, structures");

    Value v;
    int surprises = 0;

    say("  a tag that does not exist (expect BAD, path segment error):");
    raw_read("abprobe_no_such_tag");
    if (read_one("abprobe_no_such_tag", TAG_DINT, &v) != 0)
    {
        surprises++;
    }

    say("  a malformed name (expect BAD before anything is sent):");
    if (read_one("abprobe..bad", TAG_DINT, &v) != 0)
    {
        surprises++;
    }

    // A browsed tag read as the wrong type: DINT as REAL, or REAL as DINT.
    for (int i = 0; i < probe_name_count; i++)
    {
        if (probe_types[i] == TAG_DINT || probe_types[i] == TAG_REAL)
        {
            int wrong = probe_types[i] == TAG_DINT ? TAG_REAL : TAG_DINT;
            say("  %s declared as %s (expect BAD, type mismatch):", probe_names[i],
                plc_type_name(wrong));
            if (read_one(probe_names[i], wrong, &v) != 0)
            {
                surprises++;
            }
            break;
        }
    }

    // The first atomic one-dimension array: element 0 should read, a huge
    // index should not.
    for (int i = 0; i < probe_sym_count; i++)
    {
        Symbol* s = &probe_syms[i];
        unsigned t = s->type;
        int type = tag_type_for_cip(t & 0xFF);
        if ((t & 0x9000) || ((t >> 13) & 3) != 1 || type < 0 || s->name[0] == '_')
        {
            continue;
        }

        char name[MAX_NAME];
        say("  array %s (expect element 0 good, element 999999 BAD):", s->name);
        snprintf(name, sizeof(name), "%s[0]", s->name);
        raw_read(name);
        if (read_one(name, type, &v) != 1)
        {
            surprises++;
        }
        snprintf(name, sizeof(name), "%s[999999]", s->name);
        if (read_one(name, type, &v) != 0)
        {
            surprises++;
        }
        break;
    }

    // The first atomic, non-array program-scope tag.
    for (int i = 0; i < probe_sym_count; i++)
    {
        Symbol* s = &probe_syms[i];
        unsigned t = s->type;
        int type = tag_type_for_cip(t & 0xFF);
        if (strncmp(s->name, "Program:", 8) != 0 || !strchr(s->name, '.'))
        {
            continue;
        }
        if ((t & 0x9000) || ((t >> 13) & 3) || type < 0)
        {
            continue;
        }
        say("  program-scope %s (expect good):", s->name);
        raw_read(s->name);
        if (read_one(s->name, type, &v) != 1)
        {
            surprises++;
        }
        break;
    }

    // The first structure: raw shows what came back, the library should
    // refuse it by name rather than make a number of it.
    for (int i = 0; i < probe_sym_count; i++)
    {
        Symbol* s = &probe_syms[i];
        if (!(s->type & 0x8000) || (s->type & 0x1000) || ((s->type >> 13) & 3))
        {
            continue;
        }
        if (s->name[0] == '_' || strncmp(s->name, "Program:", 8) == 0)
        {
            continue;
        }
        say("  structure %s declared DINT (expect BAD, a structure):", s->name);
        raw_read(s->name);
        if (read_one(s->name, TAG_DINT, &v) != 0)
        {
            surprises++;
        }
        break;
    }

    step_result("edge cases", surprises == 0, "%d results other than expected", surprises);
}

// ---------------------------------------------------------------------------
//  Step: poll a set in a loop, like a group would be, and time it.
// ---------------------------------------------------------------------------

static void step_poll_loop(void)
{
    heading("9. Poll loop");

    if (probe_poll_count == 0)
    {
        step_result("poll loop", 0, "no tags to poll");
        return;
    }
    if (probe_config.poll_seconds <= 0)
    {
        say("    skipped (poll_seconds = 0)");
        return;
    }

    say("    %d tags every %d ms for %d s; changes go to the log", probe_poll_count,
        probe_config.poll_period_ms, probe_config.poll_seconds);

    static Value last[POLL_SET_MAX];
    static int have[POLL_SET_MAX];
    Value vals[POLL_SET_MAX];
    memset(have, 0, sizeof(have));

    int cycles = 0, failures = 0, changes = 0, bad = 0;
    int64_t min_ms = 1 << 30, max_ms = 0, sum_ms = 0;
    int64_t end = plc_monotonic_ms() + (int64_t)probe_config.poll_seconds * 1000;
    int64_t next = plc_monotonic_ms();

    while (plc_monotonic_ms() < end)
    {
        int64_t now = plc_monotonic_ms();
        if (now < next)
        {
            abcip_idle(&probe_plc);
            net_sleep(1);
            continue;
        }
        next += probe_config.poll_period_ms;
        if (next < now)
        {
            next = now + probe_config.poll_period_ms;
        }

        int64_t ms;
        if (poll_once(probe_poll_set, probe_poll_count, vals, &ms, 0) < 0)
        {
            failures++;
            say("    cycle %d: CONNECTION FAILED: %s", cycles, plc_last_error());
            if (reconnect_after_failure() < 0)
            {
                break;
            }
            continue;
        }
        cycles++;
        sum_ms += ms;
        if (ms < min_ms)
        {
            min_ms = ms;
        }
        if (ms > max_ms)
        {
            max_ms = ms;
        }
        if (ms > 500)
        {
            note("    cycle %d took %lld ms", cycles, (long long)ms);
        }

        for (int i = 0; i < probe_poll_count; i++)
        {
            if (!vals[i].good)
            {
                bad++;
            }
            if (!have[i] || plc_value_changed(last[i], vals[i]))
            {
                char text[64];
                plc_value_text(vals[i], text, (int)sizeof(text));
                if (have[i])
                {
                    changes++;
                }
                note("    cycle %4d  %-48s %s", cycles, probe_poll_set[i].name,
                     vals[i].good ? text : "BAD");
            }
            last[i] = vals[i];
            have[i] = 1;
        }
    }

    if (cycles == 0)
    {
        step_result("poll loop", 0, "no cycle completed, %d failures", failures);
        return;
    }
    step_result(
        "poll loop", failures == 0 && bad == 0,
        "%d cycles, %lld/%lld/%lld ms min/avg/max, %d value changes, %d bad values, %d failures",
        cycles, (long long)min_ms, (long long)(sum_ms / cycles), (long long)max_ms, changes, bad,
        failures);
}

// ---------------------------------------------------------------------------
//  Step: sit idle with only the NOP keepalive, then read. Proves abcip_idle
//  keeps the session past the processor's inactivity timeout.
// ---------------------------------------------------------------------------

static void step_idle(void)
{
    heading("10. Idle connection");

    if (probe_config.idle_seconds <= 0)
    {
        say("    skipped (idle_seconds = 0)");
        return;
    }
    if (probe_poll_count == 0)
    {
        step_result("idle", 0, "no tag to read afterwards");
        return;
    }

    say("    idle for %d s, NOP keepalive only...", probe_config.idle_seconds);
    int64_t end = plc_monotonic_ms() + (int64_t)probe_config.idle_seconds * 1000;
    while (plc_monotonic_ms() < end)
    {
        if (abcip_idle(&probe_plc) < 0)
        {
            step_result("idle", 0, "the keepalive failed: %s", plc_last_error());
            reconnect_after_failure();
            return;
        }
        net_sleep(100);
    }

    Value v;
    int r = read_one(probe_poll_set[0].name, probe_poll_set[0].type, &v);
    step_result("idle", r == 1, r == 1 ? "the connection survived" : "the read afterwards failed");
}

// ---------------------------------------------------------------------------
//  Step: close and reopen a few times. Forward Close has to actually release
//  the connection, or the processor runs out of them.
// ---------------------------------------------------------------------------

static void step_reconnect(void)
{
    heading("11. Disconnect and reconnect");

    if (probe_config.reconnects <= 0)
    {
        say("    skipped (reconnects = 0)");
        return;
    }

    int ok = 0;
    for (int i = 0; i < probe_config.reconnects; i++)
    {
        disconnect_plc();
        net_sleep(250);
        if (connect_plc("reconnect cycle") < 0)
        {
            continue;
        }
        if (probe_poll_count > 0)
        {
            Value v;
            if (read_one(probe_poll_set[0].name, probe_poll_set[0].type, &v) == 1)
            {
                ok++;
            }
        }
        else
        {
            ok++;
        }
    }
    step_result("reconnect", ok == probe_config.reconnects, "%d of %d cycles reconnected and read",
                ok, probe_config.reconnects);
}

// ---------------------------------------------------------------------------

// A crash still leaves a log that says where. Everything before it is already
// flushed; this adds the exception itself.
static LONG WINAPI on_crash(EXCEPTION_POINTERS* ep)
{
    say("");
    say("CRASH: exception 0x%08lX at address %p", ep->ExceptionRecord->ExceptionCode,
        ep->ExceptionRecord->ExceptionAddress);
    say("Bring back this file: %s", probe_log_path);
    if (probe_log)
    {
        fclose(probe_log);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// The machine's own network setup, so a connect failure can be told apart from
// a laptop on the wrong subnet.
static void log_ipconfig(void)
{
    FILE* p = _popen("ipconfig", "r");
    if (!p)
    {
        note("ipconfig: could not run it");
        return;
    }
    note("ipconfig:");
    char line[512];
    while (fgets(line, sizeof(line), p))
    {
        note("    | %s", trim(line));
    }
    _pclose(p);
}

// Started by double-clicking, the console window would close the moment the
// program ends. If this process is the only one on its console, wait.
static void pause_if_own_console(void)
{
    DWORD ids[4];
    if (GetConsoleProcessList(ids, 4) <= 1)
    {
        printf("\nPress Enter to close.\n");
        getchar();
    }
}

static void exe_dir(char* out, int size)
{
    char path[MAX_PATH_CHARS];
    DWORD n = GetModuleFileNameA(0, path, (DWORD)sizeof(path));
    if (n == 0 || n >= sizeof(path))
    {
        snprintf(out, (size_t)size, ".");
        return;
    }
    char* slash = strrchr(path, '\\');
    if (slash)
    {
        *slash = 0;
    }
    snprintf(out, (size_t)size, "%s", path);
}

int main(int argc, char** argv)
{
    char ini_path[MAX_PATH_CHARS];
    char dir[MAX_PATH_CHARS];

    if (argc > 2 || (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "/?") == 0)))
    {
        printf("usage: abprobe [config.ini]\n");
        printf("Read-only probe of an Allen-Bradley Logix processor. Never writes.\n");
        printf("The ini defaults to abprobe.ini beside the exe; the log is written beside the "
               "ini.\n");
        return 2;
    }

    if (argc == 2)
    {
        snprintf(ini_path, sizeof(ini_path), "%s", argv[1]);
        snprintf(dir, sizeof(dir), "%s", argv[1]);
        char* slash = strrchr(dir, '\\');
        if (!slash)
        {
            slash = strrchr(dir, '/');
        }
        if (slash)
        {
            *slash = 0;
        }
        else
        {
            snprintf(dir, sizeof(dir), ".");
        }
    }
    else
    {
        exe_dir(dir, (int)sizeof(dir));
        snprintf(ini_path, sizeof(ini_path), "%s\\abprobe.ini", dir);
    }

    time_t now = time(0);
    struct tm lt;
    localtime_s(&lt, &now);
    snprintf(probe_log_path, sizeof(probe_log_path), "%s\\abprobe-%04d%02d%02d-%02d%02d%02d.log",
             dir, lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec);

    SetUnhandledExceptionFilter(on_crash);

    probe_start_ms = plc_monotonic_ms();
    probe_log = fopen(probe_log_path, "w");
    if (!probe_log)
    {
        printf("WARNING: cannot create %s, console only\n", probe_log_path);
    }

    char host[256] = "?";
    DWORD hlen = (DWORD)sizeof(host);
    GetComputerNameA(host, &hlen);

    say("abprobe -- read-only Allen-Bradley probe. Never writes.");
    say("library %s, built %s %s", plc_version(), __DATE__, __TIME__);
    say("started %04d-%02d-%02d %02d:%02d:%02d local on %s", lt.tm_year + 1900, lt.tm_mon + 1,
        lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec, host);
    say("log: %s", probe_log_path);

    log_ipconfig();

    if (load_config(ini_path, &probe_config) < 0)
    {
        say("fix the ini and run again");
        if (probe_log)
        {
            fclose(probe_log);
        }
        pause_if_own_console();
        return 1;
    }
    say("address %s, %d tag%s, poll %d s every %d ms, idle %d s, %d reconnects",
        probe_config.address, probe_config.tag_count, probe_config.tag_count == 1 ? "" : "s",
        probe_config.poll_seconds, probe_config.poll_period_ms, probe_config.idle_seconds,
        probe_config.reconnects);

    net_set_trace(trace);

    // ---- address
    heading("0. Address");
    char ip[MAX_ADDRESS];
    unsigned char route[32];
    int rl =
        abcip_parse_address(probe_config.address, ip, (int)sizeof(ip), route, (int)sizeof(route));
    if (rl < 0)
    {
        step_result("address", 0, "%s", plc_last_error());
    }
    else
    {
        char hex[100];
        int n = 0;
        for (int i = 0; i < rl; i++)
        {
            n += snprintf(hex + n, sizeof(hex) - n, "%02X ", route[i]);
        }
        step_result("address", 1, "IP %s, route %s", ip, hex);

        step_list_identity(ip);

        // ---- connect
        heading("2. Connect (TCP, RegisterSession, Forward Open large then standard)");
        memset(&probe_plc, 0, sizeof(probe_plc));
        snprintf(probe_plc.name, sizeof(probe_plc.name), "probe");
        snprintf(probe_plc.address, sizeof(probe_plc.address), "%s", probe_config.address);
        probe_plc.protocol = PROTO_ABCIP;
        probe_plc.sock = -1;

        int64_t t0 = plc_monotonic_ms();
        if (connect_plc("first") < 0)
        {
            step_result("connect", 0, "%s", plc_last_error());
        }
        else
        {
            step_result("connect", 1,
                        "in %lld ms (the trace shows which Forward Open was granted)",
                        (long long)(plc_monotonic_ms() - t0));

            step_cpu_identity();
            step_raw_browse();
            step_library_browse();
            step_config_tags();
            step_read_all();
            step_edge_reads();
            step_poll_loop();
            step_idle();
            step_reconnect();

            heading("12. Final disconnect");
            disconnect_plc();
        }
    }

    // ---- summary
    heading("SUMMARY");
    int passed = 0;
    for (int i = 0; i < probe_step_count; i++)
    {
        say("  %s  %-20s %s", probe_steps[i].ok ? "PASS" : "FAIL", probe_steps[i].name,
            probe_steps[i].detail);
        if (probe_steps[i].ok)
        {
            passed++;
        }
    }
    say("");
    say("%d of %d steps passed. Nothing was written to the PLC.", passed, probe_step_count);
    say("Bring back this file: %s", probe_log_path);

    if (probe_log)
    {
        fclose(probe_log);
    }
    pause_if_own_console();
    return passed == probe_step_count ? 0 : 1;
}
