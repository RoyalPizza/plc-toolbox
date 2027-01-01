// enetprobe -- a read-only probe of EtherNet/IP discovery on a real network.
//
// Asks "who is out there" every way EtherNet/IP allows, and logs which way each
// device answered: the ListIdentity broadcast to 255.255.255.255, the same to the
// subnet's own broadcast address, ListIdentity sent straight to a known IP over
// UDP and over TCP, and a read of each known device's TCP/IP settings. Comparing
// the four is what tells "discovery is broken" apart from "the firewall ate the
// broadcast replies" apart from "nothing on this wire speaks EtherNet/IP".
//
// Built on enet-tool's library (enip, cip, net, trace), which hex-dumps every
// packet both ways into the log on its own.
//
// It changes nothing on any device. It only sends ListIdentity and the TCP/IP
// settings read job; the library files that serve addresses or change device
// settings are not compiled in, and build.bat refuses a source that names the
// settings-changing job.
//
// Usage:  enetprobe [config.ini]
// The ini defaults to enetprobe.ini beside the exe, and the log lands beside the ini.

#include "net.hpp"
#include "enip.hpp"
#include "cip.hpp"
#include "trace.hpp"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define MAX_TARGETS   16
#define MAX_SEEN      256
#define MAX_STEPS     64
#define PATH_CHARS    260

// How a device was heard from. A device's methods are OR'd together.
#define SEEN_BROADCAST  0x01        // ListIdentity to 255.255.255.255
#define SEEN_DIRECTED   0x02        // ListIdentity to the subnet's broadcast address
#define SEEN_UDP        0x04        // ListIdentity to its IP, UDP
#define SEEN_TCP        0x08        // ListIdentity to its IP, TCP

// ---------------------------------------------------------------------------
//  Configuration, from the ini.
// ---------------------------------------------------------------------------

struct Config {
    int      target_count;
    uint32_t targets[MAX_TARGETS];
    char     nic[64];               // "auto", "all", an adapter index, or an adapter IP
    int      broadcasts;
    int      max_delay_ms;
};

static Config g_config;

// ---------------------------------------------------------------------------
//  Output. Console and the trace file; the trace already holds every packet.
// ---------------------------------------------------------------------------

static char g_log_path[PATH_CHARS];

static void say(const char *fmt, ...)
{
    char    line[2048];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    printf("%s\n", line);
    trace("probe", "%s", line);
}

static void heading(const char *text)
{
    say("");
    say("==== %s ====", text);
}

struct Step {
    char name[64];
    int  ok;
    char detail[256];
};

static Step g_steps[MAX_STEPS];
static int  g_step_count;

static void step_result(const char *name, int ok, const char *fmt, ...)
{
    char    detail[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);

    say("%s  %s: %s", ok ? "PASS" : "FAIL", name, detail);

    if (g_step_count < MAX_STEPS) {
        Step *s = &g_steps[g_step_count++];
        snprintf(s->name, sizeof(s->name), "%s", name);
        snprintf(s->detail, sizeof(s->detail), "%s", detail);
        s->ok = ok;
    }
}

static const char *ip_text(uint32_t ip)
{
    static char buf[4][16];
    static int  next;
    char *b = buf[next++ & 3];
    net_ip_to_string(ip, b, 16);
    return b;
}

// ---------------------------------------------------------------------------
//  Every device heard from, and how.
// ---------------------------------------------------------------------------

struct Seen {
    EnipIdentity id;
    int          methods;
    uint32_t     fastest_ms;
};

static Seen g_seen[MAX_SEEN];
static int  g_seen_count;

