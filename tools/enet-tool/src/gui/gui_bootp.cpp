// PLC Enet Tool - GUI: BOOTP/DHCP tab (commissioning server)

#include <stdio.h>
#include <string.h>

#include "imgui.h"
#include "net.hpp"
#include "arp.hpp"
#include "bootp.hpp"
#include "commission.hpp"
#include "gui.hpp"

struct RequestRow
{
    uint32_t    time_ms;
    uint8_t     mac[6];
    int         type;
    uint32_t    requested_ip;
    char        hostname[64];
    char        vendor_class[64];
    BootpAction action;
    uint32_t    ip;
};

#define MAX_REQUEST_ROWS 2000

static Commission g_comm;
static bool       g_running;
static uint32_t   g_nic_ip;
static RequestRow g_requests[MAX_REQUEST_ROWS];
static int        g_request_count;
static int        g_reported[BOOTP_MAX_ASSIGNMENTS];   // Disable attempts already logged, per item
static char       g_mask[32];
static char       g_gateway[32] = "0.0.0.0";
static bool       g_disable_after = true;

// Assign popup
static bool g_open_assign;
static char g_assign_mac[32];
static char g_assign_ip[32];
static bool g_assign_disable;
static char g_assign_error[256];

void bootp_load_settings(const Ini *ini)
{
    copy_text(g_mask, sizeof(g_mask), ini_get(ini, "gui", "mask", ""));
    copy_text(g_gateway, sizeof(g_gateway), ini_get(ini, "gui", "gateway", "0.0.0.0"));
    g_disable_after = ini_get_int(ini, "gui", "disable_after_assign", 1) != 0;
}

void bootp_save_settings(Ini *ini)
{
    ini_set(ini, "gui", "mask", g_mask);
    ini_set(ini, "gui", "gateway", g_gateway);
    ini_set_int(ini, "gui", "disable_after_assign", g_disable_after ? 1 : 0);
}

bool bootp_running(void)
{
    return g_running;
}

static void start_server(void)
{
    const NetAdapter *a = gui_nic();
    if (!a || g_running)
        return;

    uint32_t mask = a->mask, gateway = 0;
    if (g_mask[0] && (!net_parse_ip(g_mask, &mask) || !net_is_mask(mask)))
    {
        log_msg("BOOTP/DHCP: '%s' isn't a valid mask.", g_mask);
        return;
    }
    if (g_gateway[0] && !net_parse_ip(g_gateway, &gateway))
    {
        log_msg("BOOTP/DHCP: '%s' isn't a valid gateway.", g_gateway);
        return;
    }

    if (!commission_start(&g_comm, a->ip, mask, gateway))
    {
        log_msg("BOOTP/DHCP: can't listen on %s:%d: %s\n"
                "Another BOOTP/DHCP server (Rockwell BOOTP-DHCP tool, Windows ICS, or the CLI) may be using port 67.",
                ip_str(a->ip), BOOTP_SERVER_PORT, g_comm.error);
        return;
    }
    g_running = true;
    g_nic_ip = a->ip;
    g_request_count = 0;
    memset(g_reported, 0, sizeof(g_reported));
    log_msg("BOOTP/DHCP server on %s:%d (%s). Mask %s, gateway %s. Only assigned MACs get answers.",
            ip_str(a->ip), BOOTP_SERVER_PORT, a->name, ip_str(mask), gateway ? ip_str(gateway) : "none");
}

void bootp_stop(void)
{
    if (!g_running)
        return;
    commission_stop(&g_comm);
    g_running = false;
    log_msg("BOOTP/DHCP server stopped.");
}

