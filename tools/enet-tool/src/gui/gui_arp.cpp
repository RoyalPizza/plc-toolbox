// PLC Enet Tool - GUI: ARP tab (listen and scan, needs Npcap)

#include <stdio.h>
#include <string.h>

#include "imgui.h"
#include "net.hpp"
#include "arp.hpp"
#include "gui.hpp"

struct ArpRow
{
    ArpHost host;
    bool    from_listen;
    bool    from_scan;
};

#define MAX_ARP_ROWS 1024

static ArpListen g_listen;
static bool      g_listening;
static ArpScan   g_scan;
static bool      g_scanning;
static char      g_range[64];
static bool      g_probe;
static ArpRow    g_rows[MAX_ARP_ROWS];
static int       g_row_count;
static uint32_t  g_start_ms;           // base for "first seen" across listen + scan

bool arp_listening(void)
{
    return g_listening;
}

bool arp_scanning(void)
{
    return g_scanning;
}

static void start_listen(void)
{
    const NetAdapter *a = gui_nic();
    if (!a || g_listening || !gui_npcap())
        return;
    if (!arp_listen_start(&g_listen, a, 0))
    {
        log_msg("ARP listen failed: %s", g_listen.error);
        return;
    }
    if (!g_scanning && g_row_count == 0)
        g_start_ms = net_time_ms();
    g_listening = true;
    log_msg("ARP: listening on %s (%s). Power-cycle the device now.", ip_str(a->ip), a->name);
}

static void stop_listen(void)
{
    if (!g_listening)
        return;
    arp_listen_stop(&g_listen);
    g_listening = false;
    log_msg("ARP: stopped listening (%d ARP frames seen).", g_listen.frames);
}

static void start_scan(void)
{
    const NetAdapter *a = gui_nic();
    if (!a || g_scanning || !gui_npcap())
        return;

    uint32_t first, last;
    if (!arp_parse_range(g_range, &first, &last))
    {
        log_msg("ARP scan: '%s' isn't a valid range (use 10.0.0.0/24, 10.0.0.5-10.0.0.40, or one IP).", g_range);
        return;
    }
    if (!arp_scan_start(&g_scan, a, g_probe ? 0 : a->ip, first, last, 1000))
    {
        log_msg("ARP scan failed: %s", g_scan.error);
        return;
    }
    if (!g_listening && g_row_count == 0)
        g_start_ms = net_time_ms();
    g_scanning = true;
    log_msg("ARP scan of %s - %s (%u addresses) on %s%s...", ip_str(first), ip_str(last), g_scan.total, a->name,
            g_probe ? " as probes from 0.0.0.0" : "");
}

void arp_stop(void)
{
    stop_listen();
    if (g_scanning)
    {
        arp_scan_stop(&g_scan);
        g_scanning = false;
    }
}

// Merges hosts into the table (by IP + MAC).
static void add_hosts(const ArpHost *hosts, int count, uint32_t base_ms, bool from_listen)
{
    for (int i = 0; i < count; i++)
    {
        const ArpHost *h = &hosts[i];
        int            k = 0;
        while (k < g_row_count && !(g_rows[k].host.ip == h->ip && memcmp(g_rows[k].host.mac, h->mac, 6) == 0))
            k++;
        if (k == g_row_count)
        {
            if (g_row_count >= MAX_ARP_ROWS)
                continue;
            memset(&g_rows[k], 0, sizeof(g_rows[k]));
            g_rows[k].host = *h;
            g_rows[k].host.first_ms = base_ms - g_start_ms + h->first_ms;
            g_row_count++;
        }
        if (from_listen)
            g_rows[k].from_listen = true;
        else
            g_rows[k].from_scan = true;
    }
}

void arp_poll(void)
{
    if (g_listening)
    {
        if (!arp_listen_poll(&g_listen))
        {
            log_msg("ARP listen error: %s", g_listen.error);
            arp_listen_stop(&g_listen);
            g_listening = false;
        }
        add_hosts(g_listen.hosts, g_listen.count, g_listen.start_ms, true);
    }

    if (g_scanning)
    {
        bool running = arp_scan_poll(&g_scan);
        add_hosts(g_scan.hosts, g_scan.count, g_scan.start_ms, false);
        if (!running)
        {
            arp_scan_stop(&g_scan);
            g_scanning = false;
            if (g_scan.error[0])
                log_msg("ARP scan error: %s", g_scan.error);
            else
                log_msg("ARP scan: %d device(s) answered.", g_scan.count);
        }
    }
}

