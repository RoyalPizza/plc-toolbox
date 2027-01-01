#include "gui/network_view.hpp"

#include "gui/theme.hpp"
#include "net/raw_ethernet.hpp"

#include "imgui.h"

#include <cstdio>

constexpr float ADAPTER_WIDTH = 380.0f; // at 100%
constexpr uint32_t LINK_LOCAL = 0xA9FE0000;
constexpr uint32_t LINK_LOCAL_MASK = 0xFFFF0000;

static std::string adapter_text(const NetAdapter& adapter);
static bool has_no_address(const NetAdapter& adapter);
static std::string profinet_text(const NetDevice& device);
static void refresh_adapters(NetworkView& view);
static void draw_advice(const NetworkView& view);
static void draw_devices(const NetworkView& view);
static void cell(const std::string& text);

void network_view_init(NetworkView& view, HWND hwnd, UINT message)
{
    view.hwnd = hwnd;
    view.message = message;
    view.has_npcap = raw_ethernet_available(view.simulator ? RAW_SIMULATOR_GUID : "");
    refresh_adapters(view);
}

void network_view_shutdown(NetworkView& view)
{
    net_scan_shutdown(view.scan);
}

void network_view_update(NetworkView& view)
{
    view.running = net_scan_read(view.scan, view.devices, view.status);
}

void network_view_scan(NetworkView& view)
{
    if (view.running)
    {
        return;
    }
    refresh_adapters(view); // the cable or the address may have changed
    if (view.adapters.empty())
    {
        view.status = "This PC has no connected network port. Plug the cable in and try again.";
        return;
    }
    net_scan_start(view.scan, view.adapters[(size_t)view.selected], view.hwnd, view.message);
    network_view_update(view);
}

void network_view_stop(NetworkView& view)
{
    net_scan_stop(view.scan);
}