static void print_identity(const EnipIdentity *id, const char *how)
{
    const char *vendor = enip_vendor_name(id->vendor_id);
    const char *type   = enip_device_type_name(id->device_type);

    say("    %-15s \"%s\"  [%s, %u ms]", ip_text(id->from_ip), id->product_name, how, id->reply_ms);
    say("        vendor %u%s%s%s, type 0x%02X%s%s%s, product code %u, rev %u.%03u, serial %08X, "
        "status 0x%04X, reports %s",
        id->vendor_id, vendor ? " (" : "", vendor ? vendor : "", vendor ? ")" : "",
        id->device_type, type ? " (" : "", type ? type : "", type ? ")" : "",
        id->product_code, id->rev_major, id->rev_minor, id->serial, id->status,
        ip_text(id->reported_ip));
}

static void note_device(const EnipIdentity *id, int method)
{
    for (int i = 0; i < g_seen_count; i++) {
        Seen *s = &g_seen[i];
        if (s->id.from_ip == id->from_ip && s->id.serial == id->serial) {
            s->methods |= method;
            if (id->reply_ms < s->fastest_ms)
                s->fastest_ms = id->reply_ms;
            return;
        }
    }
    if (g_seen_count < MAX_SEEN) {
        Seen *s = &g_seen[g_seen_count++];
        s->id         = *id;
        s->methods    = method;
        s->fastest_ms = id->reply_ms;
    }
}

static int methods_for_ip(uint32_t ip)
{
    int m = 0;
    for (int i = 0; i < g_seen_count; i++)
        if (g_seen[i].id.from_ip == ip)
            m |= g_seen[i].methods;
    return m;
}

// ---------------------------------------------------------------------------
//  The ini. [probe] targets, nic, broadcasts, max_delay_ms.
// ---------------------------------------------------------------------------

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        *--e = 0;
    return s;
}

static int load_config(const char *path, Config *c)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->nic, sizeof(c->nic), "auto");
    c->broadcasts   = 3;
    c->max_delay_ms = ENIP_DEFAULT_MAX_DELAY_MS;

    FILE *f = fopen(path, "r");
    if (!f) {
        say("cannot open %s", path);
        return -1;
    }

    say("config %s:", path);

    char section[32] = "";
    char raw[512];
    int  line_no = 0, errors = 0;

    while (fgets(raw, sizeof(raw), f)) {
        line_no++;
        char *s = trim(raw);
        trace("config", "| %s", s);
        if (!*s || *s == ';' || *s == '#')
            continue;

        if (*s == '[') {
            char *e = strchr(s, ']');
            if (!e) {
                say("%s:%d: section header with no ']'", path, line_no);
                errors++;
                continue;
            }
            *e = 0;
            snprintf(section, sizeof(section), "%s", trim(s + 1));
            continue;
        }

        char *eq = strchr(s, '=');
        if (!eq) {
            say("%s:%d: expected name = value", path, line_no);
            errors++;
            continue;
        }
        *eq = 0;
        char *key = trim(s);
        char *val = trim(eq + 1);

        if (_stricmp(section, "probe") != 0) {
            say("%s:%d: unknown section [%s]", path, line_no, section);
            errors++;
        } else if (_stricmp(key, "targets") == 0) {
            // Comma-separated IPs.
            char *p = val;
            while (*p) {
                char *comma = strchr(p, ',');
                if (comma)
                    *comma = 0;
                char *one = trim(p);
                if (*one) {
                    uint32_t ip;
                    if (!net_parse_ip(one, &ip)) {
                        say("%s:%d: '%s' is not an IPv4 address", path, line_no, one);
                        errors++;
                    } else if (c->target_count < MAX_TARGETS) {
                        c->targets[c->target_count++] = ip;
                    }
                }
                if (!comma)
                    break;
                p = comma + 1;
            }
        } else if (_stricmp(key, "nic") == 0) {
            snprintf(c->nic, sizeof(c->nic), "%s", val);
        } else if (_stricmp(key, "broadcasts") == 0) {
            c->broadcasts = atoi(val);
        } else if (_stricmp(key, "max_delay_ms") == 0) {
            c->max_delay_ms = atoi(val);
        } else {
            say("%s:%d: unknown setting %s", path, line_no, key);
            errors++;
        }
    }
    fclose(f);

    if (c->max_delay_ms < 0)     c->max_delay_ms = 0;
    if (c->max_delay_ms > 65535) c->max_delay_ms = 65535;
    return errors ? -1 : 0;
}