void arp_tab(void)
{
    if (!gui_npcap())
    {
        ImGui::TextWrapped("ARP discovery needs Npcap, and it isn't installed. Windows doesn't let normal programs see ARP.");
        ImGui::TextLinkOpenURL("Get Npcap from npcap.com", "https://npcap.com");
        ImGui::TextColored(COLOR_MUTED, "When installing, leave \"Restrict Npcap driver's access to Administrators only\" unchecked.\n"
                                        "Restart this program afterwards.");
        return;
    }

    const NetAdapter *a = gui_nic();
    ImGui::BeginDisabled(!a);
    if (!g_listening)
    {
        if (ImGui::Button("Listen"))
            start_listen();
    }
    else if (ImGui::Button("Stop listening"))
        stop_listen();
    ImGui::SetItemTooltip("Shows every device as it sends ARP, on any subnet.\n"
                          "Devices announce their IP when they power up: start listening, then power-cycle the device.");

    ImGui::SameLine(0, ImGui::GetFontSize() * 2);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11);
    bool enter = ImGui::InputTextWithHint("##range", "range, e.g. 192.168.1.0/24", g_range, sizeof(g_range),
                                          ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::Checkbox("Probe", &g_probe);
    ImGui::SetItemTooltip("Ask from 0.0.0.0 (ACD-style probe) instead of this PC's IP.\n"
                          "Helps with devices that ignore requests from another subnet.");
    ImGui::SameLine();
    ImGui::BeginDisabled(g_scanning);
    if (ImGui::Button(g_scanning ? "Scanning..." : "Scan") || (enter && !g_scanning))
        start_scan();
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Clear"))
        g_row_count = 0;

    if (g_listening)
        ImGui::TextColored(COLOR_OK, "Listening... %d ARP frames so far. Power-cycle the device now.", g_listen.frames);

    if (g_row_count == 0)
    {
        ImGui::TextColored(COLOR_MUTED, "No devices yet. ARP gives IP and MAC only; right-click a device to identify it.");
        return;
    }

    if (!ImGui::BeginTable("arp", 6, TABLE_FLAGS))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("First seen", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5);
    ImGui::TableSetupColumn("IP");
    ImGui::TableSetupColumn("MAC");
    ImGui::TableSetupColumn("Vendor");
    ImGui::TableSetupColumn("Seen as");
    ImGui::TableSetupColumn("Subnet");
    ImGui::TableHeadersRow();

    for (int i = 0; i < g_row_count; i++)
    {
        const ArpRow *r = &g_rows[i];
        bool          conflict = false;
        for (int k = 0; k < g_row_count; k++)
        {
            if (k != i && g_rows[k].host.ip == r->host.ip && memcmp(g_rows[k].host.mac, r->host.mac, 6) != 0)
                conflict = true;
        }

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        char id[32];
        snprintf(id, sizeof(id), "%.1fs##arp%d", r->host.first_ms / 1000.0, i);
        ImGui::Selectable(id, false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
        row_context_menu("arpmenu", r->host.ip, r->host.mac);
        ImGui::TableNextColumn();
        if (conflict)
        {
            ImGui::TextColored(COLOR_ERROR, "%s (conflict)", ip_str(r->host.ip));
            ImGui::SetItemTooltip("This IP is used by more than one MAC.");
        }
        else
            ImGui::TextUnformatted(ip_str(r->host.ip));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(mac_str(r->host.mac));
        ImGui::TableNextColumn();
        const char *vendor = arp_mac_vendor(r->host.mac);
        ImGui::TextUnformatted(vendor ? vendor : "");
        ImGui::TableNextColumn();
        ImGui::Text("%s%s", arp_kind_name(r->host.kind), r->from_scan && r->from_listen ? " (scan + listen)" : "");
        ImGui::TableNextColumn();
        if (a && !gui_same_subnet(a, r->host.ip))
            ImGui::TextColored(COLOR_WARN, "other subnet");
        else
            ImGui::TextColored(COLOR_MUTED, "same");
    }
    ImGui::EndTable();
}