void bootp_poll(void)
{
    if (!g_running)
        return;

    BootpEvent events[32];
    int        count = commission_poll(&g_comm, events, 32);
    if (count < 0)
    {
        log_msg("BOOTP/DHCP server error: %s", g_comm.error);
        commission_stop(&g_comm);
        g_running = false;
        return;
    }

    for (int i = 0; i < count; i++)
    {
        const BootpEvent  *e = &events[i];
        const BootpPacket *r = &e->request;

        if (g_request_count >= MAX_REQUEST_ROWS)
        {
            memmove(&g_requests[0], &g_requests[1], (MAX_REQUEST_ROWS - 1) * sizeof(RequestRow));
            g_request_count--;
        }
        RequestRow *row = &g_requests[g_request_count++];
        row->time_ms      = e->time_ms;
        memcpy(row->mac, r->mac, 6);
        row->type         = r->dhcp_type;
        row->requested_ip = r->requested_ip;
        copy_text(row->hostname, sizeof(row->hostname), r->hostname);
        copy_text(row->vendor_class, sizeof(row->vendor_class), r->vendor_class);
        row->action       = e->action;
        row->ip           = e->ip;

        bool answered = e->ip && e->action != BOOTP_ACTION_IGNORED;
        log_msg("BOOTP/DHCP: %s%s %s -> %s%s%s", mac_str(r->mac), arp_mac_vendor(r->mac) ? " (Rockwell)" : "",
                bootp_type_name(r->dhcp_type, r->op), bootp_action_text(e->action), answered ? " " : "",
                answered ? ip_str(e->ip) : "");
    }

    for (int i = 0; i < g_comm.count; i++)
    {
        CommissionItem *item = &g_comm.items[i];
        if (item->attempts_done < g_reported[i])
            g_reported[i] = 0;                         // the device asked again: counting starts over
        if (item->attempts_done <= g_reported[i])
            continue;
        g_reported[i] = item->attempts_done;
        if (item->state == COMMISSION_DISABLING)
            log_msg("Disable BOOTP/DHCP on %s (attempt %d): not reachable yet, retrying.", ip_str(item->ip), item->attempts_done);
        else
            log_msg("Disable BOOTP/DHCP on %s (attempt %d): %s", ip_str(item->ip), item->attempts_done, item->detail);
    }
}

static ImVec4 state_color(int state)
{
    switch (state)
    {
    case COMMISSION_DISABLED:
    case COMMISSION_ASSIGNED:       return COLOR_OK;
    case COMMISSION_DISABLE_FAILED:
    case COMMISSION_DECLINED:       return COLOR_ERROR;
    case COMMISSION_OFFERED:
    case COMMISSION_DISABLING:      return COLOR_WARN;
    }
    return COLOR_MUTED;
}

static void open_assign(const uint8_t *mac)
{
    g_assign_mac[0] = 0;
    if (mac)
        copy_text(g_assign_mac, sizeof(g_assign_mac), mac_str(mac));
    g_assign_ip[0] = 0;
    g_assign_disable = g_disable_after;
    g_assign_error[0] = 0;
    g_open_assign = true;
}

