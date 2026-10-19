// PLC Enet Tool - GUI: Device tab (CIP: read TCP/IP settings, Disable BOOTP/DHCP)

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "imgui.h"
#include "net.hpp"
#include "arp.hpp"
#include "cip.hpp"
#include "gui.hpp"

static CipJob g_job;
static bool   g_running;
static bool   g_have_info;             // g_job.info is from a finished read
static bool   g_reread;                // quiet re-read after a successful disable
static char   g_ip[32];
static char   g_result[512];
static bool   g_result_ok;

static bool   g_open_confirm;
static char   g_confirm_ip[32];

static void start(int kind, const char *ip_text)
{
    uint32_t ip = 0;
    if (g_running)
        return;
    if (!net_parse_ip(ip_text, &ip) || ip == 0)
    {
        g_result_ok = false;
        snprintf(g_result, sizeof(g_result), "'%s' isn't a valid IP address.", ip_text);
        return;
    }

    copy_text(g_ip, sizeof(g_ip), ip_text);
    g_have_info = false;
    g_result[0] = 0;
    g_running = cip_job_start(&g_job, kind, ip, 3000);
    if (kind == CIP_JOB_READ_TCPIP)
        log_msg("Device: reading the TCP/IP settings of %s...", ip_str(ip));
    else
        log_msg("Device: switching %s to static (Disable BOOTP/DHCP)...", ip_str(ip));

    if (!g_running)   // failed immediately
    {
        cip_job_summary(&g_job, g_result, sizeof(g_result));
        g_result_ok = false;
        log_msg("%s", g_result);
    }
}

void device_read(const char *ip)
{
    gui_select_tab("Device");
    start(CIP_JOB_READ_TCPIP, ip);
}

void device_confirm_disable(const char *ip)
{
    copy_text(g_confirm_ip, sizeof(g_confirm_ip), ip);
    g_open_confirm = true;
}

bool device_running(void)
{
    return g_running;
}

void device_poll(void)
{
    if (!g_running || cip_job_poll(&g_job))
        return;

    g_running = false;
    if (g_reread)
    {
        // show the new settings, keep the disable message
        g_reread = false;
        g_have_info = g_job.result == CIP_RESULT_OK;
        return;
    }

    cip_job_summary(&g_job, g_result, sizeof(g_result));
    g_result_ok = g_job.result == CIP_RESULT_OK || g_job.result == CIP_RESULT_ALREADY_STATIC;
    g_have_info = g_job.kind == CIP_JOB_READ_TCPIP && g_job.result == CIP_RESULT_OK;
    log_msg("%s", g_result);

    if (g_job.kind == CIP_JOB_DISABLE_BOOTP && g_result_ok)
    {
        g_reread = true;
        g_running = cip_job_start(&g_job, CIP_JOB_READ_TCPIP, g_job.ip, 3000);
        if (!g_running)
            g_reread = false;
    }
}

void device_stop(void)
{
    if (!g_running)
        return;
    cip_job_cancel(&g_job);
    g_running = false;
    g_reread = false;
}

static void info_row(const char *label, const char *fmt, ...)
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextColored(COLOR_MUTED, "%s", label);
    ImGui::TableNextColumn();
    va_list args;
    va_start(args, fmt);
    ImGui::TextV(fmt, args);
    va_end(args);
}

static void info_not_available(const char *label, uint8_t status)
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextColored(COLOR_MUTED, "%s", label);
    ImGui::TableNextColumn();
    ImGui::TextColored(COLOR_MUTED, "not available: %s", status == CIP_NOT_READ ? "not read" : cip_status_text(status));
}