// ---------------------------------------------------------------------------
//  The machine's own side: its addresses and its firewall.
// ---------------------------------------------------------------------------

static void capture(const char *command)
{
    FILE *p = _popen(command, "r");
    if (!p) {
        trace("system", "could not run: %s", command);
        return;
    }
    trace("system", "%s:", command);
    char line[512];
    while (fgets(line, sizeof(line), p))
        trace("system", "| %s", trim(line));
    _pclose(p);
}

// Pulls the profile states out of netsh for the console; the full text is in the log.
static void firewall_summary(void)
{
    FILE *p = _popen("netsh advfirewall show allprofiles state", "r");
    if (!p) {
        say("    could not run netsh");
        return;
    }
    char line[512], profile[128] = "";
    while (fgets(line, sizeof(line), p)) {
        char *s = trim(line);
        trace("system", "| %s", s);
        if (strstr(s, "Profile Settings"))
            snprintf(profile, sizeof(profile), "%.*s", (int)(strstr(s, " Settings") - s), s);
        else if (strncmp(s, "State", 5) == 0)
            say("    Windows Firewall, %-16s %s", profile, trim(s + 5));
    }
    _pclose(p);
}

// ---------------------------------------------------------------------------
//  Adapters. Which ones to use comes from the ini.
// ---------------------------------------------------------------------------

static NetAdapter g_adapters[NET_MAX_ADAPTERS];
static int        g_adapter_count;
static int        g_use[NET_MAX_ADAPTERS];      // indices into g_adapters
static int        g_use_count;

static int on_subnet(const NetAdapter *a, uint32_t ip)
{
    return a->mask && (a->ip & a->mask) == (ip & a->mask);
}

static void step_adapters(void)
{
    heading("1. Network adapters");

    g_adapter_count = net_list_adapters(g_adapters, NET_MAX_ADAPTERS);
    if (g_adapter_count < 0) {
        step_result("adapters", 0, "could not list them: %s", net_last_error());
        g_adapter_count = 0;
        return;
    }

    for (int i = 0; i < g_adapter_count; i++) {
        NetAdapter *a = &g_adapters[i];
        char mac[24];
        net_mac_to_string(a->mac, a->mac_len, mac, sizeof(mac));
        say("    [%d] %-15s mask %-15s gw %-15s %s  %s (%s)", a->index, ip_text(a->ip), ip_text(a->mask),
            a->gateway ? ip_text(a->gateway) : "-", mac, a->name, a->description);
    }

    // Choose.
    g_use_count = 0;
    if (_stricmp(g_config.nic, "all") == 0) {
        for (int i = 0; i < g_adapter_count; i++)
            g_use[g_use_count++] = i;
    } else if (_stricmp(g_config.nic, "auto") == 0) {
        for (int i = 0; i < g_adapter_count; i++)
            for (int t = 0; t < g_config.target_count; t++)
                if (on_subnet(&g_adapters[i], g_config.targets[t])) {
                    g_use[g_use_count++] = i;
                    break;
                }
        if (g_use_count == 0) {
            say("    auto: no adapter is on a target's subnet, so every adapter is used");
            for (int i = 0; i < g_adapter_count; i++)
                g_use[g_use_count++] = i;
        }
    } else {
        uint32_t ip;
        int      want_ip = net_parse_ip(g_config.nic, &ip);
        for (int i = 0; i < g_adapter_count; i++) {
            if ((want_ip && g_adapters[i].ip == ip) || (!want_ip && g_adapters[i].index == atoi(g_config.nic)))
                g_use[g_use_count++] = i;
        }
    }

    for (int t = 0; t < g_config.target_count; t++) {
        int found = 0;
        for (int i = 0; i < g_adapter_count; i++)
            if (on_subnet(&g_adapters[i], g_config.targets[t])) {
                say("    target %s is on the subnet of adapter [%d]", ip_text(g_config.targets[t]),
                    g_adapters[i].index);
                found = 1;
            }
        if (!found)
            say("    target %s is on NO adapter's subnet: reaching it needs a router, and broadcasts will not",
                ip_text(g_config.targets[t]));
    }

    if (g_use_count == 0) {
        step_result("adapters", 0, "nic = %s matched no adapter", g_config.nic);
        return;
    }
    char list[256];
    int  n = 0;
    for (int i = 0; i < g_use_count && n < (int)sizeof(list); i++) // snprintf says what it wanted
        n += snprintf(list + n, sizeof(list) - n, "%s[%d] %s", i ? ", " : "",
                      g_adapters[g_use[i]].index, ip_text(g_adapters[g_use[i]].ip));
    step_result("adapters", 1, "%d found, using %s", g_adapter_count, list);
}

