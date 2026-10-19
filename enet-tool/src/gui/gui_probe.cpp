// PLC Enet Tool - GUI: Probe tab (look for other BOOTP/DHCP servers)

#include <stdio.h>
#include <string.h>

#include "imgui.h"
#include "net.hpp"
#include "bootp.hpp"
#include "gui.hpp"

static BootpProbe g_probe;
static bool       g_running;
static bool       g_done;
static int        g_type;              // 0 both, 1 bootp, 2 dhcp
static char       g_mac[32];
static uint8_t    g_used_mac[6];
static bool       g_mac_given;
static uint32_t   g_nic_ip;

void probe_set_mac(const char *mac)
{
    copy_text(g_mac, sizeof(g_mac), mac);
}

bool probe_running(void)
{
    return g_running;
}

static void start(void)
{
    const NetAdapter *a = gui_nic();
    if (!a || g_running)
        return;

    g_mac_given = g_mac[0] != 0;
    if (g_mac_given)
    {
        if (!net_parse_mac(g_mac, g_used_mac))
        {
            log_msg("Probe: '%s' isn't a MAC address.", g_mac);
            return;
        }
    }
    else
    {
        // made-up, locally administered MAC (02-...), so it can't belong to real hardware
        uint32_t t = net_time_ms() * 2654435761u;
        uint8_t  made_up[6] = { 0x02, 0x50, 0x4C, (uint8_t)(t >> 24), (uint8_t)(t >> 16), (uint8_t)(t >> 8) };
        memcpy(g_used_mac, made_up, 6);
    }

    bool bootp = g_type != 2, dhcp = g_type != 1;
    if (!bootp_probe_start(&g_probe, a->ip, g_used_mac, bootp, dhcp, 5000))
    {
        log_msg("Probe failed: %s\nPort 68 on %s may be in use by another program.", g_probe.error, ip_str(a->ip));
        return;
    }
    g_running = true;
    g_done = false;
    g_nic_ip = a->ip;
    log_msg("Probe: asking for an address on %s as MAC %s%s...", a->name, mac_str(g_used_mac), g_mac_given ? "" : " (made up)");
}

void probe_poll(void)
{
    if (!g_running || bootp_probe_poll(&g_probe))
        return;

    bootp_probe_stop(&g_probe);
    g_running = false;
    g_done = true;

    int others = 0;
    for (int i = 0; i < g_probe.count; i++)
    {
        if (g_probe.replies[i].from_ip != g_nic_ip)
            others++;
    }
    if (g_probe.error[0])
        log_msg("Probe error: %s", g_probe.error);
    else if (others == 0)
        log_msg("Probe: no other BOOTP/DHCP server answered. That's normal on a plant network.");
    else
        log_msg("Probe: %d repl%s from other servers. They may give your device an address before this tool does.",
                others, others == 1 ? "y" : "ies");
}

void probe_stop(void)
{
    if (!g_running)
        return;
    bootp_probe_stop(&g_probe);
    g_running = false;
}

void probe_tab(void)
{
    ImGui::BeginDisabled(!gui_nic() || g_running);
    if (ImGui::Button(g_running ? "Probing..." : "Probe"))
        start();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    const char *types[] = { "BOOTP + DHCP", "BOOTP only", "DHCP only" };
    ImGui::Combo("##type", &g_type, types, 3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11);
    ImGui::InputTextWithHint("##probemac", "MAC (empty = made up)", g_mac, sizeof(g_mac), ImGuiInputTextFlags_CharsNoBlank);
    help_marker("Asks for an address like a device would, listens for 5 s, and lists every server that answers.\n"
                "It never accepts an offer, so it never takes an address.\n"
                "With a device's MAC, it also finds a server that is set up for that one device.");

    if (!g_running && !g_done)
    {
        ImGui::TextColored(COLOR_MUTED, "Use this to prove no other BOOTP/DHCP server will answer your device first.");
        return;
    }
    if (g_running)
        ImGui::TextColored(COLOR_MUTED, "Listening for replies...");

    if (g_probe.count == 0)
    {
        if (g_done)
        {
            ImGui::TextColored(COLOR_OK, "No BOOTP/DHCP server answered. That's normal on a plant network.");
            if (!g_mac_given)
                ImGui::TextColored(COLOR_MUTED, "A server set up for specific devices only answers their MACs: enter a device's MAC to check for one.");
        }
        return;
    }

    if (!ImGui::BeginTable("probe", 7, TABLE_FLAGS))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Time");
    ImGui::TableSetupColumn("Server");
    ImGui::TableSetupColumn("Type");
    ImGui::TableSetupColumn("Offers");
    ImGui::TableSetupColumn("Mask");
    ImGui::TableSetupColumn("Gateway");
    ImGui::TableSetupColumn("Lease");
    ImGui::TableHeadersRow();

    for (int i = 0; i < g_probe.count; i++)
    {
        const BootpProbeReply *e = &g_probe.replies[i];
        const BootpPacket     *r = &e->reply;

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("%.1fs", e->time_ms / 1000.0);
        ImGui::TableNextColumn();
        if (e->from_ip == g_nic_ip)
            ImGui::TextColored(COLOR_MUTED, "%s (this PC)", ip_str(e->from_ip));
        else
            ImGui::TextColored(COLOR_WARN, "%s", ip_str(e->from_ip));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(bootp_type_name(r->dhcp_type, r->op));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(ip_str(r->yiaddr));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(r->mask ? ip_str(r->mask) : "");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(r->router ? ip_str(r->router) : "");
        ImGui::TableNextColumn();
        if (r->lease_s == 0xFFFFFFFF)
            ImGui::TextUnformatted("infinite");
        else if (r->lease_s)
            ImGui::Text("%u s", r->lease_s);
    }
    ImGui::EndTable();
}
