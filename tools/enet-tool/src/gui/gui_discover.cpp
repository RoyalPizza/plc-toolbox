// PLC Enet Tool - GUI: Discover tab (ListIdentity)

#include <stdio.h>
#include <string.h>

#include "imgui.h"
#include "net.hpp"
#include "enip.hpp"
#include "gui.hpp"

static EnipDiscovery g_disc;
static bool          g_running;
static bool          g_done;           // results in g_disc are valid
static int           g_delay = ENIP_DEFAULT_MAX_DELAY_MS;
static char          g_target[32];

void discover_start(const char *target_text)
{
    const NetAdapter *a = gui_nic();
    if (!a || g_running)
        return;

    if (target_text)
        copy_text(g_target, sizeof(g_target), target_text);

    uint32_t target = 0;
    if (g_target[0] && (!net_parse_ip(g_target, &target) || target == 0))
    {
        log_msg("Discover: '%s' isn't a valid IP address.", g_target);
        return;
    }

    int timeout = (g_delay ? g_delay : ENIP_DEFAULT_MAX_DELAY_MS) + 1000;

    if (!enip_discovery_start(&g_disc, a->ip, target, g_delay, timeout))
    {
        log_msg("Discover failed: %s", g_disc.error);
        return;
    }
    g_running = true;
    g_done = false;
    if (target)
        log_msg("Discover: asking %s from %s (%s)...", ip_str(target), ip_str(a->ip), a->name);
    else
        log_msg("Discover: broadcasting ListIdentity on %s (%s), waiting %d ms...", ip_str(a->ip), a->name, timeout);
}

bool discover_running(void)
{
    return g_running;
}

void discover_poll(void)
{
    if (!g_running || enip_discovery_poll(&g_disc))
        return;

    enip_discovery_stop(&g_disc);
    g_running = false;
    g_done = true;
    if (g_disc.error[0])
        log_msg("Discover failed: %s", g_disc.error);
    else
        log_msg("Discover: %d device(s) found.%s", g_disc.count,
                g_disc.count ? "" : " (Zero is normal on a network without EtherNet/IP devices.)");
}

void discover_stop(void)
{
    if (!g_running)
        return;
    enip_discovery_stop(&g_disc);
    g_running = false;
}

void discover_tab(void)
{
    ImGui::BeginDisabled(!gui_nic() || g_running);
    if (ImGui::Button(g_running ? "Discovering..." : "Discover"))
        discover_start(NULL);
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
    ImGui::InputInt("Max delay (ms)", &g_delay, 0, 0);
    if (g_delay < 0)
        g_delay = 0;
    if (g_delay > 65535)
        g_delay = 65535;
    help_marker("Devices wait a random 0..max delay before replying so a broadcast doesn't flood the wire.\n"
                "Keep it at or below about 2500 ms: Windows Firewall only accepts broadcast replies for ~3 s.");

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
    if (ImGui::InputTextWithHint("##target", "only this IP (optional)", g_target, sizeof(g_target),
                                 ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_EnterReturnsTrue))
        discover_start(NULL);
    help_marker("Leave empty to broadcast. With an IP, asks that one device directly (unicast).");

    ImGui::SameLine();
    if (ImGui::Button("Clear"))
    {
        g_done = false;
        g_disc.count = 0;
    }

    if (!g_running && !g_done)
    {
        ImGui::TextColored(COLOR_MUTED, "Broadcasts a ListIdentity request. Every EtherNet/IP device that hears it answers with its identity.\n"
                                        "Right-click a device for more actions.");
        return;
    }

    if (g_disc.count == 0)
    {
        ImGui::TextColored(COLOR_MUTED, g_running ? "Waiting for replies..." : "No devices answered.");
        return;
    }

    if (!ImGui::BeginTable("devices", 8, TABLE_FLAGS))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("IP");
    ImGui::TableSetupColumn("Vendor");
    ImGui::TableSetupColumn("Type");
    ImGui::TableSetupColumn("Product");
    ImGui::TableSetupColumn("Rev");
    ImGui::TableSetupColumn("Serial");
    ImGui::TableSetupColumn("Status");
    ImGui::TableSetupColumn("Reply ms");
    ImGui::TableHeadersRow();

    for (int i = 0; i < g_disc.count; i++)
    {
        const EnipIdentity *d = &g_disc.devices[i];
        const char         *vendor = enip_vendor_name(d->vendor_id);
        const char         *type = enip_device_type_name(d->device_type);

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        char id[32];
        snprintf(id, sizeof(id), "%s##dev%d", ip_str(d->from_ip), i);
        ImGui::Selectable(id, false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
        row_context_menu("devmenu", d->from_ip, NULL);
        if (d->reported_ip != d->from_ip)
        {
            ImGui::SameLine();
            ImGui::TextColored(COLOR_WARN, "(!)");
            ImGui::SetItemTooltip("The reply came from %s but the device reports its IP as %s.",
                                  ip_str(d->from_ip), ip_str(d->reported_ip));
        }
        ImGui::TableNextColumn();
        if (vendor) ImGui::TextUnformatted(vendor); else ImGui::Text("Vendor %u", d->vendor_id);
        ImGui::TableNextColumn();
        if (type) ImGui::TextUnformatted(type); else ImGui::Text("Type 0x%02X", d->device_type);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(d->product_name);
        ImGui::TableNextColumn();
        ImGui::Text("%u.%03u", d->rev_major, d->rev_minor);
        ImGui::TableNextColumn();
        ImGui::Text("%08X", d->serial);
        ImGui::TableNextColumn();
        ImGui::Text("0x%04X", d->status);
        ImGui::TableNextColumn();
        ImGui::Text("%u", d->reply_ms);
    }
    ImGui::EndTable();
}