// ---------------------------------------------------------------------------
//  Step: the library's broadcast discovery, to 255.255.255.255.
// ---------------------------------------------------------------------------

static EnipDiscovery g_disc;        // 256 devices of raw bytes: too big for the stack

static void step_broadcast(void)
{
    heading("2. ListIdentity broadcast to 255.255.255.255 (the enet-tool's own discovery)");

    int total = 0, failures = 0;
    for (int u = 0; u < g_use_count; u++) {
        NetAdapter *a = &g_adapters[g_use[u]];
        for (int r = 0; r < g_config.broadcasts; r++) {
            say("  adapter [%d] %s, broadcast %d of %d:", a->index, ip_text(a->ip), r + 1, g_config.broadcasts);

            if (!enip_discovery_start(&g_disc, a->ip, 0, g_config.max_delay_ms, g_config.max_delay_ms + 1000)) {
                say("    could not send: %s", g_disc.error);
                failures++;
                continue;
            }
            while (enip_discovery_poll(&g_disc))
                net_sleep_ms(5);
            if (g_disc.error[0])
                say("    error: %s", g_disc.error);
            enip_discovery_stop(&g_disc);

            for (int i = 0; i < g_disc.count; i++) {
                print_identity(&g_disc.devices[i], "broadcast");
                note_device(&g_disc.devices[i], SEEN_BROADCAST);
            }
            say("    %d device%s, %d duplicate%s, %d other packet%s", g_disc.count, g_disc.count == 1 ? "" : "s",
                g_disc.duplicates, g_disc.duplicates == 1 ? "" : "s", g_disc.ignored, g_disc.ignored == 1 ? "" : "s");
            total += g_disc.count;
        }
    }

    int devices = 0;
    for (int i = 0; i < g_seen_count; i++)
        if (g_seen[i].methods & SEEN_BROADCAST)
            devices++;
    step_result("broadcast", failures == 0 && devices > 0,
                "%d distinct device%s answered (%d replies in all)%s", devices, devices == 1 ? "" : "s", total,
                failures ? ", some sends failed" : "");
}

// ---------------------------------------------------------------------------
//  Step: the same request to the subnet's own broadcast address, e.g.
//  172.24.169.255. Some networks and some Windows setups treat the two
//  differently, so it is worth knowing whether either one works.
// ---------------------------------------------------------------------------

