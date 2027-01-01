// PLC Enet Tool - CLI entry point
//
// Exit codes: 0 = ran, 1 = usage error, 2 = runtime error (or selftest failure)

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "bytes.hpp"
#include "net.hpp"
#include "enip.hpp"
#include "raw.hpp"
#include "arp.hpp"
#include "cip.hpp"
#include "bootp.hpp"
#include "commission.hpp"
#include "ini.hpp"
#include "trace.hpp"

// Prints like printf and copies each finished line into the trace file.
static char g_out_line[1024];
static int  g_out_len;

static void out(const char *fmt, ...)
{
    char    text[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    fputs(text, stdout);
    for (const char *p = text; *p; p++)
    {
        if (*p == '\n')
        {
            g_out_line[g_out_len] = 0;
            trace("cli", "%s", g_out_line);
            g_out_len = 0;
        }
        else if (g_out_len < (int)sizeof(g_out_line) - 1)
            g_out_line[g_out_len++] = *p;
    }
}

#define EXIT_OK      0
#define EXIT_USAGE   1
#define EXIT_RUNTIME 2

static void print_usage(void)
{
    out("PLC Enet Tool (CLI)\n");
    out("\n");
    out("usage: plc_enet_tool_cli <command> [options]\n");
    out("\n");
    out("commands:\n");
    out("  adapters                  list network adapters (use the index or IP with --nic)\n");
    out("\n");
    out("  discover --nic <n|ip>     find EtherNet/IP devices with a ListIdentity broadcast\n");
    out("    --target <ip>           ask one IP directly (unicast) instead of broadcasting\n");
    out("    --delay <ms>            max random reply delay devices use (default %d, max 65535)\n", ENIP_DEFAULT_MAX_DELAY_MS);
    out("    --timeout <ms>          how long to wait (default delay + 1000; unicast stops at the first reply)\n");
    out("    --hex                   also dump each raw reply\n");
    out("\n");
    out("  arp-listen --nic <n|ip>   show every device seen in ARP traffic, on any subnet (needs Npcap)\n");
    out("    --timeout <ms>          stop after this long (default: run until Ctrl+C)\n");
    out("\n");
    out("  arp-scan --nic <n|ip>     send ARP requests to a range and show who answers (needs Npcap)\n");
    out("    --range <range>         required: 10.0.0.0/24 (prefix 16..32), 10.0.0.5-10.0.0.40, or one IP\n");
    out("    --probe                 send from 0.0.0.0 (ACD-style probe) instead of the NIC's IP\n");
    out("    --wait <ms>             wait for replies after the last request (default 1000)\n");
    out("\n");
    out("  tcpip --ip <ip>           read a device's TCP/IP settings over CIP (BOOTP/DHCP/static, IP, MAC, ...)\n");
    out("  disable-bootp --ip <ip>   switch a device from BOOTP/DHCP to static, keeping its current IP\n");
    out("    --timeout <ms>          connect/reply timeout for both (default 3000)\n");
    out("\n");
    out("  bootp-server --nic <n|ip> answer BOOTP/DHCP requests from chosen MACs, log all requests\n");
    out("    --assign <mac>=<ip>     give this MAC this IP (repeat for more devices). Other MACs get no answer\n");
    out("    --mask <mask>           subnet mask to hand out (default: the NIC's mask)\n");
    out("    --gateway <ip>          gateway to hand out (default: none)\n");
    out("    --disable               after assigning, switch the device to static (Disable BOOTP/DHCP)\n");
    out("    --timeout <ms>          stop after this long (default: when every --assign is done, or Ctrl+C)\n");
    out("\n");
    out("  bootp-probe --nic <n|ip>  ask for an address like a device would; list every server that answers\n");
    out("    --type <t>              bootp, dhcp or both (default both)\n");
    out("    --mac <mac>             ask as this MAC, e.g. your device's (default: a made-up MAC)\n");
    out("    --timeout <ms>          how long to listen (default 5000). Never takes a lease\n");
    out("\n");
    out("  --nic loopback works for discover, bootp-server and bootp-probe: this PC only, with the fake device.\n");
    out("\n");
    out("  selftest                  check packet building and parsing without a network\n");
    out("  help                      show this help\n");
}

static bool parse_int(const char *text, int min, int max, int *out)
{
    char *end = NULL;
    long  value = strtol(text, &end, 10);

    if (end == text || *end != 0 || value < min || value > max)
        return false;
    *out = (int)value;
    return true;
}

static bool same_subnet(const NetAdapter *nic, uint32_t ip)
{
    return (ip & nic->mask) == (nic->ip & nic->mask);
}

static void print_hex(const uint8_t *data, int len)
{
    for (int i = 0; i < len; i += 16)
    {
        out("    %04X ", i);
        for (int j = i; j < i + 16 && j < len; j++)
            out(" %02X", data[j]);
        out("\n");
    }
}

// ---------------------------------------------------------------------------------------------
// adapters

static int cmd_adapters(void)
{
    static NetAdapter adapters[NET_MAX_ADAPTERS];

    int count = net_list_adapters(adapters, NET_MAX_ADAPTERS);
    if (count < 0)
    {
        out("error: %s\n", net_last_error());
        return EXIT_RUNTIME;
    }
    if (count == 0)
    {
        out("No up IPv4 adapters found.\n");
        return EXIT_OK;
    }

    out("%-5s %-15s %-15s %-15s %-17s %s\n", "Index", "IP", "Mask", "Gateway", "MAC", "Name");
    for (int i = 0; i < count; i++)
    {
        NetAdapter *a = &adapters[i];
        char ip[16], mask[16], gateway[16], mac[32];

        net_ip_to_string(a->ip, ip, sizeof(ip));
        net_ip_to_string(a->mask, mask, sizeof(mask));
        if (a->gateway)
            net_ip_to_string(a->gateway, gateway, sizeof(gateway));
        else
            snprintf(gateway, sizeof(gateway), "-");
        net_mac_to_string(a->mac, a->mac_len, mac, sizeof(mac));

        out("%-5d %-15s %-15s %-15s %-17s %s (%s)\n", a->index, ip, mask, gateway, mac, a->name, a->description);
    }

    out("\n");
    if (raw_init())
        out("Npcap: %s (arp-listen and arp-scan available)\n", raw_version());
    else
        out("Npcap: not installed (arp-listen and arp-scan need it: https://npcap.com)\n");

    return EXIT_OK;
}

// ---------------------------------------------------------------------------------------------
// discover

// Finds the adapter for --nic, given as a list index or an IP address.
static bool find_adapter(const char *text, NetAdapter *result)
{
    if (strcmp(text, "loopback") == 0)
    {
        net_loopback_adapter(result);
        return true;
    }

    static NetAdapter adapters[NET_MAX_ADAPTERS];

    int count = net_list_adapters(adapters, NET_MAX_ADAPTERS);
    if (count < 0)
    {
        out("error: %s\n", net_last_error());
        return false;
    }

    uint32_t ip = 0;
    int      index = 0;

    if (strchr(text, '.'))
    {
        if (!net_parse_ip(text, &ip))
        {
            out("error: --nic %s is not a valid IP address\n", text);
            return false;
        }
        for (int i = 0; i < count; i++)
        {
            if (adapters[i].ip == ip)
            {
                *result = adapters[i];
                return true;
            }
        }
        out("error: no up adapter has IP %s (see 'adapters')\n", text);
        return false;
    }

    if (!parse_int(text, 0, count - 1, &index))
    {
        out("error: --nic %s is not an adapter index (see 'adapters')\n", text);
        return false;
    }
    *result = adapters[index];
    return true;
}

static void sort_by_ip(EnipIdentity *devices, int count)
{
    for (int i = 1; i < count; i++)
    {
        for (int j = i; j > 0 && devices[j - 1].from_ip > devices[j].from_ip; j--)
        {
            EnipIdentity t = devices[j];
            devices[j]     = devices[j - 1];
            devices[j - 1] = t;
        }
    }
}

static int cmd_discover(int argc, char **argv)
{
    const char *nic_text = NULL;
    uint32_t    target_ip = 0;
    int         max_delay_ms = ENIP_DEFAULT_MAX_DELAY_MS;
    int         timeout_ms = -1;
    bool        hex = false;

    for (int i = 2; i < argc; i++)
    {
        const char *arg = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;

        if (strcmp(arg, "--hex") == 0)
        {
            hex = true;
            continue;
        }

        if (!value)
        {
            out("error: %s needs a value\n", arg);
            return EXIT_USAGE;
        }
        i++;

        if (strcmp(arg, "--nic") == 0)
        {
            nic_text = value;
        }
        else if (strcmp(arg, "--target") == 0)
        {
            if (!net_parse_ip(value, &target_ip) || target_ip == 0)
            {
                out("error: --target %s is not a valid IP address\n", value);
                return EXIT_USAGE;
            }
        }
        else if (strcmp(arg, "--delay") == 0)
        {
            if (!parse_int(value, 0, 65535, &max_delay_ms))
            {
                out("error: --delay must be 0..65535 ms\n");
                return EXIT_USAGE;
            }
        }
        else if (strcmp(arg, "--timeout") == 0)
        {
            if (!parse_int(value, 1, 600000, &timeout_ms))
            {
                out("error: --timeout must be 1..600000 ms\n");
                return EXIT_USAGE;
            }
        }
        else
        {
            out("error: unknown option %s\n", arg);
            return EXIT_USAGE;
        }
    }

    if (!nic_text)
    {
        out("error: discover needs --nic <index|ip> (see 'adapters')\n");
        return EXIT_USAGE;
    }

    // unicast uses the same default: some devices delay even a unicast reply. It still ends on the first reply.
    if (timeout_ms < 0)
        timeout_ms = (max_delay_ms ? max_delay_ms : ENIP_DEFAULT_MAX_DELAY_MS) + 1000;

    NetAdapter nic;
    if (!find_adapter(nic_text, &nic))
        return EXIT_USAGE;

    char nic_ip[16], target[16];
    net_ip_to_string(nic.ip, nic_ip, sizeof(nic_ip));
    net_ip_to_string(target_ip, target, sizeof(target));

    if (target_ip)
        out("Sending ListIdentity to %s from %s (%s), waiting up to %d ms...\n", target, nic_ip, nic.name, timeout_ms);
    else
        out("Broadcasting ListIdentity on %s (%s), waiting %d ms...\n", nic_ip, nic.name, timeout_ms);

    if (!target_ip && max_delay_ms > 2500)
        out("note: Windows Firewall only accepts replies to a broadcast for about 3 s; late replies may be dropped.\n");

    static EnipDiscovery d;
    if (!enip_discovery_start(&d, nic.ip, target_ip, max_delay_ms, timeout_ms))
    {
        out("error: %s\n", d.error);
        return EXIT_RUNTIME;
    }

    while (enip_discovery_poll(&d))
        net_sleep_ms(10);
    enip_discovery_stop(&d);

    if (d.error[0])
    {
        out("error: %s\n", d.error);
        return EXIT_RUNTIME;
    }

    sort_by_ip(d.devices, d.count);

    out("\n");
    if (d.count > 0)
    {
        out("%-15s %-22s %-20s %-32s %-7s %-8s %s\n", "IP", "Vendor", "Type", "Product", "Rev", "Serial", "Status");

        for (int i = 0; i < d.count; i++)
        {
            EnipIdentity *id = &d.devices[i];
            char ip[16], vendor[32], type[32], rev[8];

            net_ip_to_string(id->from_ip, ip, sizeof(ip));

            const char *vendor_name = enip_vendor_name(id->vendor_id);
            if (vendor_name)
                snprintf(vendor, sizeof(vendor), "%s", vendor_name);
            else
                snprintf(vendor, sizeof(vendor), "Vendor %u", id->vendor_id);

            const char *type_name = enip_device_type_name(id->device_type);
            if (type_name)
                snprintf(type, sizeof(type), "%s", type_name);
            else
                snprintf(type, sizeof(type), "Type 0x%02X", id->device_type);

            snprintf(rev, sizeof(rev), "%u.%03u", id->rev_major, id->rev_minor);

            out("%-15s %-22.22s %-20.20s %-32s %-7s %08X 0x%04X\n",
                   ip, vendor, type, id->product_name, rev, id->serial, id->status);

            if (id->reported_ip != id->from_ip)
            {
                char reported[16];
                net_ip_to_string(id->reported_ip, reported, sizeof(reported));
                out("    note: reply came from %s but the device reports its IP as %s\n", ip, reported);
            }

            if (hex)
            {
                print_hex(id->raw, id->raw_len);
                out("\n");
            }
        }
        out("\n");
    }

    out("%d device(s) found.", d.count);
    if (d.duplicates)
        out(" %d duplicate repl%s ignored.", d.duplicates, d.duplicates == 1 ? "y" : "ies");
    if (d.ignored)
        out(" %d invalid packet(s) ignored.", d.ignored);
    out("\n");

    return EXIT_OK;
}

// ---------------------------------------------------------------------------------------------
// arp-listen, arp-scan

static void print_arp_host(const NetAdapter *nic, const ArpHost *h, const ArpHost *all, int count, bool show_time)
{
    char ip[16], mac[20];
    net_ip_to_string(h->ip, ip, sizeof(ip));
    net_mac_to_string(h->mac, 6, mac, sizeof(mac));

    const char *vendor = arp_mac_vendor(h->mac);

    if (show_time)
        out("%7.1fs  ", h->first_ms / 1000.0);
    out("%-15s %-17s %-8s %-19s %s\n", ip, mac, arp_kind_name(h->kind), vendor ? vendor : "",
           same_subnet(nic, h->ip) ? "" : "(other subnet)");

    for (int i = 0; i < count; i++)
    {
        if (&all[i] != h && all[i].ip == h->ip && memcmp(all[i].mac, h->mac, 6) != 0)
        {
            char other[20];
            net_mac_to_string(all[i].mac, 6, other, sizeof(other));
            out("    note: IP conflict, %s is also used by %s\n", ip, other);
        }
    }
}

static int cmd_arp_listen(int argc, char **argv)
{
    const char *nic_text = NULL;
    int         timeout_ms = 0;

    for (int i = 2; i < argc; i++)
    {
        const char *arg = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;

        if (!value)
        {
            out("error: %s needs a value\n", arg);
            return EXIT_USAGE;
        }
        i++;

        if (strcmp(arg, "--nic") == 0)
        {
            nic_text = value;
        }
        else if (strcmp(arg, "--timeout") == 0)
        {
            if (!parse_int(value, 1, 86400000, &timeout_ms))
            {
                out("error: --timeout must be 1..86400000 ms\n");
                return EXIT_USAGE;
            }
        }
        else
        {
            out("error: unknown option %s\n", arg);
            return EXIT_USAGE;
        }
    }

    if (!nic_text)
    {
        out("error: arp-listen needs --nic <index|ip> (see 'adapters')\n");
        return EXIT_USAGE;
    }

    NetAdapter nic;
    if (!find_adapter(nic_text, &nic))
        return EXIT_USAGE;

    if (!raw_init())
    {
        out("error: %s\n", raw_last_error());
        return EXIT_RUNTIME;
    }

    static ArpListen l;
    if (!arp_listen_start(&l, &nic, timeout_ms))
    {
        out("error: %s\n", l.error);
        return EXIT_RUNTIME;
    }

    char nic_ip[16];
    net_ip_to_string(nic.ip, nic_ip, sizeof(nic_ip));
    out("Listening for ARP on %s (%s). Power-cycle the device now.\n", nic_ip, nic.name);
    if (timeout_ms)
        out("Stopping after %d ms.\n", timeout_ms);
    else
        out("Press Ctrl+C to stop.\n");
    out("\n%8s  %-15s %-17s %-8s %s\n", "Time", "IP", "MAC", "Seen as", "Vendor");
    fflush(stdout);

    int printed = 0;
    while (arp_listen_poll(&l))
    {
        for (; printed < l.count; printed++)
            print_arp_host(&nic, &l.hosts[printed], l.hosts, l.count, true);
        fflush(stdout);
        net_sleep_ms(10);
    }
    for (; printed < l.count; printed++)
        print_arp_host(&nic, &l.hosts[printed], l.hosts, l.count, true);
    arp_listen_stop(&l);

    if (l.error[0])
    {
        out("error: %s\n", l.error);
        return EXIT_RUNTIME;
    }

    out("\n%d device(s) seen in %d ARP frame(s).\n", l.count, l.frames);
    return EXIT_OK;
}

static void sort_hosts_by_ip(ArpHost *hosts, int count)
{
    for (int i = 1; i < count; i++)
    {
        for (int j = i; j > 0 && hosts[j - 1].ip > hosts[j].ip; j--)
        {
            ArpHost t    = hosts[j];
            hosts[j]     = hosts[j - 1];
            hosts[j - 1] = t;
        }
    }
}

static int cmd_arp_scan(int argc, char **argv)
{
    const char *nic_text = NULL;
    const char *range_text = NULL;
    bool        probe = false;
    int         wait_ms = 1000;

    for (int i = 2; i < argc; i++)
    {
        const char *arg = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;

        if (strcmp(arg, "--probe") == 0)
        {
            probe = true;
            continue;
        }

        if (!value)
        {
            out("error: %s needs a value\n", arg);
            return EXIT_USAGE;
        }
        i++;

        if (strcmp(arg, "--nic") == 0)
        {
            nic_text = value;
        }
        else if (strcmp(arg, "--range") == 0)
        {
            range_text = value;
        }
        else if (strcmp(arg, "--wait") == 0)
        {
            if (!parse_int(value, 0, 60000, &wait_ms))
            {
                out("error: --wait must be 0..60000 ms\n");
                return EXIT_USAGE;
            }
        }
        else
        {
            out("error: unknown option %s\n", arg);
            return EXIT_USAGE;
        }
    }

    if (!nic_text || !range_text)
    {
        out("error: arp-scan needs --nic <index|ip> and --range <range>\n");
        return EXIT_USAGE;
    }

    uint32_t first = 0, last = 0;
    if (!arp_parse_range(range_text, &first, &last))
    {
        out("error: --range %s is not valid (use 10.0.0.0/24, 10.0.0.5-10.0.0.40, or one IP)\n", range_text);
        return EXIT_USAGE;
    }
    if (last - first >= ARP_SCAN_MAX)
    {
        out("error: --range is more than %d addresses\n", ARP_SCAN_MAX);
        return EXIT_USAGE;
    }

    NetAdapter nic;
    if (!find_adapter(nic_text, &nic))
        return EXIT_USAGE;

    if (!raw_init())
    {
        out("error: %s\n", raw_last_error());
        return EXIT_RUNTIME;
    }

    static ArpScan s;
    if (!arp_scan_start(&s, &nic, probe ? 0 : nic.ip, first, last, wait_ms))
    {
        out("error: %s\n", s.error);
        return EXIT_RUNTIME;
    }

    char nic_ip[16], first_text[16], last_text[16];
    net_ip_to_string(nic.ip, nic_ip, sizeof(nic_ip));
    net_ip_to_string(first, first_text, sizeof(first_text));
    net_ip_to_string(last, last_text, sizeof(last_text));
    out("ARP scan of %s - %s (%u address%s) on %s (%s)%s...\n", first_text, last_text, s.total,
           s.total == 1 ? "" : "es", nic_ip, nic.name, probe ? " as probes from 0.0.0.0" : "");
    fflush(stdout);

    while (arp_scan_poll(&s))
        net_sleep_ms(1);
    arp_scan_stop(&s);

    if (s.error[0])
    {
        out("error: %s\n", s.error);
        return EXIT_RUNTIME;
    }

    sort_hosts_by_ip(s.hosts, s.count);

    out("\n");
    if (s.count > 0)
    {
        out("%-15s %-17s %-8s %s\n", "IP", "MAC", "Seen as", "Vendor");
        for (int i = 0; i < s.count; i++)
            print_arp_host(&nic, &s.hosts[i], s.hosts, s.count, false);
        out("\n");
    }
    out("%d device(s) answered.\n", s.count);
    return EXIT_OK;
}

// ---------------------------------------------------------------------------------------------
// tcpip, disable-bootp

// --ip <ip> [--timeout <ms>]
static bool parse_ip_options(int argc, char **argv, uint32_t *ip, int *timeout_ms)
{
    *ip = 0;
    *timeout_ms = 3000;

    for (int i = 2; i < argc; i++)
    {
        const char *arg = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;

        if (!value)
        {
            out("error: %s needs a value\n", arg);
            return false;
        }
        i++;

        if (strcmp(arg, "--ip") == 0)
        {
            if (!net_parse_ip(value, ip) || *ip == 0)
            {
                out("error: --ip %s is not a valid IP address\n", value);
                return false;
            }
        }
        else if (strcmp(arg, "--timeout") == 0)
        {
            if (!parse_int(value, 100, 60000, timeout_ms))
            {
                out("error: --timeout must be 100..60000 ms\n");
                return false;
            }
        }
        else
        {
            out("error: unknown option %s\n", arg);
            return false;
        }
    }

    if (*ip == 0)
    {
        out("error: %s needs --ip <ip>\n", argv[1]);
        return false;
    }
    return true;
}

// Runs a CIP job to completion. The CLI can wait; the GUI polls jobs once per frame instead.
static void run_job(CipJob *j, int kind, uint32_t ip, int timeout_ms)
{
    if (cip_job_start(j, kind, ip, timeout_ms))
    {
        while (cip_job_poll(j))
            net_sleep_ms(1);
    }
}

static void print_not_available(const char *label, uint8_t status)
{
    out("%-16s (not available: %s)\n", label, status == CIP_NOT_READ ? "not read" : cip_status_text(status));
}

static int cmd_tcpip(int argc, char **argv)
{
    uint32_t ip;
    int      timeout_ms;
    if (!parse_ip_options(argc, argv, &ip, &timeout_ms))
        return EXIT_USAGE;

    static CipJob j;
    char          ip_text[16], text[16], summary[512];

    run_job(&j, CIP_JOB_READ_TCPIP, ip, timeout_ms);
    if (j.result != CIP_RESULT_OK)
    {
        cip_job_summary(&j, summary, sizeof(summary));
        out("error: %s\n", summary);
        return EXIT_RUNTIME;
    }

    const CipTcpIpInfo *i = &j.info;
    net_ip_to_string(ip, ip_text, sizeof(ip_text));
    out("TCP/IP settings of %s\n\n", ip_text);

    if (i->control_status == 0)
        out("%-16s %s (Configuration Control 0x%08X)\n", "Configured by", cip_method_name(i->control), i->control);
    else
        print_not_available("Configured by", i->control_status);

    if (i->config_status == 0)
    {
        char a[16], b[16];
        net_ip_to_string(i->config.ip, text, sizeof(text));
        out("%-16s %s\n", "IP address", text);
        net_ip_to_string(i->config.mask, text, sizeof(text));
        out("%-16s %s\n", "Subnet mask", text);
        net_ip_to_string(i->config.gateway, text, sizeof(text));
        out("%-16s %s\n", "Gateway", text);
        net_ip_to_string(i->config.dns1, a, sizeof(a));
        net_ip_to_string(i->config.dns2, b, sizeof(b));
        out("%-16s %s, %s\n", "DNS", a, b);
        out("%-16s %s\n", "Domain", i->config.domain[0] ? i->config.domain : "-");
    }
    else
        print_not_available("IP settings", i->config_status);

    if (i->hostname_status == 0)
        out("%-16s %s\n", "Host name", i->hostname[0] ? i->hostname : "-");
    else
        print_not_available("Host name", i->hostname_status);

    if (i->mac_status == 0)
    {
        char        mac[20];
        const char *vendor = arp_mac_vendor(i->mac);
        net_mac_to_string(i->mac, 6, mac, sizeof(mac));
        out("%-16s %s%s%s%s\n", "MAC", mac, vendor ? " (" : "", vendor ? vendor : "", vendor ? ")" : "");
    }
    else
        print_not_available("MAC", i->mac_status);

    if (i->iface_status_status == 0)
    {
        const char *source = "unknown";
        switch (i->iface_status & CIP_STATUS_CONFIG_MASK)
        {
        case CIP_STATUS_NOT_CONFIGURED:     source = "not configured"; break;
        case CIP_STATUS_FROM_BOOTP_DHCP_NV: source = "from BOOTP/DHCP or stored settings"; break;
        case CIP_STATUS_FROM_HARDWARE:      source = "from hardware switches"; break;
        }
        out("%-16s 0x%08X: %s%s%s%s\n", "Status", i->iface_status, source,
               (i->iface_status & CIP_STATUS_CONFIG_PENDING) ? ", change pending" : "",
               (i->iface_status & CIP_STATUS_ACD_CONFLICT) ? ", IP CONFLICT DETECTED" : "",
               (i->iface_status & CIP_STATUS_ACD_FAULT) ? ", ACD FAULT" : "");
    }
    else
        print_not_available("Status", i->iface_status_status);

    if (i->capability_status == 0)
    {
        uint32_t c = i->capability;
        out("%-16s 0x%08X:%s%s%s%s%s%s%s%s\n", "Capability", c,
               (c & CIP_CAP_BOOTP_CLIENT) ? " BOOTP" : "",
               (c & CIP_CAP_DHCP_CLIENT) ? " DHCP" : "",
               (c & CIP_CAP_DNS_CLIENT) ? " DNS" : "",
               (c & CIP_CAP_DHCP_DNS_UPDATE) ? " DHCP-DNS-update" : "",
               (c & CIP_CAP_SETTABLE) ? " settable" : "",
               (c & CIP_CAP_HARDWARE_CONFIGURABLE) ? " hardware-configurable" : "",
               (c & CIP_CAP_CHANGE_NEEDS_RESET) ? " change-needs-reset" : "",
               (c & CIP_CAP_ACD) ? " ACD" : "");
    }
    else
        print_not_available("Capability", i->capability_status);

    out("\n");
    if (i->control_status == 0 && (i->control & CIP_CONTROL_METHOD_MASK) != CIP_CONTROL_STATIC)
        out("note: BOOTP/DHCP is on. The device drops this IP at the next power cycle and asks again.\n"
               "      Run 'disable-bootp --ip %s' to keep it.\n", ip_text);
    if (i->iface_status_status == 0 && (i->iface_status & CIP_STATUS_CONFIG_MASK) == CIP_STATUS_FROM_HARDWARE)
        out("note: the address comes from the hardware switches, which override software settings.\n");
    if (i->capability_status == 0 && !(i->capability & CIP_CAP_SETTABLE))
        out("note: the device says its IP configuration isn't settable over the network.\n");
    return EXIT_OK;
}

static int cmd_disable_bootp(int argc, char **argv)
{
    uint32_t ip;
    int      timeout_ms;
    if (!parse_ip_options(argc, argv, &ip, &timeout_ms))
        return EXIT_USAGE;

    static CipJob j;
    char          summary[512];

    run_job(&j, CIP_JOB_DISABLE_BOOTP, ip, timeout_ms);
    cip_job_summary(&j, summary, sizeof(summary));

    if (j.result == CIP_RESULT_OK || j.result == CIP_RESULT_ALREADY_STATIC)
    {
        out("%s\n", summary);
        return EXIT_OK;
    }
    out("error: %s\n", summary);
    return EXIT_RUNTIME;
}

// ---------------------------------------------------------------------------------------------
// bootp-server

// A MAC seen by the server, for the summary
struct SeenMac
{
    uint8_t mac[6];
    int     requests;
    int     last_type;
    char    hostname[64];
    char    vendor_class[64];
};

static int cmd_bootp_server(int argc, char **argv)
{
    static BootpAssignment assignments[BOOTP_MAX_ASSIGNMENTS];
    static SeenMac         seen[256];
    static Commission      comm;
    static BootpEvent      events[32];
    static int             reported[BOOTP_MAX_ASSIGNMENTS];

    const char *nic_text = NULL;
    const char *mask_text = NULL;
    uint32_t    gateway = 0;
    bool        disable = false;
    int         timeout_ms = 0;
    int         assignment_count = 0;
    int         seen_count = 0;

    for (int i = 2; i < argc; i++)
    {
        const char *arg = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;

        if (strcmp(arg, "--disable") == 0)
        {
            disable = true;
            continue;
        }

        if (!value)
        {
            out("error: %s needs a value\n", arg);
            return EXIT_USAGE;
        }
        i++;

        if (strcmp(arg, "--nic") == 0)
        {
            nic_text = value;
        }
        else if (strcmp(arg, "--assign") == 0)
        {
            // <mac>=<ip>
            char        mac_text[32];
            const char *eq = strchr(value, '=');
            int         len = eq ? (int)(eq - value) : 0;
            if (!eq || len >= (int)sizeof(mac_text))
            {
                out("error: --assign %s: use <mac>=<ip>, e.g. 00-00-BC-12-34-56=192.168.1.50\n", value);
                return EXIT_USAGE;
            }
            memcpy(mac_text, value, len);
            mac_text[len] = 0;

            if (assignment_count >= BOOTP_MAX_ASSIGNMENTS)
            {
                out("error: at most %d --assign\n", BOOTP_MAX_ASSIGNMENTS);
                return EXIT_USAGE;
            }
            BootpAssignment *a = &assignments[assignment_count];
            if (!net_parse_mac(mac_text, a->mac))
            {
                out("error: --assign %s: '%s' is not a MAC address\n", value, mac_text);
                return EXIT_USAGE;
            }
            if (!net_parse_ip(eq + 1, &a->ip) || a->ip == 0 || a->ip == 0xFFFFFFFF)
            {
                out("error: --assign %s: '%s' is not a usable IP address\n", value, eq + 1);
                return EXIT_USAGE;
            }
            for (int j = 0; j < assignment_count; j++)
            {
                if (memcmp(assignments[j].mac, a->mac, 6) == 0 || assignments[j].ip == a->ip)
                {
                    out("error: --assign %s repeats a MAC or IP\n", value);
                    return EXIT_USAGE;
                }
            }
            assignment_count++;
        }
        else if (strcmp(arg, "--mask") == 0)
        {
            mask_text = value;
        }
        else if (strcmp(arg, "--gateway") == 0)
        {
            if (!net_parse_ip(value, &gateway))
            {
                out("error: --gateway %s is not a valid IP address\n", value);
                return EXIT_USAGE;
            }
        }
        else if (strcmp(arg, "--timeout") == 0)
        {
            if (!parse_int(value, 1, 86400000, &timeout_ms))
            {
                out("error: --timeout must be 1..86400000 ms\n");
                return EXIT_USAGE;
            }
        }
        else
        {
            out("error: unknown option %s\n", arg);
            return EXIT_USAGE;
        }
    }

    if (!nic_text)
    {
        out("error: bootp-server needs --nic <index|ip> (see 'adapters')\n");
        return EXIT_USAGE;
    }
    if (disable && assignment_count == 0)
    {
        out("error: --disable needs at least one --assign\n");
        return EXIT_USAGE;
    }

    NetAdapter nic;
    if (!find_adapter(nic_text, &nic))
        return EXIT_USAGE;

    uint32_t mask = nic.mask;
    if (mask_text && (!net_parse_ip(mask_text, &mask) || !net_is_mask(mask)))
    {
        out("error: --mask %s is not a valid mask\n", mask_text);
        return EXIT_USAGE;
    }

    char nic_ip[16], text[16], mac[20], mask_str[16], gateway_str[16];
    net_ip_to_string(nic.ip, nic_ip, sizeof(nic_ip));
    net_ip_to_string(mask, mask_str, sizeof(mask_str));
    net_ip_to_string(gateway, gateway_str, sizeof(gateway_str));

    // check the addresses before handing any out
    for (int i = 0; i < assignment_count; i++)
    {
        net_ip_to_string(assignments[i].ip, text, sizeof(text));
        if (!net_is_host_ip(assignments[i].ip, mask, nic.ip))
        {
            out("error: %s isn't an address a device can have with mask %s\n", text, mask_str);
            return EXIT_USAGE;
        }
        if (assignments[i].ip == nic.ip)
        {
            out("error: %s is this PC's own address on %s\n", text, nic.name);
            return EXIT_USAGE;
        }
        if (!same_subnet(&nic, assignments[i].ip))
            out("warning: %s isn't on %s's subnet. The device will take it, but this PC may not reach it\n"
                   "         afterwards without an extra IP on that subnet%s.\n", text, nic.name,
                   disable ? ", so --disable may fail" : "");
    }

    if (!commission_start(&comm, nic.ip, mask, gateway))
    {
        out("error: can't listen on %s:%d: %s\n", nic_ip, BOOTP_SERVER_PORT, comm.error);
        out("hint: another BOOTP/DHCP server (Rockwell BOOTP-DHCP tool, Windows ICS) may be using port 67.\n");
        return EXIT_RUNTIME;
    }
    for (int i = 0; i < assignment_count; i++)
        commission_add(&comm, assignments[i].mac, assignments[i].ip, disable);

    out("BOOTP/DHCP server on %s:%d (%s). Mask %s, gateway %s.\n", nic_ip, BOOTP_SERVER_PORT, nic.name, mask_str,
           gateway ? gateway_str : "none");
    if (assignment_count == 0)
        out("No --assign given: logging requests only, answering none.\n");
    for (int i = 0; i < assignment_count; i++)
    {
        net_mac_to_string(assignments[i].mac, 6, mac, sizeof(mac));
        net_ip_to_string(assignments[i].ip, text, sizeof(text));
        out("  %s -> %s%s\n", mac, text, disable ? ", then Disable BOOTP/DHCP" : "");
    }
    if (timeout_ms)
        out("Only the MACs above get answers. Power the device on now. Stopping after %d ms.\n", timeout_ms);
    else
        out("Only the MACs above get answers. Power the device on now. Press Ctrl+C to stop.\n");
    out("If nothing appears while a device is asking, Windows Firewall may be blocking UDP 67 (see README).\n\n");
    fflush(stdout);

    for (;;)
    {
        int count = commission_poll(&comm, events, 32);
        if (count < 0)
        {
            out("error: %s\n", comm.error);
            commission_stop(&comm);
            return EXIT_RUNTIME;
        }

        for (int i = 0; i < count; i++)
        {
            BootpEvent        *e = &events[i];
            const BootpPacket *r = &e->request;
            const char        *vendor = arp_mac_vendor(r->mac);

            net_mac_to_string(r->mac, 6, mac, sizeof(mac));
            out("%7.1fs  %s%s%s%s  %-12s", e->time_ms / 1000.0, mac, vendor ? " (" : "", vendor ? "Rockwell" : "",
                   vendor ? ")" : "", bootp_type_name(r->dhcp_type, r->op));
            if (r->requested_ip)
            {
                net_ip_to_string(r->requested_ip, text, sizeof(text));
                out("  wants %s", text);
            }
            if (r->hostname[0])
                out("  host \"%s\"", r->hostname);
            if (r->vendor_class[0])
                out("  class \"%s\"", r->vendor_class);
            out("  -> %s", bootp_action_text(e->action));
            if (e->action == BOOTP_ACTION_REPLIED || e->action == BOOTP_ACTION_OFFERED || e->action == BOOTP_ACTION_ACKED)
            {
                net_ip_to_string(e->ip, text, sizeof(text));
                out(" (%s)", text);
            }
            out("\n");

            // remember it for the summary
            int k = 0;
            while (k < seen_count && memcmp(seen[k].mac, r->mac, 6) != 0)
                k++;
            if (k == seen_count && seen_count < 256)
            {
                memset(&seen[k], 0, sizeof(seen[k]));
                memcpy(seen[k].mac, r->mac, 6);
                seen_count++;
            }
            if (k < seen_count)
            {
                seen[k].requests++;
                seen[k].last_type = r->dhcp_type;
                if (r->hostname[0])
                    snprintf(seen[k].hostname, sizeof(seen[k].hostname), "%s", r->hostname);
                if (r->vendor_class[0])
                    snprintf(seen[k].vendor_class, sizeof(seen[k].vendor_class), "%s", r->vendor_class);
            }
        }

        // report each finished Disable attempt
        for (int i = 0; i < comm.count; i++)
        {
            CommissionItem *item = &comm.items[i];
            if (item->attempts_done < reported[i])
                reported[i] = 0;                       // the device asked again: counting starts over
            if (item->attempts_done <= reported[i])
                continue;
            reported[i] = item->attempts_done;

            net_ip_to_string(item->ip, text, sizeof(text));
            out("%7.1fs  Disable BOOTP/DHCP on %s (attempt %d): ", commission_time_ms(&comm) / 1000.0, text, item->attempts_done);
            if (item->state == COMMISSION_DISABLING)
                out("not reachable yet, retrying.\n");
            else if (item->state == COMMISSION_DISABLED)
                out("%s\n", item->detail);
            else if (item->job.result == CIP_RESULT_WRONG_DEVICE)
                out("%s\n", item->detail);     // no "try by hand": that would change the other device
            else
                out("%s\nGave up. Run 'disable-bootp --ip %s' once the device is reachable.\n", item->detail, text);
        }
        fflush(stdout);

        if (commission_finished(&comm))
            break;

        if (timeout_ms && commission_time_ms(&comm) >= (uint32_t)timeout_ms)
        {
            out("\nStopped after %d ms.\n", timeout_ms);
            break;
        }

        net_sleep_ms(10);
    }

    commission_stop(&comm);

    // summary
    out("\n");
    bool ok = true;
    for (int i = 0; i < comm.count; i++)
    {
        const CommissionItem *item = &comm.items[i];
        net_mac_to_string(item->mac, 6, mac, sizeof(mac));
        net_ip_to_string(item->ip, text, sizeof(text));
        out("%s -> %s: %s\n", mac, text, commission_state_text(item->state));
        if (item->state != COMMISSION_ASSIGNED && item->state != COMMISSION_DISABLED)
            ok = false;
    }
    if (seen_count > 0)
    {
        out("\n%d MAC(s) sent requests:\n", seen_count);
        for (int i = 0; i < seen_count; i++)
        {
            const char *vendor = arp_mac_vendor(seen[i].mac);
            net_mac_to_string(seen[i].mac, 6, mac, sizeof(mac));
            out("  %s  %-19s %3d request(s), last %s", mac, vendor ? vendor : "", seen[i].requests,
                   bootp_type_name(seen[i].last_type, BOOTP_OP_REQUEST));
            if (seen[i].hostname[0])
                out(", host \"%s\"", seen[i].hostname);
            if (seen[i].vendor_class[0])
                out(", class \"%s\"", seen[i].vendor_class);
            out("\n");
        }
    }
    return ok ? EXIT_OK : EXIT_RUNTIME;
}

// ---------------------------------------------------------------------------------------------
// bootp-probe

static int cmd_bootp_probe(int argc, char **argv)
{
    static BootpProbe probe;

    const char *nic_text = NULL;
    bool        send_bootp = true, send_dhcp = true;
    bool        mac_given = false;
    uint8_t     mac[6];
    int         timeout_ms = 5000;

    for (int i = 2; i < argc; i++)
    {
        const char *arg = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;

        if (!value)
        {
            out("error: %s needs a value\n", arg);
            return EXIT_USAGE;
        }
        i++;

        if (strcmp(arg, "--nic") == 0)
        {
            nic_text = value;
        }
        else if (strcmp(arg, "--type") == 0)
        {
            if (strcmp(value, "bootp") == 0)
                send_dhcp = false;
            else if (strcmp(value, "dhcp") == 0)
                send_bootp = false;
            else if (strcmp(value, "both") != 0)
            {
                out("error: --type must be bootp, dhcp or both\n");
                return EXIT_USAGE;
            }
        }
        else if (strcmp(arg, "--mac") == 0)
        {
            if (!net_parse_mac(value, mac))
            {
                out("error: --mac %s is not a MAC address\n", value);
                return EXIT_USAGE;
            }
            mac_given = true;
        }
        else if (strcmp(arg, "--timeout") == 0)
        {
            if (!parse_int(value, 500, 600000, &timeout_ms))
            {
                out("error: --timeout must be 500..600000 ms\n");
                return EXIT_USAGE;
            }
        }
        else
        {
            out("error: unknown option %s\n", arg);
            return EXIT_USAGE;
        }
    }

    if (!nic_text)
    {
        out("error: bootp-probe needs --nic <index|ip> (see 'adapters')\n");
        return EXIT_USAGE;
    }

    NetAdapter nic;
    if (!find_adapter(nic_text, &nic))
        return EXIT_USAGE;

    // made-up MAC: locally administered (02-...), so it can't belong to real hardware
    if (!mac_given)
    {
        uint32_t t = net_time_ms() * 2654435761u;
        mac[0] = 0x02; mac[1] = 0x50; mac[2] = 0x4C;
        mac[3] = (uint8_t)(t >> 24); mac[4] = (uint8_t)(t >> 16); mac[5] = (uint8_t)(t >> 8);
    }

    char nic_ip[16], mac_text[20], text[16];
    net_ip_to_string(nic.ip, nic_ip, sizeof(nic_ip));
    net_mac_to_string(mac, 6, mac_text, sizeof(mac_text));

    out("Asking for an address on %s (%s) as MAC %s%s: %s%s%s. Listening %d ms...\n", nic_ip, nic.name, mac_text,
           mac_given ? "" : " (made up)", send_bootp ? "BOOTREQUEST" : "", send_bootp && send_dhcp ? " + " : "",
           send_dhcp ? "DHCPDISCOVER" : "", timeout_ms);
    fflush(stdout);

    if (!bootp_probe_start(&probe, nic.ip, mac, send_bootp, send_dhcp, timeout_ms))
    {
        out("error: %s\n", probe.error);
        out("hint: port 68 on %s may be in use by another program (e.g. the fake device with --request).\n", nic_ip);
        return EXIT_RUNTIME;
    }

    while (bootp_probe_poll(&probe))
        net_sleep_ms(10);
    bootp_probe_stop(&probe);

    if (probe.error[0])
    {
        out("error: %s\n", probe.error);
        return EXIT_RUNTIME;
    }

    out("\n");
    for (int i = 0; i < probe.count; i++)
    {
        const BootpProbeReply *e = &probe.replies[i];
        const BootpPacket     *r = &e->reply;

        net_ip_to_string(e->from_ip, text, sizeof(text));
        out("%6.1fs  from %-15s %-10s", e->time_ms / 1000.0, text, bootp_type_name(r->dhcp_type, r->op));
        net_ip_to_string(r->yiaddr, text, sizeof(text));
        out("  offers %s", text);
        if (r->mask)
        {
            net_ip_to_string(r->mask, text, sizeof(text));
            out("  mask %s", text);
        }
        if (r->router)
        {
            net_ip_to_string(r->router, text, sizeof(text));
            out("  gateway %s", text);
        }
        if (r->lease_s)
        {
            if (r->lease_s == 0xFFFFFFFF)
                out("  lease infinite");
            else
                out("  lease %u s", r->lease_s);
        }
        if (r->server_id && r->server_id != e->from_ip)
        {
            net_ip_to_string(r->server_id, text, sizeof(text));
            out("  (server id %s)", text);
        }
        if (e->from_ip == nic.ip)
            out("  <- this PC");
        out("\n");
    }
    if (probe.count > 0)
        out("\n");

    int others = 0;
    for (int i = 0; i < probe.count; i++)
    {
        if (probe.replies[i].from_ip != nic.ip)
            others++;
    }

    if (others == 0)
    {
        if (probe.count > 0)
            out("Only this PC's own server answered.\n");
        out("No other BOOTP/DHCP server answered. That's normal on a plant network: nothing else will answer your device.\n");
        if (!mac_given)
            out("note: a server set up for specific devices only answers their MACs. Use --mac <device MAC> to check for one.\n");
    }
    else
    {
        out("%d repl%s from other servers. They may give your device an address before this tool's server does.\n",
               others, others == 1 ? "y" : "ies");
    }
    return EXIT_OK;
}

// ---------------------------------------------------------------------------------------------
// selftest

static int g_passed;
static int g_failed;

static void check(bool ok, const char *what)
{
    if (ok)
    {
        g_passed++;
    }
    else
    {
        g_failed++;
        out("FAIL: %s\n", what);
    }
}

// A ListIdentity reply from a made-up 1734-AENT at 192.168.1.50, written out by hand.
static const uint8_t sample_reply[] = {
    // encapsulation header
    0x63, 0x00,                                     // command: ListIdentity
    0x42, 0x00,                                     // length: 66
    0x00, 0x00, 0x00, 0x00,                         // session handle
    0x00, 0x00, 0x00, 0x00,                         // status
    0xD0, 0x07, 'P', 'L', 'C', 'E', 'T', 0x00,      // sender context (echoed)
    0x00, 0x00, 0x00, 0x00,                         // options
    // CPF
    0x01, 0x00,                                     // item count: 1
    0x0C, 0x00,                                     // item type: CIP Identity
    0x3C, 0x00,                                     // item length: 60
    0x01, 0x00,                                     // encapsulation version: 1
    0x00, 0x02,                                     // sin_family: 2 (big-endian)
    0xAF, 0x12,                                     // sin_port: 44818 (big-endian)
    0xC0, 0xA8, 0x01, 0x32,                         // sin_addr: 192.168.1.50 (big-endian)
    0, 0, 0, 0, 0, 0, 0, 0,                         // sin_zero
    0x01, 0x00,                                     // vendor: 1
    0x0C, 0x00,                                     // device type: 0x0C
    0x41, 0x00,                                     // product code: 65
    0x05, 0x12,                                     // revision: 5.18
    0x30, 0x00,                                     // status: 0x0030
    0x78, 0x56, 0x34, 0x12,                         // serial: 0x12345678
    0x1A,                                           // name length: 26
    '1', '7', '3', '4', '-', 'A', 'E', 'N', 'T', ' ',
    'E', 't', 'h', 'e', 'r', 'n', 'e', 't', ' ',
    'A', 'd', 'a', 'p', 't', 'e', 'r',
    0x03,                                           // state: 3
};

static int cmd_selftest(void)
{
    uint8_t      buf[sizeof(sample_reply)];
    EnipIdentity id;

    // request
    uint8_t request[ENIP_HEADER_SIZE + 8];
    int     len = enip_build_list_identity(request, sizeof(request), 2000);
    check(len == 24, "request is 24 bytes");
    check(request[0] == 0x63 && request[1] == 0x00, "request command 0x0063");
    check(request[2] == 0 && request[3] == 0, "request length 0");
    check(request[12] == 0xD0 && request[13] == 0x07, "request max delay 2000 in sender context");
    check(enip_build_list_identity(request, 23, 2000) == 0, "request refuses a short buffer");

    // good reply
    check(sizeof(sample_reply) == 90, "sample reply is 90 bytes");
    bool ok = enip_parse_list_identity(sample_reply, sizeof(sample_reply), &id);
    check(ok, "sample reply parses");
    if (ok)
    {
        check(id.encap_version == 1, "encap version");
        check(id.reported_ip == 0xC0A80132, "reported ip 192.168.1.50");
        check(id.reported_port == 44818, "reported port 44818");
        check(id.vendor_id == 1, "vendor id");
        check(id.device_type == 0x0C, "device type");
        check(id.product_code == 65, "product code");
        check(id.rev_major == 5 && id.rev_minor == 18, "revision 5.18");
        check(id.status == 0x0030, "status");
        check(id.serial == 0x12345678, "serial");
        check(strcmp(id.product_name, "1734-AENT Ethernet Adapter") == 0, "product name");
        check(id.state == 3, "state");
    }

    // every truncation must be rejected
    bool all_rejected = true;
    for (int n = 0; n < (int)sizeof(sample_reply); n++)
    {
        if (enip_parse_list_identity(sample_reply, n, &id))
            all_rejected = false;
    }
    check(all_rejected, "truncated replies rejected");

    // wrong command
    memcpy(buf, sample_reply, sizeof(buf));
    buf[0] = 0x64;
    check(!enip_parse_list_identity(buf, sizeof(buf), &id), "wrong command rejected");

    // non-zero status
    memcpy(buf, sample_reply, sizeof(buf));
    buf[8] = 0x01;
    check(!enip_parse_list_identity(buf, sizeof(buf), &id), "non-zero status rejected");

    // name length past the end of the item
    memcpy(buf, sample_reply, sizeof(buf));
    buf[62] = 0xFF;
    check(!enip_parse_list_identity(buf, sizeof(buf), &id), "oversized name rejected");

    // no CIP Identity item
    memcpy(buf, sample_reply, sizeof(buf));
    buf[26] = 0x0D;
    check(!enip_parse_list_identity(buf, sizeof(buf), &id), "reply without identity item rejected");

    // reply without the trailing state byte
    memcpy(buf, sample_reply, sizeof(buf));
    buf[2] = 0x41;                                  // length 65
    buf[28] = 0x3B;                                 // item length 59
    ok = enip_parse_list_identity(buf, sizeof(buf) - 1, &id);
    check(ok && id.state == 0xFF, "missing state accepted as 0xFF");

    // non-printable name characters
    memcpy(buf, sample_reply, sizeof(buf));
    buf[63] = 0x07;
    ok = enip_parse_list_identity(buf, sizeof(buf), &id);
    check(ok && id.product_name[0] == '?', "non-printable name char replaced");

    // names
    check(enip_vendor_name(1) != NULL, "vendor 1 has a name");
    check(enip_vendor_name(0xFFFF) == NULL, "unknown vendor is NULL");
    check(enip_device_type_name(0x22) != NULL, "encoder type has a name");

    // IP text
    uint32_t ip = 0;
    char     text[16];
    check(net_parse_ip("192.168.1.50", &ip) && ip == 0xC0A80132, "parse 192.168.1.50");
    check(net_parse_ip("0.0.0.0", &ip) && ip == 0, "parse 0.0.0.0");
    check(net_parse_ip("255.255.255.255", &ip) && ip == 0xFFFFFFFF, "parse 255.255.255.255");
    check(!net_parse_ip("256.1.1.1", &ip), "reject 256.1.1.1");
    check(!net_parse_ip("1.2.3", &ip), "reject 1.2.3");
    check(!net_parse_ip("1.2.3.4.", &ip), "reject 1.2.3.4.");
    check(!net_parse_ip("1.2.3.4x", &ip), "reject 1.2.3.4x");
    check(!net_parse_ip("", &ip), "reject empty");
    check(!net_parse_ip("1..2.3", &ip), "reject 1..2.3");
    net_ip_to_string(0xC0A80132, text, sizeof(text));
    check(strcmp(text, "192.168.1.50") == 0, "format 192.168.1.50");

    // masks and device addresses
    check(net_is_mask(0xFFFFFF00) && net_is_mask(0xFFFFFFFF) && net_is_mask(0xFF000000), "real masks");
    check(!net_is_mask(0) && !net_is_mask(0xFFFF00FF) && !net_is_mask(0x00FFFFFF), "impossible masks are refused");
    check(net_is_host_ip(0xC0A80132, 0xFFFFFF00, 0xC0A80101), "a device address");
    check(!net_is_host_ip(0xC0A801FF, 0xFFFFFF00, 0xC0A80101) && !net_is_host_ip(0xC0A80100, 0xFFFFFF00, 0xC0A80101),
          "a subnet's first and last address are refused");
    check(net_is_host_ip(0xC0A801FF, 0xFFFF0000, 0xC0A80101), ".255 is fine inside a bigger subnet");
    check(!net_is_host_ip(0xE0000001, 0xFF000000, 0xC0A80101) && !net_is_host_ip(0x7F000002, 0xFF000000, 0xC0A80101) &&
          !net_is_host_ip(0x00000005, 0xFF000000, 0xC0A80101), "multicast, loopback and 0.x are refused");
    check(net_is_host_ip(0x7F000002, 0xFF000000, NET_LOOPBACK_IP), "127.x is fine on loopback");
    check(net_broadcast_ip(0xC0A80101) == 0xFFFFFFFF && net_broadcast_ip(NET_LOOPBACK_IP) == 0x7FFFFFFF,
          "a loopback broadcast stays on loopback");

    // ARP request frame
    const uint8_t mac[6] = { 0x00, 0x00, 0xBC, 0x11, 0x22, 0x33 };
    uint8_t       frame[ARP_FRAME_SIZE + 4];
    static const uint8_t expected_arp[42] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,         // eth dst: broadcast
        0x00, 0x00, 0xBC, 0x11, 0x22, 0x33,         // eth src
        0x08, 0x06,                                 // ethertype ARP
        0x00, 0x01, 0x08, 0x00, 0x06, 0x04,         // Ethernet / IPv4 / 6 / 4
        0x00, 0x01,                                 // request
        0x00, 0x00, 0xBC, 0x11, 0x22, 0x33,         // sender MAC
        0xC0, 0xA8, 0x00, 0x0C,                     // sender IP 192.168.0.12
        0, 0, 0, 0, 0, 0,                           // target MAC
        0x0A, 0x00, 0x00, 0x05,                     // target IP 10.0.0.5
    };
    len = arp_build_request(frame, sizeof(frame), mac, 0xC0A8000C, 0x0A000005);
    check(len == 60, "arp request is 60 bytes");
    check(memcmp(frame, expected_arp, sizeof(expected_arp)) == 0, "arp request bytes");
    bool padding_zero = true;
    for (int i = 42; i < 60; i++)
        if (frame[i] != 0)
            padding_zero = false;
    check(padding_zero, "arp request padding is zero");
    check(arp_build_request(frame, 59, mac, 1, 2) == 0, "arp request refuses a short buffer");

    ArpPacket ap;
    ok = arp_parse(expected_arp, sizeof(expected_arp), &ap);
    check(ok && ap.op == ARP_OP_REQUEST && ap.sender_ip == 0xC0A8000C && ap.target_ip == 0x0A000005 &&
          memcmp(ap.sender_mac, mac, 6) == 0, "arp request parses");
    check(ok && arp_kind(&ap) == ARP_KIND_REQUEST, "arp kind request");
    check(!arp_parse(expected_arp, 41, &ap), "truncated arp rejected");

    memcpy(buf, expected_arp, 42);
    buf[21] = 0x02;                                 // reply
    check(arp_parse(buf, 42, &ap) && arp_kind(&ap) == ARP_KIND_REPLY, "arp kind reply");

    memcpy(buf, expected_arp, 42);
    memset(buf + 28, 0, 4);                         // sender IP 0.0.0.0
    check(arp_parse(buf, 42, &ap) && arp_kind(&ap) == ARP_KIND_PROBE, "arp kind probe");

    memcpy(buf, expected_arp, 42);
    memcpy(buf + 28, buf + 38, 4);                  // sender IP == target IP
    check(arp_parse(buf, 42, &ap) && arp_kind(&ap) == ARP_KIND_ANNOUNCE, "arp kind announce");

    memcpy(buf, expected_arp, 42);
    buf[13] = 0x00;                                 // ethertype IPv4
    check(!arp_parse(buf, 42, &ap), "non-arp ethertype rejected");

    memcpy(buf, expected_arp, 42);
    buf[15] = 0x06;                                 // hardware type 6
    check(!arp_parse(buf, 42, &ap), "non-ethernet arp rejected");

    // same frame with an 802.1Q VLAN tag after the MACs
    memcpy(buf, expected_arp, 12);
    buf[12] = 0x81; buf[13] = 0x00; buf[14] = 0x00; buf[15] = 0x05;
    memcpy(buf + 16, expected_arp + 12, 30);
    ok = arp_parse(buf, 46, &ap);
    check(ok && ap.sender_ip == 0xC0A8000C && ap.target_ip == 0x0A000005, "vlan-tagged arp parses");

    const uint8_t rockwell1[6] = { 0x00, 0x00, 0xBC, 1, 2, 3 };
    const uint8_t rockwell2[6] = { 0xE4, 0x90, 0x69, 1, 2, 3 };
    const uint8_t other[6] = { 0x10, 0x91, 0xD1, 1, 2, 3 };
    check(arp_mac_vendor(rockwell1) != NULL, "00:00:BC is Rockwell");
    check(arp_mac_vendor(rockwell2) != NULL, "E4:90:69 is Rockwell");
    check(arp_mac_vendor(other) == NULL, "10:91:D1 is not Rockwell");

    // ranges
    uint32_t first = 0, last = 0;
    check(arp_parse_range("10.0.0.0/24", &first, &last) && first == 0x0A000000 && last == 0x0A0000FF, "range 10.0.0.0/24");
    check(arp_parse_range("10.0.0.77/24", &first, &last) && first == 0x0A000000 && last == 0x0A0000FF, "range 10.0.0.77/24");
    check(arp_parse_range("10.0.0.5/32", &first, &last) && first == 0x0A000005 && last == 0x0A000005, "range /32");
    check(arp_parse_range("10.0.0.0/16", &first, &last) && first == 0x0A000000 && last == 0x0A00FFFF, "range /16");
    check(!arp_parse_range("10.0.0.0/15", &first, &last), "reject /15");
    check(arp_parse_range("10.0.0.5-10.0.0.9", &first, &last) && first == 0x0A000005 && last == 0x0A000009, "range a-b");
    check(!arp_parse_range("10.0.0.9-10.0.0.5", &first, &last), "reject reversed range");
    check(arp_parse_range("10.0.0.7", &first, &last) && first == 0x0A000007 && last == 0x0A000007, "single ip range");
    check(!arp_parse_range("10.0.0/24", &first, &last), "reject bad range ip");

    // CIP: RegisterSession
    uint8_t pkt[CIP_MAX_PACKET];
    static const uint8_t expected_register[28] = {
        0x65, 0x00, 0x04, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x01, 0x00, 0x00, 0x00,
    };
    len = cip_build_register_session(pkt, sizeof(pkt));
    check(len == 28 && memcmp(pkt, expected_register, 28) == 0, "RegisterSession bytes");

    // CIP: Get_Attribute_Single TCP/IP (0xF5) instance 1 attribute 3
    static const uint8_t expected_get[48] = {
        0x6F, 0x00, 0x18, 0x00,                     // SendRRData, length 24
        0x44, 0x33, 0x22, 0x11,                     // session 0x11223344
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x00, 0x00, 0x00, 0x00,                     // interface handle
        0x0A, 0x00,                                 // timeout 10 s
        0x02, 0x00,                                 // 2 items
        0x00, 0x00, 0x00, 0x00,                     // null address item
        0xB2, 0x00, 0x08, 0x00,                     // unconnected data item, 8 bytes
        0x0E, 0x03, 0x20, 0xF5, 0x24, 0x01, 0x30, 0x03, // Get_Attribute_Single, path F5/1/3
    };
    len = cip_build_request(pkt, sizeof(pkt), 0x11223344, CIP_SERVICE_GET_ATTRIBUTE_SINGLE, 0xF5, 1, 3, NULL, 0);
    check(len == 48 && memcmp(pkt, expected_get, 48) == 0, "Get_Attribute_Single bytes");

    // 16-bit class segment, no attribute, with data
    const uint8_t set_data[4] = { 0x00, 0x00, 0x00, 0x00 };
    len = cip_build_request(pkt, sizeof(pkt), 1, CIP_SERVICE_SET_ATTRIBUTE_SINGLE, 0x0100, 1, -1, set_data, 4);
    check(len == 24 + 16 + 2 + 6 + 4, "request length with 16-bit class");
    check(pkt[40] == 0x10 && pkt[41] == 0x03 && pkt[42] == 0x21 && pkt[43] == 0x00 && pkt[44] == 0x00 &&
          pkt[45] == 0x01 && pkt[46] == 0x24 && pkt[47] == 0x01, "16-bit class path");
    check(cip_build_request(pkt, 40, 1, 0x0E, 0xF5, 1, 3, NULL, 0) == 0, "request refuses a short buffer");

    // CIP: replies
    static const uint8_t reply_ok[52] = {
        0x6F, 0x00, 0x1C, 0x00, 0x44, 0x33, 0x22, 0x11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0xB2, 0x00, 0x08, 0x00,
        0x8E, 0x00, 0x00, 0x00,                     // Get_Attribute_Single reply, success
        0x01, 0x00, 0x00, 0x00,                     // value 1 (BOOTP)
    };
    CipReply cr;
    char     err[128];
    ok = cip_parse_reply(reply_ok, sizeof(reply_ok), 0x0E, &cr, err, sizeof(err));
    check(ok && cr.status == 0 && cr.data_len == 4 && read_u32_le(cr.data) == 1, "CIP success reply parses");
    check(!cip_parse_reply(reply_ok, sizeof(reply_ok), 0x10, &cr, err, sizeof(err)), "reply for another service rejected");

    all_rejected = true;
    for (int n = 0; n < (int)sizeof(reply_ok); n++)
        if (cip_parse_reply(reply_ok, n, 0x0E, &cr, err, sizeof(err)))
            all_rejected = false;
    check(all_rejected, "truncated CIP replies rejected");

    memcpy(pkt, reply_ok, sizeof(reply_ok));
    pkt[8] = 0x64;                                  // encapsulation status: invalid session
    check(!cip_parse_reply(pkt, sizeof(reply_ok), 0x0E, &cr, err, sizeof(err)), "encapsulation error rejected");

    memcpy(pkt, reply_ok, sizeof(reply_ok));
    pkt[36] = 0xB1;                                 // wrong item type
    check(!cip_parse_reply(pkt, sizeof(reply_ok), 0x0E, &cr, err, sizeof(err)), "reply without unconnected item rejected");

    static const uint8_t reply_err[50] = {
        0x6F, 0x00, 0x1A, 0x00, 0x44, 0x33, 0x22, 0x11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0xB2, 0x00, 0x06, 0x00,
        0x90, 0x00, 0x0E, 0x01,                     // Set_Attribute_Single reply, attribute not settable, 1 ext word
        0x34, 0x12,                                 // additional status 0x1234
    };
    ok = cip_parse_reply(reply_err, sizeof(reply_err), 0x10, &cr, err, sizeof(err));
    check(ok && cr.status == 0x0E && cr.ext_count == 1 && cr.ext_status == 0x1234 && cr.data_len == 0, "CIP error reply parses");
    check(strcmp(cip_status_text(0x0E), "attribute not settable") == 0, "CIP status text");

    // CIP: attribute data
    static const uint8_t iface[33] = {
        0x32, 0x01, 0xA8, 0xC0,                     // 192.168.1.50
        0x00, 0xFF, 0xFF, 0xFF,                     // 255.255.255.0
        0x01, 0x01, 0xA8, 0xC0,                     // 192.168.1.1
        0x08, 0x08, 0x08, 0x08,                     // 8.8.8.8
        0x00, 0x00, 0x00, 0x00,
        0x0B, 0x00, 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 'c', 'o', 'm',
    };
    CipInterfaceConfig ic;
    ok = cip_parse_interface_config(iface, sizeof(iface), &ic);
    check(ok && ic.ip == 0xC0A80132 && ic.mask == 0xFFFFFF00 && ic.gateway == 0xC0A80101 && ic.dns1 == 0x08080808 &&
          ic.dns2 == 0 && strcmp(ic.domain, "example.com") == 0, "interface config parses");
    check(cip_parse_interface_config(iface, 20, &ic) && ic.domain[0] == 0, "interface config without domain");
    check(!cip_parse_interface_config(iface, 19, &ic), "short interface config rejected");
    check(!cip_parse_interface_config(iface, 30, &ic), "truncated domain rejected");

    char str[8];
    static const uint8_t cip_str[6] = { 0x04, 0x00, 'A', 'B', 'C', 'D' };
    check(cip_parse_string(cip_str, 6, str, sizeof(str)) && strcmp(str, "ABCD") == 0, "CIP string parses");
    check(cip_parse_string(cip_str, 6, str, 3) && strcmp(str, "AB") == 0, "CIP string truncates to buffer");
    check(!cip_parse_string(cip_str, 5, str, sizeof(str)), "CIP string past the end rejected");

    // BOOTP/DHCP: requests
    static uint8_t bp[BOOTP_MAX_SIZE];
    const uint8_t  dev_mac[6] = { 0x00, 0x00, 0xBC, 0x12, 0x34, 0x56 };
    BootpPacket    bq, bs;

    len = bootp_build_request(bp, sizeof(bp), dev_mac, 0x12345678, DHCP_DISCOVER, 0, 0, NULL);
    check(len == 300, "DHCPDISCOVER padded to 300 bytes");
    check(bp[0] == 1 && bp[1] == 1 && bp[2] == 6 && bp[4] == 0x12 && bp[7] == 0x78 && bp[10] == 0x80 &&
          memcmp(bp + 28, dev_mac, 6) == 0, "DHCPDISCOVER header bytes");
    check(bp[236] == 0x63 && bp[237] == 0x82 && bp[238] == 0x53 && bp[239] == 0x63, "magic cookie");
    check(bp[240] == 53 && bp[241] == 1 && bp[242] == DHCP_DISCOVER && bp[243] == 255, "option 53 then end");
    ok = bootp_parse(bp, len, &bq);
    check(ok && bq.op == BOOTP_OP_REQUEST && bq.dhcp_type == DHCP_DISCOVER && bq.xid == 0x12345678 &&
          bq.flags == BOOTP_FLAG_BROADCAST && memcmp(bq.mac, dev_mac, 6) == 0, "DHCPDISCOVER parses");

    len = bootp_build_request(bp, sizeof(bp), dev_mac, 7, BOOTP_PLAIN, 0, 0, NULL);
    check(bootp_parse(bp, len, &bs) && bs.dhcp_type == BOOTP_PLAIN, "plain BOOTREQUEST has no DHCP type");

    len = bootp_build_request(bp, sizeof(bp), dev_mac, 7, DHCP_REQUEST, 0xC0A80132, 0xC0A8010A, "FAK");
    check(bootp_parse(bp, len, &bs) && bs.dhcp_type == DHCP_REQUEST && bs.requested_ip == 0xC0A80132 &&
          bs.server_id == 0xC0A8010A, "DHCPREQUEST options parse");
    check(strcmp(bs.vendor_class, "FAK") == 0, "DHCPREQUEST vendor class");

    // BOOTP/DHCP: replies
    len = bootp_build_reply(bp, sizeof(bp), &bq, DHCP_OFFER, 0xC0A80132, 0xC0A8010A, 0xFFFFFF00, 0xC0A80101);
    ok = bootp_parse(bp, len, &bs);
    check(len == 300 && ok && bs.op == BOOTP_OP_REPLY && bs.dhcp_type == DHCP_OFFER && bs.xid == 0x12345678 &&
          bs.yiaddr == 0xC0A80132 && bs.siaddr == 0xC0A8010A && bs.server_id == 0xC0A8010A &&
          bs.mask == 0xFFFFFF00 && bs.router == 0xC0A80101 && bs.lease_s == 0xFFFFFFFF &&
          bs.flags == BOOTP_FLAG_BROADCAST && memcmp(bs.mac, dev_mac, 6) == 0, "DHCPOFFER fields");

    len = bootp_build_reply(bp, sizeof(bp), &bq, DHCP_ACK, 0xC0A80132, 0xC0A8010A, 0xFFFFFF00, 0);
    ok = bootp_parse(bp, len, &bs);
    check(ok && bs.dhcp_type == DHCP_ACK && bs.router == 0 && bs.mask == 0xFFFFFF00, "DHCPACK without gateway");

    len = bootp_build_reply(bp, sizeof(bp), &bq, DHCP_NAK, 0xC0A80132, 0xC0A8010A, 0xFFFFFF00, 0xC0A80101);
    ok = bootp_parse(bp, len, &bs);
    check(ok && bs.dhcp_type == DHCP_NAK && bs.yiaddr == 0 && bs.mask == 0 && bs.server_id == 0xC0A8010A, "DHCPNAK fields");

    len = bootp_build_reply(bp, sizeof(bp), &bq, BOOTP_PLAIN, 0xC0A80132, 0xC0A8010A, 0xFFFFFF00, 0xC0A80101);
    ok = bootp_parse(bp, len, &bs);
    check(ok && bs.dhcp_type == BOOTP_PLAIN && bs.yiaddr == 0xC0A80132 && bs.mask == 0xFFFFFF00 && bs.lease_s == 0,
          "BOOTREPLY fields");
    check(bootp_build_reply(bp, 299, &bq, DHCP_ACK, 1, 2, 3, 4) == 0, "reply refuses a short buffer");

    // BOOTP/DHCP: parsing edge cases
    memset(bp, 0, sizeof(bp));
    bp[0] = 1; bp[1] = 1; bp[2] = 6;
    check(bootp_parse(bp, 236, &bs) && bs.dhcp_type == BOOTP_PLAIN, "BOOTREQUEST without cookie parses");
    check(!bootp_parse(bp, 235, &bs), "short BOOTP packet rejected");
    bp[1] = 6;
    check(!bootp_parse(bp, 300, &bs), "non-Ethernet BOOTP rejected");
    bp[1] = 1; bp[0] = 3;
    check(!bootp_parse(bp, 300, &bs), "bad op rejected");
    bp[0] = 1;
    bp[236] = 0x63; bp[237] = 0x82; bp[238] = 0x53; bp[239] = 0x63;
    bp[240] = 12; bp[241] = 4; memcpy(bp + 242, "aent", 4);
    bp[246] = 0; bp[247] = 60; bp[248] = 3; memcpy(bp + 249, "RA1", 3);
    bp[252] = 53; bp[253] = 1; bp[254] = DHCP_DISCOVER; bp[255] = 255;
    ok = bootp_parse(bp, 300, &bs);
    check(ok && strcmp(bs.hostname, "aent") == 0 && strcmp(bs.vendor_class, "RA1") == 0 && bs.dhcp_type == DHCP_DISCOVER,
          "host name, pad, vendor class, type parse");
    bp[253] = 50;                                   // option runs past the end
    check(!bootp_parse(bp, 256, &bs), "option past the end rejected");

    // MAC text
    uint8_t m[6];
    check(net_parse_mac("00-00-BC-12-34-56", m) && memcmp(m, dev_mac, 6) == 0, "MAC with dashes");
    check(net_parse_mac("00:00:bc:12:34:56", m) && memcmp(m, dev_mac, 6) == 0, "MAC with colons");
    check(net_parse_mac("0000BC123456", m) && memcmp(m, dev_mac, 6) == 0, "MAC without separators");
    check(!net_parse_mac("00-00-BC-12-34", m), "short MAC rejected");
    check(!net_parse_mac("00-00-BC-12-34-56-78", m), "long MAC rejected");
    check(!net_parse_mac("00-00-BG-12-34-56", m), "bad hex rejected");

    // device side (fake device): ListIdentity reply round trip
    EnipIdentity dev_id;
    memset(&dev_id, 0, sizeof(dev_id));
    dev_id.encap_version = 1;
    dev_id.reported_ip   = 0xC0A80132;
    dev_id.reported_port = 44818;
    dev_id.vendor_id     = 1;
    dev_id.device_type   = 0x22;
    dev_id.product_code  = 0x41;
    dev_id.rev_major     = 1;
    dev_id.rev_minor     = 4;
    dev_id.status        = 0x0030;
    dev_id.serial        = 0x0012AB34;
    dev_id.state         = 3;
    snprintf(dev_id.product_name, sizeof(dev_id.product_name), "Fake 843ES Encoder");
    const uint8_t ctx[8] = { 0xD0, 0x07, 'P', 'L', 'C', 'E', 'T', 0 };
    len = enip_build_list_identity_reply(pkt, sizeof(pkt), &dev_id, ctx);
    ok = len > 0 && enip_parse_list_identity(pkt, len, &id);
    check(ok && id.reported_ip == 0xC0A80132 && id.reported_port == 44818 && id.device_type == 0x22 &&
          id.serial == 0x0012AB34 && id.rev_minor == 4 && id.state == 3 && strcmp(id.product_name, "Fake 843ES Encoder") == 0 &&
          memcmp(pkt + 12, ctx, 8) == 0, "ListIdentity reply round trip");
    check(enip_build_list_identity_reply(pkt, 40, &dev_id, ctx) == 0, "ListIdentity reply refuses a short buffer");

    // device side: CIP request parse and reply build round trip
    const uint8_t set_value[4] = { 0, 0, 0, 0 };
    CipRequest    creq;
    len = cip_build_request(pkt, sizeof(pkt), 0x1001, CIP_SERVICE_SET_ATTRIBUTE_SINGLE, 0xF5, 1, 3, set_value, 4);
    ok = cip_parse_request(pkt, len, &creq);
    check(ok && creq.session == 0x1001 && creq.service == 0x10 && creq.class_id == 0xF5 && creq.instance == 1 &&
          creq.attribute == 3 && creq.data_len == 4, "CIP request parses on the device side");
    len = cip_build_request(pkt, sizeof(pkt), 0x1001, CIP_SERVICE_GET_ATTRIBUTE_SINGLE, 0x0100, 0x0200, -1, NULL, 0);
    ok = cip_parse_request(pkt, len, &creq);
    check(ok && creq.class_id == 0x100 && creq.instance == 0x200 && creq.attribute == -1 && creq.data_len == 0,
          "CIP request with 16-bit segments, no attribute");
    check(!cip_parse_request(pkt, 30, &creq), "truncated CIP request rejected");

    const uint8_t reply_value[4] = { 0x02, 0, 0, 0 };
    creq.service = CIP_SERVICE_GET_ATTRIBUTE_SINGLE;
    len = cip_build_reply(pkt, sizeof(pkt), &creq, 0, reply_value, 4);
    ok = cip_parse_reply(pkt, len, CIP_SERVICE_GET_ATTRIBUTE_SINGLE, &cr, err, sizeof(err));
    check(ok && cr.status == 0 && cr.data_len == 4 && read_u32_le(cr.data) == 2, "CIP reply round trip");
    len = cip_build_reply(pkt, sizeof(pkt), &creq, 0x14, NULL, 0);
    ok = cip_parse_reply(pkt, len, CIP_SERVICE_GET_ATTRIBUTE_SINGLE, &cr, err, sizeof(err));
    check(ok && cr.status == 0x14 && cr.data_len == 0, "CIP error reply round trip");

    // INI
    static Ini   ini;
    static char  ini_text[4096];
    const char  *sample_ini =
        "; settings\n"
        "top = level\n"
        "[gui]\n"
        "  adapter = {ABC-123} \r\n"
        "mask=255.255.255.0\n"
        "# comment\n"
        "broken line without equals\n"
        "disable_after_assign=1\n"
        "mask=255.255.0.0\n"
        "[other]\n"
        "empty=\n"
        "[unclosed\n"
        "after=unclosed\n";
    ini_clear(&ini);
    check(ini_parse(&ini, sample_ini, (int)strlen(sample_ini)), "ini parses");
    check(strcmp(ini_get(&ini, "", "top", "?"), "level") == 0, "ini key before any section");
    check(strcmp(ini_get(&ini, "gui", "adapter", "?"), "{ABC-123}") == 0, "ini trims keys, values and CR");
    check(strcmp(ini_get(&ini, "gui", "mask", "?"), "255.255.0.0") == 0, "ini later key wins");
    check(ini_get_int(&ini, "gui", "disable_after_assign", 0) == 1, "ini int");
    check(strcmp(ini_get(&ini, "other", "empty", "?"), "") == 0, "ini empty value");
    check(strcmp(ini_get(&ini, "other", "after", "?"), "unclosed") == 0, "ini ignores an unclosed [section");
    check(strcmp(ini_get(&ini, "gui", "missing", "fallback"), "fallback") == 0, "ini fallback");
    check(ini_get_int(&ini, "gui", "adapter", 7) == 7, "ini non-number int falls back");
    check(ini.count == 6, "ini entry count");

    check(ini_set(&ini, "gui", "gateway", "0.0.0.0") && ini_set_int(&ini, "new", "x", -5), "ini set");
    len = ini_format(&ini, ini_text, sizeof(ini_text));
    check(len > 0, "ini format");
    static Ini again;
    ini_clear(&again);
    ok = ini_parse(&again, ini_text, len);
    check(ok && again.count == ini.count && strcmp(ini_get(&again, "gui", "gateway", "?"), "0.0.0.0") == 0 &&
          ini_get_int(&again, "new", "x", 0) == -5 && strcmp(ini_get(&again, "", "top", "?"), "level") == 0,
          "ini round trip");
    check(ini_format(&ini, ini_text, 10) == -1, "ini format refuses a short buffer");

    char long_value[INI_MAX_VALUE + 8];
    memset(long_value, 'x', sizeof(long_value) - 1);
    long_value[sizeof(long_value) - 1] = 0;
    check(!ini_set(&ini, "gui", "long", long_value), "ini rejects a too-long value");

    out("selftest: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? EXIT_RUNTIME : EXIT_OK;
}

// ---------------------------------------------------------------------------------------------

static int run_cli(int argc, char **argv)
{
    if (argc < 2)
    {
        print_usage();
        return EXIT_USAGE;
    }

    const char *command = argv[1];

    if (strcmp(command, "help") == 0)
    {
        print_usage();
        return EXIT_OK;
    }
    if (strcmp(command, "selftest") == 0)
        return cmd_selftest();

    int (*run)(int, char **) = NULL;
    if (strcmp(command, "discover") == 0)
        run = cmd_discover;
    else if (strcmp(command, "arp-listen") == 0)
        run = cmd_arp_listen;
    else if (strcmp(command, "arp-scan") == 0)
        run = cmd_arp_scan;
    else if (strcmp(command, "tcpip") == 0)
        run = cmd_tcpip;
    else if (strcmp(command, "disable-bootp") == 0)
        run = cmd_disable_bootp;
    else if (strcmp(command, "bootp-server") == 0)
        run = cmd_bootp_server;
    else if (strcmp(command, "bootp-probe") == 0)
        run = cmd_bootp_probe;
    else if (strcmp(command, "adapters") != 0)
    {
        out("unknown command: %s\n\n", command);
        print_usage();
        return EXIT_USAGE;
    }

    if (!net_init())
    {
        out("error: %s\n", net_last_error());
        return EXIT_RUNTIME;
    }

    int result = run ? run(argc, argv) : cmd_adapters();

    net_shutdown();
    return result;
}

int main(int argc, char **argv)
{
    trace_open_next_to_exe("plc_enet_tool_cli");
    for (int i = 0; i < argc; i++)
        trace("cli", "argv[%d] = \"%s\"", i, argv[i]);

    int result = run_cli(argc, argv);

    fflush(stdout);
    if (g_out_len > 0)
    {
        g_out_line[g_out_len] = 0;
        trace("cli", "%s", g_out_line);
    }
    trace("cli", "exit code %d", result);
    trace_close();
    return result;
}