void device_tab(void)
{
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
    bool enter = ImGui::InputTextWithHint("##devip", "device IP", g_ip, sizeof(g_ip),
                                          ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(g_running);
    if (ImGui::Button("Read settings") || (enter && !g_running))
        start(CIP_JOB_READ_TCPIP, g_ip);
    ImGui::SameLine();
    if (ImGui::Button("Disable BOOTP/DHCP..."))
        device_confirm_disable(g_ip);
    ImGui::EndDisabled();
    help_marker("Reads and changes the device's TCP/IP Interface object over CIP (TCP 44818).\n"
                "The device must be reachable from this PC: same subnet, or routed.");

    if (g_running && !g_reread)
        ImGui::TextColored(COLOR_MUTED, "Talking to %s...", ip_str(g_job.ip));
    else if (g_result[0])
        ImGui::TextColored(g_result_ok ? COLOR_OK : COLOR_ERROR, "%s", g_result);

    if (!g_have_info)
        return;

    const CipTcpIpInfo *i = &g_job.info;
    ImGui::Spacing();

    // notes first: they're what matters
    if (i->control_status == 0 && (i->control & CIP_CONTROL_METHOD_MASK) != CIP_CONTROL_STATIC)
        ImGui::TextColored(COLOR_WARN, "BOOTP/DHCP is on. The device drops this IP at the next power cycle and asks again.\n"
                                       "Use Disable BOOTP/DHCP to keep it.");
    if (i->iface_status_status == 0 && (i->iface_status & CIP_STATUS_CONFIG_MASK) == CIP_STATUS_FROM_HARDWARE)
        ImGui::TextColored(COLOR_WARN, "The address comes from the hardware switches, which override software settings.");
    if (i->capability_status == 0 && !(i->capability & CIP_CAP_SETTABLE))
        ImGui::TextColored(COLOR_WARN, "The device says its IP configuration isn't settable over the network.");
    if (i->iface_status_status == 0 && (i->iface_status & (CIP_STATUS_ACD_CONFLICT | CIP_STATUS_ACD_FAULT)))
        ImGui::TextColored(COLOR_ERROR, "The device reports an IP address conflict.");

    if (!ImGui::BeginTable("info", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit))
        return;

    if (i->control_status == 0)
        info_row("Configured by", "%s   (Configuration Control 0x%08X)", cip_method_name(i->control), i->control);
    else
        info_not_available("Configured by", i->control_status);

    if (i->config_status == 0)
    {
        info_row("IP address", "%s", ip_str(i->config.ip));
        info_row("Subnet mask", "%s", ip_str(i->config.mask));
        info_row("Gateway", "%s", ip_str(i->config.gateway));
        info_row("DNS", "%s, %s", ip_str(i->config.dns1), ip_str(i->config.dns2));
        info_row("Domain", "%s", i->config.domain[0] ? i->config.domain : "-");
    }
    else
        info_not_available("IP settings", i->config_status);

    if (i->hostname_status == 0)
        info_row("Host name", "%s", i->hostname[0] ? i->hostname : "-");
    else
        info_not_available("Host name", i->hostname_status);

    if (i->mac_status == 0)
    {
        const char *vendor = arp_mac_vendor(i->mac);
        info_row("MAC", "%s%s%s%s", mac_str(i->mac), vendor ? "   (" : "", vendor ? vendor : "", vendor ? ")" : "");
    }
    else
        info_not_available("MAC", i->mac_status);

    if (i->iface_status_status == 0)
    {
        const char *source = "unknown";
        switch (i->iface_status & CIP_STATUS_CONFIG_MASK)
        {
        case CIP_STATUS_NOT_CONFIGURED:     source = "not configured"; break;
        case CIP_STATUS_FROM_BOOTP_DHCP_NV: source = "from BOOTP/DHCP or stored settings"; break;
        case CIP_STATUS_FROM_HARDWARE:      source = "from hardware switches"; break;
        }
        info_row("Status", "0x%08X: %s%s", i->iface_status, source,
                 (i->iface_status & CIP_STATUS_CONFIG_PENDING) ? ", change pending" : "");
    }
    else
        info_not_available("Status", i->iface_status_status);

    if (i->capability_status == 0)
    {
        uint32_t c = i->capability;
        info_row("Capability", "0x%08X:%s%s%s%s%s%s%s%s", c,
                 (c & CIP_CAP_BOOTP_CLIENT) ? " BOOTP" : "", (c & CIP_CAP_DHCP_CLIENT) ? " DHCP" : "",
                 (c & CIP_CAP_DNS_CLIENT) ? " DNS" : "", (c & CIP_CAP_DHCP_DNS_UPDATE) ? " DHCP-DNS-update" : "",
                 (c & CIP_CAP_SETTABLE) ? " settable" : "", (c & CIP_CAP_HARDWARE_CONFIGURABLE) ? " hardware-configurable" : "",
                 (c & CIP_CAP_CHANGE_NEEDS_RESET) ? " change-needs-reset" : "", (c & CIP_CAP_ACD) ? " ACD" : "");
    }
    else
        info_not_available("Capability", i->capability_status);

    ImGui::EndTable();
}

void device_popups(void)
{
    if (g_open_confirm)
    {
        ImGui::OpenPopup("Disable BOOTP/DHCP?");
        g_open_confirm = false;
    }
    if (!ImGui::BeginPopupModal("Disable BOOTP/DHCP?", NULL, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    ImGui::Text("Switch %s to static, keeping its current IP settings?", g_confirm_ip);
    ImGui::TextColored(COLOR_MUTED, "After this it won't ask for an address at power-up anymore.");
    if (ImGui::Button("Switch to static"))
    {
        gui_select_tab("Device");
        start(CIP_JOB_DISABLE_BOOTP, g_confirm_ip);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