static void step_directed(void)
{
    heading("3. ListIdentity to each subnet's broadcast address");

    int devices_before = 0;
    for (int i = 0; i < g_seen_count; i++)
        if (g_seen[i].methods & SEEN_DIRECTED)
            devices_before++;

    int failures = 0;
    for (int u = 0; u < g_use_count; u++) {
        NetAdapter *a = &g_adapters[g_use[u]];
        if (!a->mask || a->mask == 0xFFFFFFFF)
            continue;
        uint32_t bcast = (a->ip & a->mask) | ~a->mask;
        say("  adapter [%d] %s to %s:", a->index, ip_text(a->ip), ip_text(bcast));

        NetSocket s = net_udp_open(a->ip, 0, true);
        if (s == NET_INVALID_SOCKET) {
            say("    could not open a socket: %s", net_last_error());
            failures++;
            continue;
        }

        uint8_t req[ENIP_HEADER_SIZE];
        int     len = enip_build_list_identity(req, sizeof(req), (uint16_t)g_config.max_delay_ms);
        if (net_udp_send(s, bcast, ENIP_PORT, req, len) != len) {
            say("    could not send: %s", net_last_error());
            net_close(s);
            failures++;
            continue;
        }

        uint32_t start = net_time_ms();
        int      got_any = 0;
        while (net_time_ms() - start < (uint32_t)(g_config.max_delay_ms + 1000)) {
            uint8_t  packet[1500];
            uint32_t from = 0;
            int      got  = net_udp_recv(s, packet, sizeof(packet), &from, NULL);
            if (got < 0) {
                say("    receive error: %s", net_last_error());
                break;
            }
            if (got == 0) {
                net_sleep_ms(5);
                continue;
            }
            EnipIdentity id;
            memset(&id, 0, sizeof(id));
            if (!enip_parse_list_identity(packet, got, &id)) {
                say("    %d-byte packet from %s is not a ListIdentity reply", got, ip_text(from));
                continue;
            }
            id.from_ip  = from;
            id.reply_ms = net_time_ms() - start;
            print_identity(&id, "subnet broadcast");
            note_device(&id, SEEN_DIRECTED);
            got_any++;
        }
        net_close(s);
        say("    %d repl%s", got_any, got_any == 1 ? "y" : "ies");
    }

    int devices = 0;
    for (int i = 0; i < g_seen_count; i++)
        if (g_seen[i].methods & SEEN_DIRECTED)
            devices++;
    step_result("subnet broadcast", failures == 0 && devices > devices_before,
                "%d distinct device%s answered", devices, devices == 1 ? "" : "s");
}

// ---------------------------------------------------------------------------
//  Step: ListIdentity straight to each target, UDP then TCP.
// ---------------------------------------------------------------------------

static int tcp_list_identity(uint32_t ip, EnipIdentity *out)
{
    NetSocket s = net_tcp_connect_start(ip, ENIP_PORT);
    if (s == NET_INVALID_SOCKET) {
        say("    TCP: connect failed: %s", net_last_error());
        return -1;
    }

    uint32_t start = net_time_ms();
    for (;;) {
        int r = net_tcp_connect_poll(s);
        if (r == 1)
            break;
        if (r < 0) {
            say("    TCP: connect failed after %u ms: %s", net_time_ms() - start, net_last_error());
            net_close(s);
            return -1;
        }
        if (net_time_ms() - start > 3000) {
            say("    TCP: connect timed out after 3000 ms (nothing answered on port %d)", ENIP_PORT);
            net_close(s);
            return -1;
        }
        net_sleep_ms(5);
    }
    uint32_t connected_ms = net_time_ms() - start;

    uint8_t req[ENIP_HEADER_SIZE];
    int     len = enip_build_list_identity(req, sizeof(req), 0);
    if (!net_tcp_send(s, req, len)) {
        say("    TCP: send failed: %s", net_last_error());
        net_close(s);
        return -1;
    }

    uint8_t  rx[1500];
    int      got  = 0;
    uint32_t sent = net_time_ms();
    for (;;) {
        int r = net_tcp_recv(s, rx + got, (int)sizeof(rx) - got);
        if (r < 0)
            break;
        got += r;
        if (got >= ENIP_HEADER_SIZE) {
            EnipHeader h;
            enip_read_header(rx, &h);
            if (got >= ENIP_HEADER_SIZE + h.length)
                break;
        }
        if (net_time_ms() - sent > 3000)
            break;
        if (r == 0)
            net_sleep_ms(5);
    }
    net_close(s);

    memset(out, 0, sizeof(*out));
    if (!enip_parse_list_identity(rx, got, out)) {
        if (got >= ENIP_HEADER_SIZE) {
            EnipHeader h;
            enip_read_header(rx, &h);
            const char *why = h.status ? enip_status_text(h.status) : 0;
            say("    TCP: connected in %u ms, but the reply is not an identity: command 0x%04X, "
                "status 0x%08X%s%s, %d bytes", connected_ms, h.command, h.status,
                why ? " " : "", why ? why : "", got);
        } else {
            say("    TCP: connected in %u ms, but no reply within 3000 ms (%d bytes)", connected_ms, got);
        }
        return -1;
    }
    out->from_ip  = ip;
    out->reply_ms = net_time_ms() - sent;
    say("    TCP: connected in %u ms", connected_ms);
    return 0;
}