void network_view_draw(NetworkView& view, float dpi_scale)
{
    ImGui::Spacing();
    ImGui::Indent(ImGui::GetStyle().ItemSpacing.x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("This PC's port");
    ImGui::SameLine();
    ImGui::BeginDisabled(view.running);
    ImGui::SetNextItemWidth(ADAPTER_WIDTH * dpi_scale);
    std::string current = view.adapters.empty()
                              ? "None connected"
                              : adapter_text(view.adapters[(size_t)view.selected]);
    if (ImGui::BeginCombo("##adapter", current.c_str()))
    {
        if (ImGui::IsWindowAppearing())
        {
            refresh_adapters(view);
        }
        for (int i = 0; i < (int)view.adapters.size(); i++)
        {
            ImGui::PushID(i);
            if (ImGui::Selectable(adapter_text(view.adapters[(size_t)i]).c_str(),
                                  i == view.selected))
            {
                view.selected = i;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    draw_advice(view);
    if (!view.status.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text,
                              view.running ? theme_colors().ok : theme_colors().hint);
        ImGui::TextWrapped("%s", view.status.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Unindent(ImGui::GetStyle().ItemSpacing.x);
    draw_devices(view);
}

std::string network_view_text(const NetworkView& view)
{
    if (view.devices.empty())
    {
        return "";
    }
    std::string text = "\r\n--- Network ---\r\n";
    for (const NetDevice& device : view.devices)
    {
        text += device.ip != 0 ? frame_ip_text(device.ip) : std::string("no IP");
        text += "  " + (device.has_mac ? frame_mac_text(device.mac) : std::string("MAC unknown"));
        text += "  " + net_scan_guess(device);
        text += "  " + device.profinet.station_name + "  " + profinet_text(device);
        text += "  " + net_scan_ports_text(device) + "\r\n";
    }
    return text;
}

static std::string adapter_text(const NetAdapter& adapter)
{
    return adapter.name + "  " + (adapter.ip != 0 ? frame_ip_text(adapter.ip) : "no address");
}

static bool has_no_address(const NetAdapter& adapter)
{
    return adapter.ip == 0 || (adapter.ip & LINK_LOCAL_MASK) == LINK_LOCAL;
}

static std::string profinet_text(const NetDevice& device)
{
    if (!device.is_profinet)
    {
        return "";
    }
    const DcpDevice& profinet = device.profinet;
    std::string text = profinet.ip_conflict ? "IP CONFLICT" : ""; // first: the column may cut it
    text += text.empty() || profinet.type.empty() ? "" : ", ";
    text += profinet.type;
    std::string role = frame_dcp_role_text(profinet.role);
    text += text.empty() || role.empty() ? role : ", " + role;
    if (profinet.has_device_id)
    {
        char id[48];
        snprintf(id, sizeof(id), "%svendor %04X device %04X", text.empty() ? "" : ", ",
                 profinet.vendor_id, profinet.device_id);
        text += id;
    }
    std::string switches = net_scan_switch_setting(profinet.station_name);
    text += switches.empty() ? "" : ", switches " + switches;
    return text;
}

static void refresh_adapters(NetworkView& view)
{
    std::string guid = view.adapters.empty() ? "" : view.adapters[(size_t)view.selected].guid;
    if (view.simulator)
    {
        view.adapters.assign(1, net_scan_simulator_adapter());
    }
    else
    {
        net_scan_list_adapters(view.adapters);
    }
    view.selected = 0;
    for (size_t i = 0; i < view.adapters.size(); i++)
    {
        if (view.adapters[i].guid == guid)
        {
            view.selected = (int)i;
        }
    }
}

static void draw_advice(const NetworkView& view)
{
    if (!view.has_npcap)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().warning);
        ImGui::TextWrapped(
            "Npcap isn't installed, so PROFINET devices can't be found, and the PLC "
            "only if this PC is on its subnet. Get it from npcap.com (Wireshark "
            "installs it too), then restart this program.");
        ImGui::PopStyleColor();
        if (!view.adapters.empty() && has_no_address(view.adapters[(size_t)view.selected]))
        {
            ImGui::TextWrapped("This port has no real address. For a PLC at its factory address "
                               "(192.168.0.10), set this PC to 192.168.0.50, mask 255.255.255.0.");
        }
    }
    if (view.devices.empty() && !view.running)
    {
        ImGui::TextWrapped(
            "Plug into ETH1 or ETH2 on the PM5630 to find the CPU, or into the CM589 "
            "to find the PROFINET module. A CM589 with no IP is normal: its "
            "PROFINET controller gives it one.");
    }
}

static void draw_devices(const NetworkView& view)
{
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                      ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX |
                                      ImGuiTableFlags_ScrollY;
    if (!ImGui::BeginTable("devices", 6, FLAGS))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Probably", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("IP address", ImGuiTableColumnFlags_WidthStretch, 1.2f);
    ImGui::TableSetupColumn("PROFINET name", ImGuiTableColumnFlags_WidthStretch, 1.6f);
    ImGui::TableSetupColumn("PROFINET details", ImGuiTableColumnFlags_WidthStretch, 2.6f);
    ImGui::TableSetupColumn("Open ports", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("MAC", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableHeadersRow();
    for (const NetDevice& device : view.devices)
    {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().ok);
        ImGui::TextUnformatted(net_scan_guess(device).c_str());
        ImGui::PopStyleColor();
        cell(device.ip != 0 ? frame_ip_text(device.ip) : "none");
        cell(device.profinet.station_name);
        cell(profinet_text(device));
        cell(net_scan_ports_text(device));
        cell(device.has_mac ? frame_mac_text(device.mac) : "");
    }
    ImGui::EndTable();
}

static void cell(const std::string& text)
{
    ImGui::TableNextColumn();
    float room = ImGui::GetContentRegionAvail().x;
    ImGui::TextUnformatted(text.c_str());
    if (ImGui::CalcTextSize(text.c_str()).x > room)
    {
        ImGui::SetItemTooltip("%s", text.c_str());
    }
}