static void assign_popup(void)
{
    if (g_open_assign)
    {
        ImGui::OpenPopup("Assign an address");
        g_open_assign = false;
    }
    if (!ImGui::BeginPopupModal("Assign an address", NULL, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    ImGui::InputText("MAC", g_assign_mac, sizeof(g_assign_mac), ImGuiInputTextFlags_CharsNoBlank);
    if (ImGui::IsWindowAppearing() && g_assign_mac[0])
        ImGui::SetKeyboardFocusHere();     // MAC is filled in: start in the IP field
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    bool enter = ImGui::InputText("IP address", g_assign_ip, sizeof(g_assign_ip),
                                  ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::Checkbox("Disable BOOTP/DHCP after assigning", &g_assign_disable);

    const NetAdapter *a = gui_nic();
    uint32_t          ip = 0;
    if (a && net_parse_ip(g_assign_ip, &ip) && ip && !gui_same_subnet(a, ip))
        ImGui::TextColored(COLOR_WARN, "%s isn't on %s's subnet: this PC may not reach it afterwards.", g_assign_ip, a->name);
    if (g_assign_error[0])
        ImGui::TextColored(COLOR_ERROR, "%s", g_assign_error);

    if (ImGui::Button("Assign") || enter)
    {
        uint8_t mac[6];
        g_assign_error[0] = 0;
        if (!net_parse_mac(g_assign_mac, mac))
            copy_text(g_assign_error, sizeof(g_assign_error), "That isn't a MAC address (e.g. 00-00-BC-12-34-56).");
        else if (!net_parse_ip(g_assign_ip, &ip) || !net_is_host_ip(ip, g_comm.server.mask, g_nic_ip))
            copy_text(g_assign_error, sizeof(g_assign_error), "That isn't a usable IP address.");
        else if (ip == g_nic_ip)
            copy_text(g_assign_error, sizeof(g_assign_error), "That's this PC's own address.");
        else if (!commission_add(&g_comm, mac, ip, g_assign_disable))
            snprintf(g_assign_error, sizeof(g_assign_error), "Can't add: %s.", g_comm.error);
        else
        {
            g_reported[g_comm.count - 1] = 0;
            log_msg("BOOTP/DHCP: assigned %s -> %s%s. It gets the address on its next request.", mac_str(mac), ip_str(ip),
                    g_assign_disable ? ", then Disable BOOTP/DHCP" : "");
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

static void requests_table(void)
{
    if (!ImGui::BeginTable("requests_table", 5, TABLE_FLAGS))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 4);
    ImGui::TableSetupColumn("MAC");
    ImGui::TableSetupColumn("Type");
    ImGui::TableSetupColumn("Details");
    ImGui::TableSetupColumn("Action");
    ImGui::TableHeadersRow();

    for (int i = 0; i < g_request_count; i++)
    {
        const RequestRow *r = &g_requests[i];
        bool              ignored = r->action == BOOTP_ACTION_IGNORED || r->action == BOOTP_ACTION_OTHER_SERVER;

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        char id[32];
        snprintf(id, sizeof(id), "%.1fs##req%d", r->time_ms / 1000.0, i);
        if (ImGui::Selectable(id, false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap) && g_running)
            open_assign(r->mac);
        ImGui::SetItemTooltip(g_running ? "Click to assign this MAC an address." : "Start the server to assign addresses.");
        row_context_menu("reqmenu", 0, r->mac);

        ImGui::TableNextColumn();
        ImGui::TextColored(ignored ? COLOR_MUTED : COLOR_OK, "%s%s", mac_str(r->mac), arp_mac_vendor(r->mac) ? "  Rockwell" : "");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(bootp_type_name(r->type, BOOTP_OP_REQUEST));
        ImGui::TableNextColumn();
        char details[200] = "";
        if (r->requested_ip)
            snprintf(details + strlen(details), sizeof(details) - strlen(details), "wants %s ", ip_str(r->requested_ip));
        if (r->hostname[0])
            snprintf(details + strlen(details), sizeof(details) - strlen(details), "host \"%s\" ", r->hostname);
        if (r->vendor_class[0])
            snprintf(details + strlen(details), sizeof(details) - strlen(details), "class \"%s\"", r->vendor_class);
        ImGui::TextUnformatted(details);
        ImGui::TableNextColumn();
        if (ignored)
            ImGui::TextColored(COLOR_MUTED, "%s", bootp_action_text(r->action));
        else
            ImGui::Text("%s %s", bootp_action_text(r->action), r->ip ? ip_str(r->ip) : "");
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
        ImGui::SetScrollHereY(1.0f);
    ImGui::EndTable();
}

// Returns the index of an assignment whose Remove was clicked, or -1.
static int assignments_table(void)
{
    int remove = -1;

    if (g_comm.count == 0)
    {
        ImGui::TextColored(COLOR_MUTED, "None yet.");
        return -1;
    }
    if (!ImGui::BeginTable("assign_table", 4, TABLE_FLAGS))
        return -1;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("MAC");
    ImGui::TableSetupColumn("IP");
    ImGui::TableSetupColumn("State");
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 4.5f);
    ImGui::TableHeadersRow();

    for (int i = 0; i < g_comm.count; i++)
    {
        const CommissionItem *item = &g_comm.items[i];
        ImGui::PushID(i);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(mac_str(item->mac));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(ip_str(item->ip));
        row_context_menu("assignmenu", item->ip, item->mac);
        ImGui::TableNextColumn();
        if (item->state == COMMISSION_DISABLING && item->attempts > 0)
            ImGui::TextColored(state_color(item->state), "Disabling (attempt %d)", item->attempts);
        else if (item->state == COMMISSION_DISABLED)
            ImGui::TextColored(state_color(item->state), "Disabled (static)");
        else
            ImGui::TextColored(state_color(item->state), "%s", commission_state_text(item->state));
        if (item->detail[0])
            ImGui::SetItemTooltip("%s", item->detail);
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(!g_running);
        if (ImGui::SmallButton("Remove"))
            remove = i;
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndTable();
    return remove;
}

void bootp_tab(void)
{
    const NetAdapter *a = gui_nic();

    if (!g_running)
    {
        ImGui::BeginDisabled(!a);
        if (ImGui::Button("Start server"))
            start_server();
        ImGui::EndDisabled();
    }
    else if (ImGui::Button("Stop server"))
        bootp_stop();

    ImGui::SameLine();
    ImGui::BeginDisabled(g_running);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    ImGui::InputTextWithHint("Mask", a ? ip_str(a->mask) : "", g_mask, sizeof(g_mask), ImGuiInputTextFlags_CharsNoBlank);
    ImGui::SetItemTooltip("Subnet mask handed out. Empty = the adapter's mask.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    ImGui::InputText("Gateway", g_gateway, sizeof(g_gateway), ImGuiInputTextFlags_CharsNoBlank);
    ImGui::SetItemTooltip("Gateway handed out. 0.0.0.0 = none.");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Checkbox("Disable BOOTP/DHCP after assigning", &g_disable_after);
    help_marker("After a device takes its address, switch it to static over CIP so it keeps the address\n"
                "after a power cycle. Retries for 30 s while the device finishes starting up.");

    if (g_running)
    {
        ImGui::TextColored(COLOR_OK, "Running on %s:%d.", ip_str(g_nic_ip), BOOTP_SERVER_PORT);
        ImGui::SameLine();
        ImGui::TextColored(COLOR_MUTED, "Only MACs in Assignments get answers. Click a request to assign it an address.");
        if (g_request_count == 0 && commission_time_ms(&g_comm) > 30000)
            ImGui::TextColored(COLOR_WARN, "No requests yet. If a device is asking (e.g. its display says BOOTP), Windows Firewall may be\n"
                                           "blocking UDP 67 for this program. See the README for the firewall rule.");
    }
    else
    {
        ImGui::TextColored(COLOR_MUTED, "Start the server, then power the device on. Requests show up on the left.");
    }

    ImGui::BeginChild("requests", ImVec2(ImGui::GetContentRegionAvail().x * 0.58f, 0), ImGuiChildFlags_ResizeX);
    ImGui::SeparatorText("Requests");
    requests_table();
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("assignments", ImVec2(0, 0));
    ImGui::SeparatorText("Assignments");
    ImGui::BeginDisabled(!g_running);
    if (ImGui::Button("Add..."))
        open_assign(NULL);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Assign an address to a MAC before the device asks.");
    int remove = assignments_table();
    ImGui::EndChild();

    if (remove >= 0)
    {
        log_msg("BOOTP/DHCP: removed %s -> %s.", mac_str(g_comm.items[remove].mac), ip_str(g_comm.items[remove].ip));
        commission_remove(&g_comm, remove);
        memmove(&g_reported[remove], &g_reported[remove + 1], (BOOTP_MAX_ASSIGNMENTS - remove - 1) * sizeof(int));
    }

    assign_popup();
}