static void step_unicast(void)
{
    heading("4. ListIdentity straight to each target");

    if (g_config.target_count == 0) {
        say("    no targets in the ini");
        return;
    }

    // UDP from the adapter on the target's subnet, so the reply has a way back.
    int udp_ok = 0, tcp_ok = 0;
    for (int t = 0; t < g_config.target_count; t++) {
        uint32_t ip  = g_config.targets[t];
        uint32_t nic = 0;
        for (int i = 0; i < g_adapter_count; i++)
            if (on_subnet(&g_adapters[i], ip)) {
                nic = g_adapters[i].ip;
                break;
            }
        say("  %s:", ip_text(ip));

        if (!enip_discovery_start(&g_disc, nic, ip, 0, 3000)) {
            say("    UDP: could not send: %s", g_disc.error);
        } else {
            while (enip_discovery_poll(&g_disc))
                net_sleep_ms(5);
            enip_discovery_stop(&g_disc);
            if (g_disc.count > 0) {
                print_identity(&g_disc.devices[0], "UDP to its IP");
                note_device(&g_disc.devices[0], SEEN_UDP);
                udp_ok++;
            } else {
                say("    UDP: no reply in 3000 ms%s%s", g_disc.error[0] ? ": " : "", g_disc.error);
            }
        }

        EnipIdentity id;
        if (tcp_list_identity(ip, &id) == 0) {
            print_identity(&id, "TCP to its IP");
            note_device(&id, SEEN_TCP);
            tcp_ok++;
        }
    }

    step_result("unicast UDP", udp_ok == g_config.target_count, "%d of %d targets answered",
                udp_ok, g_config.target_count);
    step_result("unicast TCP", tcp_ok == g_config.target_count, "%d of %d targets answered",
                tcp_ok, g_config.target_count);
}

// ---------------------------------------------------------------------------
//  Step: each target's TCP/IP settings, over a CIP session. Reads only.
// ---------------------------------------------------------------------------

static CipJob g_job;

static void step_tcpip(void)
{
    heading("5. TCP/IP settings of each target (CIP Get_Attribute_Single, read only)");

    if (g_config.target_count == 0) {
        say("    no targets in the ini");
        return;
    }

    int ok = 0;
    for (int t = 0; t < g_config.target_count; t++) {
        uint32_t ip = g_config.targets[t];
        say("  %s:", ip_text(ip));

        if (!cip_job_start(&g_job, CIP_JOB_READ_TCPIP, ip, 3000)) {
            say("    could not start: %s", g_job.error);
            continue;
        }
        while (cip_job_poll(&g_job))
            net_sleep_ms(5);

        char summary[512];
        cip_job_summary(&g_job, summary, sizeof(summary));
        say("    %s", summary);

        if (g_job.result != CIP_RESULT_OK)
            continue;
        ok++;

        CipTcpIpInfo *in = &g_job.info;
        if (in->control_status == 0)
            say("    method        %s (control 0x%08X)", cip_method_name(in->control), in->control);
        if (in->config_status == 0)
            say("    ip/mask/gw    %s / %s / %s", ip_text(in->config.ip), ip_text(in->config.mask),
                ip_text(in->config.gateway));
        if (in->hostname_status == 0)
            say("    host name     \"%s\"", in->hostname);
        if (in->mac_status == 0) {
            char mac[24];
            net_mac_to_string(in->mac, 6, mac, sizeof(mac));
            say("    MAC           %s", mac);
        }
        if (in->iface_status_status == 0)
            say("    status        0x%08X", in->iface_status);
        if (in->capability_status == 0)
            say("    capability    0x%08X", in->capability);
    }
    step_result("TCP/IP settings", ok == g_config.target_count, "%d of %d targets read",
                ok, g_config.target_count);
}

// ---------------------------------------------------------------------------
//  The table at the end, and what it means.
// ---------------------------------------------------------------------------

static void report(void)
{
    heading("Every device heard from");

    if (g_seen_count == 0) {
        say("    none");
    } else {
        say("    %-15s %-32s %-6s %-6s %-6s %-6s", "IP", "product", "bcast", "subnet", "UDP", "TCP");
        for (int i = 0; i < g_seen_count; i++) {
            Seen *s = &g_seen[i];
            say("    %-15s %-32.32s %-6s %-6s %-6s %-6s", ip_text(s->id.from_ip), s->id.product_name,
                (s->methods & SEEN_BROADCAST) ? "yes" : "-", (s->methods & SEEN_DIRECTED) ? "yes" : "-",
                (s->methods & SEEN_UDP) ? "yes" : "-", (s->methods & SEEN_TCP) ? "yes" : "-");
        }
    }

    heading("What it means");
    for (int t = 0; t < g_config.target_count; t++) {
        uint32_t ip = g_config.targets[t];
        int      m  = methods_for_ip(ip);
        const char *verdict;

        if ((m & SEEN_BROADCAST) || (m & SEEN_DIRECTED))
            verdict = "found by broadcast: discovery works on this network";
        else if (m & SEEN_UDP)
            verdict = "answers UDP sent to it, but not a broadcast: broadcast replies are being dropped "
                      "(most likely Windows Firewall on this PC) or the broadcast is not reaching it";
        else if (m & SEEN_TCP)
            verdict = "answers over TCP only: UDP on port 44818 is blocked somewhere between here and there";
        else
            verdict = "never answered: wrong address, no route, a firewall on the path, "
                      "or not an EtherNet/IP device";
        say("    %s: %s", ip_text(ip), verdict);
    }
    if (g_seen_count == 0 && g_config.target_count == 0)
        say("    nothing answered and no target was given to ask directly");
}

// ---------------------------------------------------------------------------

static void exe_dir(char *out, int size)
{
    char  path[PATH_CHARS];
    DWORD n = GetModuleFileNameA(0, path, (DWORD)sizeof(path));
    if (n == 0 || n >= sizeof(path)) {
        snprintf(out, (size_t)size, ".");
        return;
    }
    char *slash = strrchr(path, '\\');
    if (slash)
        *slash = 0;
    snprintf(out, (size_t)size, "%s", path);
}

static LONG WINAPI on_crash(EXCEPTION_POINTERS *ep)
{
    say("");
    say("CRASH: exception 0x%08lX at address %p",
        ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress);
    say("Bring back this file: %s", g_log_path);
    trace_close();
    return EXCEPTION_EXECUTE_HANDLER;
}

// Started by double-clicking, the console window would close the moment the
// program ends. If this process is the only one on its console, wait.
static void pause_if_own_console(void)
{
    DWORD ids[4];
    if (GetConsoleProcessList(ids, 4) <= 1) {
        printf("\nPress Enter to close.\n");
        getchar();
    }
}

int main(int argc, char **argv)
{
    char ini_path[PATH_CHARS];
    char dir[PATH_CHARS];

    if (argc > 2 || (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "/?") == 0))) {
        printf("usage: enetprobe [config.ini]\n");
        printf("Read-only probe of EtherNet/IP discovery. Changes nothing on any device.\n");
        printf("The ini defaults to enetprobe.ini beside the exe; the log is written beside the ini.\n");
        return 2;
    }

    if (argc == 2) {
        snprintf(ini_path, sizeof(ini_path), "%s", argv[1]);
        snprintf(dir, sizeof(dir), "%s", argv[1]);
        char *slash = strrchr(dir, '\\');
        if (!slash) slash = strrchr(dir, '/');
        if (slash) *slash = 0;
        else       snprintf(dir, sizeof(dir), ".");
    } else {
        exe_dir(dir, (int)sizeof(dir));
        snprintf(ini_path, sizeof(ini_path), "%s\\enetprobe.ini", dir);
    }

    time_t    now = time(0);
    struct tm lt;
    localtime_s(&lt, &now);
    snprintf(g_log_path, sizeof(g_log_path), "%s\\enetprobe-%04d%02d%02d-%02d%02d%02d.log",
             dir, lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec);

    SetUnhandledExceptionFilter(on_crash);

    wchar_t wpath[PATH_CHARS];
    swprintf(wpath, PATH_CHARS, L"%hs", g_log_path);
    if (!trace_open(wpath, "enetprobe"))
        printf("WARNING: cannot create %s, console only\n", g_log_path);

    char  host[256] = "?";
    DWORD hlen = (DWORD)sizeof(host);
    GetComputerNameA(host, &hlen);

    say("enetprobe -- read-only probe of EtherNet/IP discovery. Changes nothing on any device.");
    say("built %s %s", __DATE__, __TIME__);
    say("started %04d-%02d-%02d %02d:%02d:%02d local on %s",
        lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec, host);
    say("log: %s", g_log_path);

    if (!net_init()) {
        say("could not start Winsock: %s", net_last_error());
        trace_close();
        pause_if_own_console();
        return 1;
    }

    if (load_config(ini_path, &g_config) < 0) {
        say("fix the ini and run again");
        trace_close();
        pause_if_own_console();
        return 1;
    }
    {
        char list[256];
        int  n = 0;
        list[0] = 0;
        for (int t = 0; t < g_config.target_count; t++)
            n += snprintf(list + n, sizeof(list) - n, "%s%s", t ? ", " : "", ip_text(g_config.targets[t]));
        say("targets %s, nic %s, %d broadcast%s per adapter, max reply delay %d ms",
            g_config.target_count ? list : "(none)", g_config.nic, g_config.broadcasts,
            g_config.broadcasts == 1 ? "" : "s", g_config.max_delay_ms);
    }

    heading("0. This PC");
    capture("ipconfig /all");
    firewall_summary();
    say("    (ipconfig /all and the full firewall state are in the log)");

    step_adapters();
    if (g_use_count > 0) {
        step_broadcast();
        step_directed();
    }
    step_unicast();
    step_tcpip();
    report();

    heading("SUMMARY");
    int passed = 0;
    for (int i = 0; i < g_step_count; i++) {
        say("  %s  %-18s %s", g_steps[i].ok ? "PASS" : "FAIL", g_steps[i].name, g_steps[i].detail);
        if (g_steps[i].ok)
            passed++;
    }
    say("");
    say("%d of %d steps passed. Nothing on any device was changed.", passed, g_step_count);
    say("Bring back this file: %s", g_log_path);

    net_shutdown();
    trace_close();
    pause_if_own_console();
    return passed == g_step_count ? 0 : 1;
}
