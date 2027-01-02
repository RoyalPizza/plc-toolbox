#include "gui/device_view.hpp"

#include "file.hpp"
#include "gui/text_table.hpp"
#include "gui/theme.hpp"
#include "log.hpp"
#include "sim/sim_network.hpp"

#include "imgui.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

constexpr const char* FRAME_LOG_NAME = "profinet-tool-frames.txt";
constexpr const char* PRIVATE_NOTE = "PRIVATE: every PROFINET frame sent and received, with the "
                                     "names and addresses of a site. Never "
                                     "put this file in a public place.\n";
constexpr long FRAME_LOG_MAX = 20 * 1024 * 1024;
constexpr ULONGLONG BLINK_EVERY_MS = 3500; // one blink lasts about three seconds
constexpr float PROBLEM_COLUMN = 30.0f;    // at 100%
constexpr float DETAILS_LABEL = 84.0f;
constexpr float DIALOG_WIDTH = 620.0f;
constexpr float IP_FIELD_WIDTH = 180.0f;
constexpr float MAX_TOOLTIP_WIDTH = 700.0f;

enum Column
{
    COLUMN_PROBLEM,
    COLUMN_NAME,
    COLUMN_IP,
    COLUMN_MASK,
    COLUMN_GATEWAY,
    COLUMN_MAC,
    COLUMN_MAKER,
    COLUMN_TYPE,
    COLUMN_ROLE,
    COLUMN_IDS,
    COLUMN_COUNT,
};

static FILE* frame_file;

static void open_frame_log(DeviceView& view);
static void log_frame(bool sending, const uint8_t* frame, int len);
static void refresh_adapters(DeviceView& view);
static std::string adapter_text(const RawAdapter& adapter);
static bool open_adapter(DeviceView& view);
static void begin_later(DeviceView& view);
static void sort_rows(DeviceView& view);
static bool passes_filter(const PnDevice& device, const char* filter);
static std::string column_text(const PnDevice& device, int column);
static void draw_table(DeviceView& view, float height, float dpi_scale);
static void draw_row(DeviceView& view, size_t index, float dpi_scale);
static void draw_row_menu(DeviceView& view, const PnDevice& device);
static void draw_details(const DeviceView& view, float dpi_scale);
static void draw_detail(const char* label, const std::string& text, float dpi_scale);
static void draw_devices_page(DeviceView& view, float dpi_scale);
static void draw_expected_page(DeviceView& view, float dpi_scale);
static void draw_read_page(DeviceView& view, float dpi_scale);
static TextTable port_table(const DeviceView& view);
static TextTable cable_table(const DeviceView& view);
static TextTable serial_table(const DeviceView& view);
static std::string details_text(const PnDevice& device);
static TextTable expected_table(const DeviceView& view);
static TextTable device_table(const DeviceView& view);
static void draw_dialogs(DeviceView& view, float dpi_scale);
static void draw_name_dialog(DeviceView& view, const PnDevice& device, float dpi_scale);
static void draw_ip_dialog(DeviceView& view, const PnDevice& device, float dpi_scale);
static bool draw_ip_field(const char* label, const char* id, char* text, size_t size,
                          float dpi_scale);
static void draw_dialog_head(DeviceView& view, const PnDevice& device, bool changing,
                             float dpi_scale);
static bool draw_dialog_end(DeviceView& view, const char* button, bool possible);
static bool is_changing(const DeviceView& view);
static bool is_done(const DeviceView& view);
static void draw_change(const DeviceView& view);
static void draw_hint(const DeviceView& view);
static void colored_text(ImU32 color, const std::string& text);
static const PnDevice* selected_device(const DeviceView& view);
static PnLevel worst_level(const std::vector<PnProblem>& problems);
static ImU32 level_color(PnLevel level);
static std::string maker_text(const DcpDevice& dcp);
static std::string name_text(const DcpDevice& dcp);
static std::string lower(std::string text);

// ---------------------------------------------------------------------------
//  The network.
// ---------------------------------------------------------------------------

void device_view_init(DeviceView& view)
{
    view.has_npcap = raw_ethernet_available(view.simulator ? RAW_SIMULATOR_GUID : "");
    refresh_adapters(view);
    open_frame_log(view);
}

void device_view_shutdown(DeviceView& view)
{
    profinet_close(view.pn);
    view.pn = nullptr;
    if (frame_file != nullptr)
    {
        fclose(frame_file);
        frame_file = nullptr;
    }
}

// Beside the program, so that it is found on a USB stick too; else where its settings go.
static void open_frame_log(DeviceView& view)
{
    for (const std::string& folder : { file_executable_folder(), file_app_data_folder() })
    {
        std::string path = folder + FRAME_LOG_NAME;
        uint64_t write_time = 0;
        uint64_t size = 0;
        bool full = file_stamp(path, write_time, size) && size > (uint64_t)FRAME_LOG_MAX;
        frame_file = file_open(path, full ? L"wb" : L"ab");
        if (frame_file != nullptr)
        {
            view.frame_log = path;
            break;
        }
    }
    if (frame_file == nullptr)
    {
        log_error("can't write a log of the frames");
        return;
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    fputs(PRIVATE_NOTE, frame_file);
    fprintf(frame_file, "started %04d-%02d-%02d %02d:%02d:%02d\n", now.wYear, now.wMonth, now.wDay,
            now.wHour, now.wMinute, now.wSecond);
    fflush(frame_file);
}

static void log_frame(bool sending, const uint8_t* frame, int len)
{
    if (frame_file == nullptr || ftell(frame_file) > FRAME_LOG_MAX)
    {
        return;
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    fprintf(frame_file, "%02d:%02d:%02d.%03d %s %4d ", now.wHour, now.wMinute, now.wSecond,
            now.wMilliseconds, sending ? "sent" : "got ", len);
    for (int i = 0; i < len; i++)
    {
        fprintf(frame_file, "%02X", frame[i]);
    }
    fputc('\n', frame_file);
    fflush(frame_file);
}

static void refresh_adapters(DeviceView& view)
{
    std::string guid =
        view.adapters.empty() ? "" : view.adapters[(size_t)view.selected_adapter].guid;
    if (view.simulator)
    {
        view.adapters.assign(1, sim_network_adapter());
    }
    else
    {
        raw_ethernet_list_adapters(view.adapters);
    }
    view.selected_adapter = 0;
    for (size_t i = 0; i < view.adapters.size(); i++)
    {
        if (view.adapters[i].guid == guid)
        {
            view.selected_adapter = (int)i;
        }
    }
}

static std::string adapter_text(const RawAdapter& adapter)
{
    return adapter.name + "   " + (adapter.ip != 0 ? frame_ip_text(adapter.ip) : "no address");
}

// Another adapter is another network: its devices begin anew.
static bool open_adapter(DeviceView& view)
{
    refresh_adapters(view); // its address may be another one by now
    if (view.adapters.empty())
    {
        view.status = "No network port is connected. Plug the cable in.";
        view.status_is_bad = true;
        return false;
    }
    const RawAdapter& adapter = view.adapters[(size_t)view.selected_adapter];
    const RawAdapter& open = view.open_adapter;
    bool same = open.guid == adapter.guid && open.ip == adapter.ip && open.mask == adapter.mask;
    if (view.pn != nullptr && same && !profinet_send_failed(view.pn))
    {
        return true;
    }
    profinet_close(view.pn);
    view.has_selected = false;
    view.blinking = false;
    std::string error;
    view.pn = profinet_open(adapter, error);
    view.open_adapter = adapter;
    if (view.pn == nullptr)
    {
        view.status = "Can't use " + adapter.name + ": " + error + ".";
        view.status_is_bad = true;
        log_error("%s", view.status.c_str());
        return false;
    }
    profinet_set_trace(view.pn, log_frame);
    log_info("using %s", adapter.name.c_str());
    return true;
}

void device_view_search(DeviceView& view)
{
    if (!open_adapter(view) || profinet_changing(view.pn))
    {
        return;
    }
    profinet_find(view.pn);
    view.was_finding = true;
    view.status = "Searching...";
    view.status_is_bad = false;
}

bool device_view_searching(const DeviceView& view)
{
    return view.pn != nullptr && profinet_finding(view.pn);
}

bool device_view_tick(DeviceView& view)
{
    if (view.pn == nullptr)
    {
        return false;
    }
    profinet_tick(view.pn);
    bool finding = profinet_finding(view.pn);
    if (view.was_finding && !finding)
    {
        int count = 0;
        for (const PnDevice& device : profinet_devices(view.pn))
        {
            count += device.answered ? 1 : 0;
        }
        view.status = count == 0   ? "Nobody answered. Is it the right port, and is the cable in?"
                      : count == 1 ? "1 device answered."
                                   : std::to_string(count) + " devices answered.";
        view.status_is_bad = count == 0;
        if (profinet_send_failed(view.pn))
        {
            view.status = "This port can't send. Is its cable in?";
            view.status_is_bad = true;
        }
        log_info("search: %d devices", count);
        begin_later(view);
    }
    view.was_finding = finding;

    ULONGLONG now = GetTickCount64();
    if (view.blinking && !profinet_changing(view.pn) && now >= view.next_blink)
    {
        const PnChange& last = profinet_change(view.pn);
        std::string error;
        bool refused = view.next_blink != 0 && last.kind == PnChangeKind::BLINK &&
                       last.state == PnChangeState::FAILED;
        if (refused || !profinet_blink(view.pn, view.selected, error))
        {
            view.blinking = false;
            view.status = "Blink: " + (refused ? last.text : error);
            view.status_is_bad = true;
        }
        view.next_blink = now + BLINK_EVERY_MS;
    }
    return finding || profinet_changing(view.pn) || view.blinking ||
           profinet_details_left(view.pn) > 0;
}

// What the command line asked for.
static void begin_later(DeviceView& view)
{
    for (const PnDevice& device : profinet_devices(view.pn))
    {
        bool wanted = view.select_later == "-" ? device.dcp.station_name.empty()
                                               : device.dcp.station_name == view.select_later;
        if (!view.select_later.empty() && wanted)
        {
            view.selected = device.dcp.mac;
            view.has_selected = true;
        }
    }
    if (!view.rename_later.empty() && view.has_selected)
    {
        device_view_rename(view);
        snprintf(view.new_name, sizeof(view.new_name), "%s", view.rename_later.c_str());
        if (view.set_later && view.simulator) // never on a real network without a person
        {
            view.sure = true;
            view.was_set =
                profinet_set_name(view.pn, view.selected, view.new_name, view.dialog_error);
        }
    }
    size_t comma = view.ip_later.find(',');
    size_t second = view.ip_later.find(',', comma + 1);
    if (second != std::string::npos && view.has_selected)
    {
        device_view_assign_ip(view);
        snprintf(view.new_ip, sizeof(view.new_ip), "%s", view.ip_later.substr(0, comma).c_str());
        snprintf(view.new_mask, sizeof(view.new_mask), "%s",
                 view.ip_later.substr(comma + 1, second - comma - 1).c_str());
        snprintf(view.new_gateway, sizeof(view.new_gateway), "%s",
                 view.ip_later.substr(second + 1).c_str());
    }
    view.select_later.clear();
    view.rename_later.clear();
    view.ip_later.clear();
}

bool device_view_has_selected(const DeviceView& view)
{
    return selected_device(view) != nullptr;
}

void device_view_rename(DeviceView& view)
{
    const PnDevice* device = selected_device(view);
    if (device == nullptr || profinet_changing(view.pn))
    {
        return;
    }
    snprintf(view.new_name, sizeof(view.new_name), "%s", device->dcp.station_name.c_str());
    view.dialog = PnChangeKind::NAME;
    view.sure = false;
    view.was_set = false;
    view.dialog_error.clear();
    view.open_dialog = true;
}

void device_view_assign_ip(DeviceView& view)
{
    const PnDevice* device = selected_device(view);
    if (device == nullptr || profinet_changing(view.pn))
    {
        return;
    }
    // Without one: this PC's subnet is the likely one.
    const DcpDevice& dcp = device->dcp;
    const RawAdapter& adapter = view.open_adapter;
    bool has_ip = dcp.ip != 0;
    std::string subnet = frame_ip_text(adapter.ip);
    subnet = adapter.ip != 0 ? subnet.substr(0, subnet.rfind('.') + 1) : "";
    snprintf(view.new_ip, sizeof(view.new_ip), "%s",
             (has_ip ? frame_ip_text(dcp.ip) : subnet).c_str());
    uint32_t mask = has_ip ? dcp.mask : adapter.mask != 0 ? adapter.mask : 0xFFFFFF00;
    snprintf(view.new_mask, sizeof(view.new_mask), "%s", frame_ip_text(mask).c_str());
    snprintf(view.new_gateway, sizeof(view.new_gateway), "%s",
             frame_ip_text(has_ip ? dcp.gateway : 0).c_str());
    view.for_good = false;
    view.dialog = PnChangeKind::IP;
    view.sure = false;
    view.was_set = false;
    view.dialog_error.clear();
    view.open_dialog = true;
}

void device_view_load_expected(DeviceView& view, const std::string& path)
{
    std::string text;
    std::vector<PnExpected> list;
    view.expected_error.clear();
    if (!file_read_all(path, text))
    {
        view.expected_error = "Can't read " + path + ".";
    }
    else if (!pn_expected_parse(text, list, view.expected_error))
    {
        view.expected_error = "Not loaded: " + view.expected_error;
    }
    else
    {
        view.expected = list;
        view.expected_file = path.substr(path.find_last_of("\\/") + 1);
    }
    view.page = DevicePage::EXPECTED;
    view.select_page = true;
}

void device_view_blink(DeviceView& view)
{
    view.blinking = !view.blinking && device_view_has_selected(view);
    view.was_set = false; // what the last name became is no longer shown
    view.next_blink = 0;
    if (view.blinking)
    {
        view.status =
            "Blinking " + name_text(selected_device(view)->dcp) + ". Look for its light.";
        view.status_is_bad = false;
    }
    else
    {
        view.status.clear();
    }
}

// ---------------------------------------------------------------------------
//  The table.
// ---------------------------------------------------------------------------

void device_view_draw_adapter(DeviceView& view, float width)
{
    ImGui::BeginDisabled(view.pn != nullptr &&
                         (profinet_finding(view.pn) || profinet_changing(view.pn)));
    ImGui::SetNextItemWidth(width);
    std::string current = view.adapters.empty()
                              ? "No port connected"
                              : adapter_text(view.adapters[(size_t)view.selected_adapter]);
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
                                  i == view.selected_adapter))
            {
                view.selected_adapter = i;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("This PC's network port");
    ImGui::EndDisabled();
}

void device_view_draw(DeviceView& view, float dpi_scale)
{
    if (!view.has_npcap)
    {
        ImGui::Indent(ImGui::GetStyle().ItemSpacing.x);
        ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().warning);
        ImGui::TextWrapped(
            "Npcap isn't installed. PROFINET devices can't be found without it: Windows "
            "can't send such frames itself. Get it from npcap.com, then restart this "
            "program.");
        ImGui::PopStyleColor();
        ImGui::Unindent(ImGui::GetStyle().ItemSpacing.x);
    }
    if (ImGui::BeginTabBar("pages"))
    {
        const struct
        {
            DevicePage page;
            const char* name;
            void (*draw)(DeviceView& view, float dpi_scale);
        } PAGES[] = {
            { DevicePage::DEVICES, "Devices", draw_devices_page },
            { DevicePage::EXPECTED, "Expected", draw_expected_page },
            { DevicePage::PORTS, "Ports", draw_read_page },
            { DevicePage::CABLES, "Cables", draw_read_page },
            { DevicePage::SERIALS, "Serial Numbers", draw_read_page },
        };
        bool select = view.select_page;
        DevicePage wanted = view.page;
        view.select_page = false;
        for (const auto& page : PAGES)
        {
            ImGuiTabItemFlags flags = select && wanted == page.page ? ImGuiTabItemFlags_SetSelected
                                                                    : ImGuiTabItemFlags_None;
            if (ImGui::BeginTabItem(page.name, nullptr, flags))
            {
                view.page = select ? wanted : page.page;
                page.draw(view, dpi_scale);
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
    draw_dialogs(view, dpi_scale);
}

static void draw_devices_page(DeviceView& view, float dpi_scale)
{
    bool empty = view.pn == nullptr || profinet_devices(view.pn).empty();
    if (empty)
    {
        draw_hint(view);
    }
    else
    {
        float line = ImGui::GetTextLineHeightWithSpacing();
        float details = view.has_selected ? line * 9.5f : 0.0f;
        draw_table(view, ImGui::GetContentRegionAvail().y - details, dpi_scale);
        if (view.has_selected)
        {
            draw_details(view, dpi_scale);
        }
    }
}

static void draw_expected_page(DeviceView& view, float dpi_scale)
{
    ImGui::Indent(ImGui::GetStyle().ItemSpacing.x);
    view.want_list = ImGui::Button("Load List...");
    if (!view.expected_error.empty())
    {
        colored_text(theme_colors().fault, view.expected_error);
    }
    if (view.expected.empty())
    {
        ImGui::TextWrapped(
            "Load a list of the devices that should be here. A "
            "text or CSV file, one device to a line: its name, and if you like a comma "
            "and its type.");
        ImGui::Unindent(ImGui::GetStyle().ItemSpacing.x);
        return;
    }
    TextTable table = expected_table(view);
    int wrong = 0; // missing ones and the like
    int more = 0;
    for (const TextRow& row : table.rows)
    {
        wrong += row.color == theme_colors().fault ? 1 : 0;
        more += row.color == theme_colors().warning ? 1 : 0;
    }
    bool searched = view.pn != nullptr;
    std::string text =
        view.expected_file + ", " + std::to_string(view.expected.size()) + " devices. ";
    text += !searched                 ? std::string("Press Search to compare it with the network.")
            : wrong == 0 && more == 0 ? std::string("All there, and nothing else.")
                                      : std::to_string(wrong) + " missing or wrong, " +
                                            std::to_string(more) + " not on the list.";
    colored_text(!searched   ? theme_colors().hint
                 : wrong > 0 ? theme_colors().fault
                 : more > 0  ? theme_colors().warning
                             : theme_colors().ok,
                 text);
    ImGui::Unindent(ImGui::GetStyle().ItemSpacing.x);
    text_table_draw("expected", table, view.filter, dpi_scale);
}

// Ports, cables and serial numbers come from the devices themselves, one question after the other.
static void draw_read_page(DeviceView& view, float dpi_scale)
{
    bool found = view.pn != nullptr && !profinet_devices(view.pn).empty();
    int left = view.pn != nullptr ? profinet_details_left(view.pn) : 0;
    ImGui::Indent(ImGui::GetStyle().ItemSpacing.x);
    ImGui::BeginDisabled(!found || left > 0);
    if (ImGui::Button("Read All"))
    {
        for (const PnDevice& device : profinet_devices(view.pn))
        {
            if (device.answered)
            {
                profinet_read_details(view.pn, device.dcp.mac);
            }
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!device_view_has_selected(view));
    if (ImGui::Button("Read Selected"))
    {
        profinet_read_details(view.pn, view.selected);
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(left == 0);
    if (ImGui::Button("Stop"))
    {
        profinet_stop_details(view.pn);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (left > 0)
    {
        ImGui::Text("Reading, %d to go.", left);
    }
    else
    {
        ImGui::TextDisabled(
            "%s", found ? "Asks each device at its IP address. Only reads. This PC must be in "
                          "the same subnet."
                        : "Press Search first.");
    }
    ImGui::Unindent(ImGui::GetStyle().ItemSpacing.x);
    TextTable table = view.page == DevicePage::PORTS    ? port_table(view)
                      : view.page == DevicePage::CABLES ? cable_table(view)
                                                        : serial_table(view);
    if (!table.rows.empty())
    {
        text_table_draw(view.page == DevicePage::PORTS    ? "ports"
                        : view.page == DevicePage::CABLES ? "cables"
                                                          : "serials",
                        table, view.filter, dpi_scale);
    }
}

// Why there is nothing to show of a device, or "".
static std::string details_text(const PnDevice& device)
{
    switch (device.details.state)
    {
        case PnDetailsState::NONE:
            return "";
        case PnDetailsState::READING:
            return "reading...";
        default:
            return device.details.error;
    }
}

static TextTable port_table(const DeviceView& view)
{
    TextTable table;
    table.headers = { "Device",  "Port",     "Link",          "Ethernet",
                      "Goes to", "Its port", "Errors in/out", "Discarded in/out",
                      "Remark" };
    table.widths = { 1.5f, 0.8f, 0.5f, 1.5f, 1.4f, 0.8f, 1.0f, 1.2f, 3.2f };
    if (view.pn == nullptr)
    {
        return table;
    }
    const ThemeColors& colors = theme_colors();
    const std::vector<PnDevice>& devices = profinet_devices(view.pn);
    std::vector<PnCable> cables = pn_cables(devices);
    for (const PnDevice& device : devices)
    {
        const PnDetails& details = device.details;
        std::string name = name_text(device.dcp);
        std::string text = details_text(device);
        if (details.ports.empty() && details.state != PnDetailsState::NONE)
        {
            bool failed = details.state != PnDetailsState::READING;
            text = failed && text.empty() ? "it doesn't say anything about its ports" : text;
            table.rows.push_back({ { name, "", "", "", "", "", "", "", text },
                                   !device.details.error.empty() ? colors.fault : 0 });
            continue;
        }
        for (const PnPort& port : details.ports)
        {
            std::string remark = text;
            std::string port_name = port.name.substr(0, port.name.find('.'));
            for (const PnCable& cable : cables)
            {
                if (cable.from == name && cable.from_port == port_name && !cable.problem.empty())
                {
                    remark += (remark.empty() ? "" : "; ") + cable.problem;
                }
            }
            std::string ethernet = pn_mau_text(port.mau);
            bool up = port.link == 1;
            if (up && ethernet.find("half") != std::string::npos)
            {
                remark += std::string(remark.empty() ? "" : "; ") + "PROFINET needs full duplex";
            }
            bool errors = port.in_errors != 0 || port.out_errors != 0;
            std::string to;
            std::string to_port;
            for (const PnPeer& peer : port.peers)
            {
                size_t dot = peer.port.find('.');
                to += (to.empty() ? "" : ", ") +
                      (dot != std::string::npos ? peer.port.substr(dot + 1) : peer.station);
                to_port += (to_port.empty() ? "" : ", ") + peer.port.substr(0, dot);
            }
            std::string number = port_name.empty() ? std::to_string(port.number) : port_name;
            table.rows.push_back(
                { { name, number, pn_link_text(port.link), up ? ethernet : "", to, to_port,
                    port.has_counters
                        ? std::to_string(port.in_errors) + " / " + std::to_string(port.out_errors)
                        : "",
                    port.has_counters ? std::to_string(port.in_discards) + " / " +
                                            std::to_string(port.out_discards)
                                      : "",
                    remark },
                  !remark.empty() ? colors.fault
                  : errors        ? colors.warning
                                  : 0 });
        }
    }
    return table;
}

static TextTable cable_table(const DeviceView& view)
{
    TextTable table;
    table.headers = { "From", "Port", "To", "Port", "Remark" };
    table.widths = { 2.0f, 0.8f, 2.0f, 0.8f, 3.0f };
    if (view.pn == nullptr)
    {
        return table;
    }
    const ThemeColors& colors = theme_colors();
    for (const PnCable& cable : pn_cables(profinet_devices(view.pn)))
    {
        bool wrong = !cable.problem.empty();
        std::string remark = wrong        ? cable.problem
                             : cable.both ? "both ends say so"
                                          : "only this end was asked";
        table.rows.push_back({ { cable.from, cable.from_port, cable.to, cable.to_port, remark },
                               wrong        ? colors.fault
                               : cable.both ? colors.ok
                                            : 0 });
    }
    return table;
}

static TextTable serial_table(const DeviceView& view)
{
    TextTable table;
    table.headers = { "Device",   "Order number", "Serial number", "Hardware", "Software",
                      "Function", "Location",     "Description",   "Remark" };
    table.widths = { 1.5f, 1.5f, 1.3f, 0.8f, 0.8f, 1.4f, 1.1f, 1.1f, 3.0f };
    if (view.pn == nullptr)
    {
        return table;
    }
    for (const PnDevice& device : profinet_devices(view.pn))
    {
        const PnDetails& details = device.details;
        if (details.state == PnDetailsState::NONE)
        {
            continue;
        }
        bool known = details.has_identity;
        std::string text = details_text(device);
        text = text.empty() && !known ? "it doesn't say" : text;
        table.rows.push_back({ { name_text(device.dcp), details.order_id, details.serial,
                                 known ? std::to_string(details.hardware) : "", details.software,
                                 details.function, details.location, details.description, text },
                               !details.error.empty() ? theme_colors().fault : 0 });
    }
    return table;
}

static TextTable expected_table(const DeviceView& view)
{
    TextTable table;
    table.headers = { "Found", "Name", "Expected type", "Type", "MAC" };
    table.widths = { 1.2f, 2.6f, 1.6f, 1.6f, 1.6f };
    const ThemeColors& colors = theme_colors();
    std::vector<PnDevice> none;
    for (const PnExpectedRow& row :
         pn_expected_compare(view.expected, view.pn != nullptr ? profinet_devices(view.pn) : none))
    {
        const char* text = "";
        ImU32 color = colors.ok;
        switch (row.match)
        {
            case PnMatch::FOUND:
                text = "yes";
                break;
            case PnMatch::MISSING:
                text = "MISSING";
                color = colors.fault;
                break;
            case PnMatch::OTHER_TYPE:
                text = "another type";
                color = colors.fault;
                break;
            case PnMatch::TWICE:
                text = "more than once";
                color = colors.fault;
                break;
            case PnMatch::NOT_LISTED:
                text = "not on the list";
                color = colors.warning;
                break;
        }
        bool there = row.mac != MacAddress{};
        table.rows.push_back(
            { { text, row.name.empty() ? "(no name)" : row.name, row.expected_type, row.found_type,
                there ? frame_mac_text(row.mac) : "" },
              color });
    }
    return table;
}

static void draw_hint(const DeviceView& view)
{
    const char* hint =
        device_view_searching(view)
            ? "Searching..."
            : "Plug this PC into the PROFINET network, choose its port above, and press "
              "Search.";
    ImVec2 min = ImGui::GetCursorScreenPos();
    ImVec2 room = ImGui::GetContentRegionAvail();
    ImVec2 max(min.x + room.x, min.y + room.y);
    ImVec2 size = ImGui::CalcTextSize(hint);
    ImGui::GetWindowDrawList()->AddRectFilled(min, max, theme_colors().viewer);
    ImGui::GetWindowDrawList()->AddText(
        ImVec2((min.x + max.x - size.x) / 2.0f, (min.y + max.y - size.y) / 2.0f),
        theme_colors().hint, hint);
}

static void draw_table(DeviceView& view, float height, float dpi_scale)
{
    constexpr ImGuiTableFlags FLAGS =
        ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable |
        ImGuiTableFlags_Reorderable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX |
        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable | ImGuiTableFlags_NoSavedSettings;
    if (!ImGui::BeginTable("devices", COLUMN_COUNT, FLAGS, ImVec2(0.0f, height)))
    {
        return;
    }
    constexpr ImGuiTableColumnFlags HIDDEN =
        ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultHide;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("!", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize,
                            PROBLEM_COLUMN * dpi_scale);
    ImGui::TableSetupColumn(
        "Name", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultSort, 2.6f);
    ImGui::TableSetupColumn("IP", ImGuiTableColumnFlags_WidthStretch, 1.3f);
    ImGui::TableSetupColumn("Mask", HIDDEN, 1.3f);
    ImGui::TableSetupColumn("Gateway", HIDDEN, 1.3f);
    ImGui::TableSetupColumn("MAC", ImGuiTableColumnFlags_WidthStretch, 1.6f);
    ImGui::TableSetupColumn("Maker", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 1.6f);
    ImGui::TableSetupColumn("Role", ImGuiTableColumnFlags_WidthStretch, 1.1f);
    ImGui::TableSetupColumn("IDs", HIDDEN, 1.0f);
    ImGui::TableHeadersRow();
    ImGuiTableSortSpecs* sort = ImGui::TableGetSortSpecs();
    if (sort != nullptr && sort->SpecsCount > 0)
    {
        view.sort_column = sort->Specs[0].ColumnIndex;
        view.sort_down = sort->Specs[0].SortDirection == ImGuiSortDirection_Descending;
    }
    sort_rows(view);
    ImGuiListClipper clipper;
    clipper.Begin((int)view.rows.size());
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
        {
            draw_row(view, view.rows[(size_t)i], dpi_scale);
        }
    }
    ImGui::EndTable();
}

static void sort_rows(DeviceView& view)
{
    const std::vector<PnDevice>& devices = profinet_devices(view.pn);
    const RawAdapter& adapter = view.open_adapter;
    view.rows.clear();
    std::vector<std::string> keys(devices.size());
    for (size_t i = 0; i < devices.size(); i++)
    {
        if (!passes_filter(devices[i], view.filter))
        {
            continue;
        }
        view.rows.push_back(i);
        const DcpDevice& dcp = devices[i].dcp;
        char number[16];
        uint32_t value = view.sort_column == COLUMN_IP        ? dcp.ip
                         : view.sort_column == COLUMN_MASK    ? dcp.mask
                         : view.sort_column == COLUMN_GATEWAY ? dcp.gateway
                                                              : 0;
        value = view.sort_column == COLUMN_PROBLEM
                    ? (uint32_t)worst_level(pn_problems(devices, i, adapter))
                    : value;
        snprintf(number, sizeof(number), "%010u", value);
        keys[i] = number + lower(column_text(devices[i], view.sort_column));
    }
    bool down = view.sort_down;
    std::stable_sort(view.rows.begin(), view.rows.end(), [&](size_t a, size_t b)
                     { return down ? keys[b] < keys[a] : keys[a] < keys[b]; });
}

static bool passes_filter(const PnDevice& device, const char* filter)
{
    std::string text;
    for (int column = COLUMN_NAME; column < COLUMN_COUNT; column++)
    {
        text += column_text(device, column) + " ";
    }
    return lower(text).find(lower(filter)) != std::string::npos;
}

static std::string column_text(const PnDevice& device, int column)
{
    const DcpDevice& dcp = device.dcp;
    switch (column)
    {
        case COLUMN_NAME:
            return dcp.station_name;
        case COLUMN_IP:
            return dcp.ip != 0 ? frame_ip_text(dcp.ip) : "";
        case COLUMN_MASK:
            return dcp.ip != 0 ? frame_ip_text(dcp.mask) : "";
        case COLUMN_GATEWAY:
            return dcp.gateway != 0 ? frame_ip_text(dcp.gateway) : "";
        case COLUMN_MAC:
            return frame_mac_text(dcp.mac);
        case COLUMN_MAKER:
            return maker_text(dcp);
        case COLUMN_TYPE:
            return dcp.type;
        case COLUMN_ROLE:
            return frame_dcp_role_text(dcp.role);
        case COLUMN_IDS:
        {
            char ids[16];
            snprintf(ids, sizeof(ids), "%04X/%04X", dcp.vendor_id, dcp.device_id);
            return dcp.has_device_id ? ids : "";
        }
        default:
            return "";
    }
}

static void draw_row(DeviceView& view, size_t index, float dpi_scale)
{
    const std::vector<PnDevice>& devices = profinet_devices(view.pn);
    const PnDevice& device = devices[index];
    std::vector<PnProblem> problems = pn_problems(devices, index, view.open_adapter);
    ImGui::PushID((int)index);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();

    bool selected = view.has_selected && view.selected == device.dcp.mac;
    bool may_select = !view.blinking && !profinet_changing(view.pn);
    if (ImGui::Selectable("##row", selected,
                          ImGuiSelectableFlags_SpanAllColumns |
                              ImGuiSelectableFlags_AllowDoubleClick) &&
        may_select)
    {
        view.selected = device.dcp.mac;
        view.has_selected = true;
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            device_view_rename(view);
        }
    }
    if (ImGui::BeginPopupContextItem("row menu"))
    {
        if (may_select)
        {
            view.selected = device.dcp.mac;
            view.has_selected = true;
        }
        draw_row_menu(view, device);
        ImGui::EndPopup();
    }
    PnLevel level = worst_level(problems);
    if (level != PnLevel::NOTE)
    {
        ImVec2 at = ImGui::GetItemRectMin();
        float radius = ImGui::GetTextLineHeight() * 0.28f;
        ImGui::GetWindowDrawList()->AddCircleFilled(
            ImVec2(at.x + PROBLEM_COLUMN * dpi_scale * 0.35f,
                   (at.y + ImGui::GetItemRectMax().y) / 2.0f),
            radius, level_color(level));
    }

    bool faded = !device.answered;
    for (int column = COLUMN_NAME; column < COLUMN_COUNT; column++)
    {
        if (!ImGui::TableNextColumn())
        {
            continue;
        }
        std::string text = column_text(device, column);
        bool no_name = column == COLUMN_NAME && text.empty();
        bool no_ip = column == COLUMN_IP && text.empty();
        text = no_name ? "(no name)" : no_ip ? "none" : text;
        float room = ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleColor(ImGuiCol_Text, no_name          ? theme_colors().fault
                                             : faded || no_ip ? theme_colors().text_disabled
                                                              : theme_colors().text);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
        if (ImGui::CalcTextSize(text.c_str()).x > room &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && ImGui::BeginTooltip())
        {
            ImGui::PushTextWrapPos(MAX_TOOLTIP_WIDTH * dpi_scale);
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
    ImGui::PopID();
}

static void draw_row_menu(DeviceView& view, const PnDevice& device)
{
    bool this_one = view.has_selected && view.selected == device.dcp.mac;
    if (ImGui::MenuItem("Assign Name...", "F2", false, this_one && !view.blinking))
    {
        device_view_rename(view);
    }
    if (ImGui::MenuItem("Assign IP...", nullptr, false, this_one && !view.blinking))
    {
        device_view_assign_ip(view);
    }
    bool can_read = this_one && device.dcp.ip != 0 && profinet_details_left(view.pn) == 0;
    if (ImGui::MenuItem("Read Its Ports", nullptr, false, can_read))
    {
        profinet_read_details(view.pn, device.dcp.mac);
        view.page = DevicePage::PORTS;
        view.select_page = true;
    }
    if (ImGui::MenuItem("Blink", nullptr, view.blinking && this_one, this_one))
    {
        device_view_blink(view);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Copy Name", nullptr, false, !device.dcp.station_name.empty()))
    {
        ImGui::SetClipboardText(device.dcp.station_name.c_str());
    }
    if (ImGui::MenuItem("Copy MAC"))
    {
        ImGui::SetClipboardText(frame_mac_text(device.dcp.mac).c_str());
    }
    if (ImGui::MenuItem("Copy IP", nullptr, false, device.dcp.ip != 0))
    {
        ImGui::SetClipboardText(frame_ip_text(device.dcp.ip).c_str());
    }
}

// ---------------------------------------------------------------------------
//  The selected one.
// ---------------------------------------------------------------------------

static void draw_details(const DeviceView& view, float dpi_scale)
{
    const std::vector<PnDevice>& devices = profinet_devices(view.pn);
    const PnDevice* device = selected_device(view);
    if (device == nullptr)
    {
        return;
    }
    const DcpDevice& dcp = device->dcp;
    size_t index = (size_t)(device - devices.data());
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImGui::GetStyle().WindowPadding);
    ImGui::BeginChild("details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    float half = ImGui::GetContentRegionAvail().x * 0.55f;
    ImGui::BeginChild("facts", ImVec2(half, 0.0f));
    draw_detail("Name", dcp.station_name.empty() ? "none" : dcp.station_name, dpi_scale);
    std::string address = "not set";
    if (dcp.ip != 0)
    {
        address = frame_ip_text(dcp.ip) + "   mask " + frame_ip_text(dcp.mask) + "   gateway " +
                  (dcp.gateway != 0 ? frame_ip_text(dcp.gateway) : "none");
        address += dcp.ip_info == 2 ? "   by DHCP" : "";
    }
    draw_detail("IP", address, dpi_scale);
    draw_detail("MAC", frame_mac_text(dcp.mac), dpi_scale);
    char ids[80];
    snprintf(ids, sizeof(ids), "vendor 0x%04X   device 0x%04X", dcp.vendor_id, dcp.device_id);
    draw_detail("Maker", maker_text(dcp), dpi_scale);
    draw_detail("Type", dcp.type.empty() ? "it doesn't say" : dcp.type, dpi_scale);
    draw_detail("IDs", dcp.has_device_id ? ids : "it doesn't say", dpi_scale);
    draw_detail("Role", frame_dcp_role_text(dcp.role), dpi_scale);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("problems");
    std::vector<PnProblem> problems = pn_problems(devices, index, view.open_adapter);
    if (problems.empty())
    {
        colored_text(theme_colors().ok, "Nothing wrong that can be seen from here.");
    }
    for (const PnProblem& problem : problems)
    {
        colored_text(level_color(problem.level), problem.text);
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

static void draw_detail(const char* label, const std::string& text, float dpi_scale)
{
    ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().text_disabled);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::SameLine(DETAILS_LABEL * dpi_scale);
    ImGui::TextWrapped("%s", text.c_str());
}

// ---------------------------------------------------------------------------
//  Giving it a name, or an address.
// ---------------------------------------------------------------------------

static void draw_dialogs(DeviceView& view, float dpi_scale)
{
    const char* title = view.dialog == PnChangeKind::NAME ? "Assign Name" : "Assign IP";
    if (view.open_dialog)
    {
        ImGui::OpenPopup(title);
        view.open_dialog = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(DIALOG_WIDTH * dpi_scale, 0.0f));
    bool open = ImGui::BeginPopupModal(
        title, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize);
    if (!open)
    {
        if (view.dialog_is_open) // closed with Esc
        {
            view.blinking = false;
        }
        view.dialog_is_open = false;
        return;
    }
    view.dialog_is_open = true;
    const PnDevice* device = selected_device(view);
    if (device == nullptr)
    {
        ImGui::CloseCurrentPopup();
    }
    else if (view.dialog == PnChangeKind::NAME)
    {
        draw_name_dialog(view, *device, dpi_scale);
    }
    else
    {
        draw_ip_dialog(view, *device, dpi_scale);
    }
    ImGui::EndPopup();
}

static void draw_name_dialog(DeviceView& view, const PnDevice& device, float dpi_scale)
{
    const DcpDevice& dcp = device.dcp;
    bool changing = is_changing(view);
    bool done = is_done(view);
    draw_dialog_head(view, device, changing, dpi_scale);

    ImGui::BeginDisabled(changing || done);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("New name");
    ImGui::SameLine(DETAILS_LABEL * dpi_scale);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }
    if (ImGui::InputText("##name", view.new_name, sizeof(view.new_name)))
    {
        view.sure = false;
        view.was_set = false;
        view.dialog_error.clear();
    }
    ImGui::EndDisabled();

    std::string name = view.new_name;
    std::string advice;
    std::string problem = pn_name_problem(name, advice);
    for (const PnDevice& other : profinet_devices(view.pn))
    {
        if (&other != &device && lower(other.dcp.station_name) == name && !name.empty())
        {
            problem = frame_mac_text(other.dcp.mac) + " has that name already";
        }
    }
    bool same = name == dcp.station_name;
    if (done || changing)
    {
        // What it says is below.
    }
    else if (!problem.empty() && !name.empty())
    {
        colored_text(theme_colors().fault, "Not possible: " + problem + ".");
    }
    else if (same && !name.empty())
    {
        ImGui::TextDisabled("That is its name already.");
    }
    else if (!advice.empty())
    {
        colored_text(theme_colors().warning, advice);
    }
    else
    {
        ImGui::TextDisabled("It must be exactly the name in the controller's project.");
    }
    if (!done && !dcp.station_name.empty())
    {
        colored_text(theme_colors().warning,
                     "It has a name. If a controller uses this device, another name can stop its "
                     "inputs and outputs.");
    }

    bool possible = problem.empty() && !same;
    ImGui::BeginDisabled(changing || done || !possible);
    ImGui::Checkbox("This is the right device, and it may be renamed", &view.sure);
    ImGui::EndDisabled();
    if (draw_dialog_end(view, "Set Name", possible))
    {
        view.was_set = profinet_set_name(view.pn, view.selected, name, view.dialog_error);
        log_info("set name of %s to '%s': %s", frame_mac_text(view.selected).c_str(), name.c_str(),
                 view.was_set ? "begun" : view.dialog_error.c_str());
    }
}

static void draw_ip_dialog(DeviceView& view, const PnDevice& device, float dpi_scale)
{
    const DcpDevice& dcp = device.dcp;
    bool changing = is_changing(view);
    bool done = is_done(view);
    draw_dialog_head(view, device, changing, dpi_scale);

    ImGui::BeginDisabled(changing || done);
    bool typed = draw_ip_field("IP", "##ip", view.new_ip, sizeof(view.new_ip), dpi_scale);
    typed =
        draw_ip_field("Mask", "##mask", view.new_mask, sizeof(view.new_mask), dpi_scale) || typed;
    typed = draw_ip_field("Gateway", "##gateway", view.new_gateway, sizeof(view.new_gateway),
                          dpi_scale) ||
            typed;
    ImGui::SameLine();
    ImGui::TextDisabled("0.0.0.0 for none");
    if (ImGui::RadioButton("Until its power goes off", !view.for_good))
    {
        typed = true;
        view.for_good = false;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("For good", view.for_good))
    {
        typed = true;
        view.for_good = true;
    }
    ImGui::EndDisabled();
    if (typed)
    {
        view.sure = false;
        view.was_set = false;
        view.dialog_error.clear();
    }

    uint32_t ip = 0;
    uint32_t mask = 0;
    uint32_t gateway = 0;
    std::string problem;
    if (!pn_ip_parse(view.new_ip, ip) || !pn_ip_parse(view.new_mask, mask) ||
        !pn_ip_parse(view.new_gateway, gateway))
    {
        problem = "each is four numbers with dots, such as 192.168.0.10";
    }
    else
    {
        problem = pn_ip_problem(ip, mask, gateway);
    }
    problem =
        problem.empty() && ip == view.open_adapter.ip ? "that is this PC's own address" : problem;
    for (const PnDevice& other : profinet_devices(view.pn))
    {
        if (&other != &device && other.dcp.ip == ip && problem.empty())
        {
            problem = name_text(other.dcp) + " has that address already";
        }
    }
    if (!done && !changing && !problem.empty())
    {
        colored_text(theme_colors().fault, "Not possible: " + problem + ".");
    }
    if (!done)
    {
        colored_text(
            theme_colors().warning,
            "Its controller normally gives a device its address, by its name, and will give "
            "it the one of its project again. If a controller uses this device, another "
            "address can stop its inputs and outputs.");
    }
    bool same = ip == dcp.ip && mask == dcp.mask && gateway == dcp.gateway && !view.for_good;
    bool possible = problem.empty() && !same;
    ImGui::BeginDisabled(changing || done || !possible);
    ImGui::Checkbox("This is the right device, and its address may be changed", &view.sure);
    ImGui::EndDisabled();
    if (draw_dialog_end(view, "Set IP", possible))
    {
        view.was_set = profinet_set_ip(view.pn, view.selected, ip, mask, gateway, view.for_good,
                                       view.dialog_error);
        log_info("set IP of %s to %s, %s: %s", frame_mac_text(view.selected).c_str(), view.new_ip,
                 view.for_good ? "for good" : "until power off",
                 view.was_set ? "begun" : view.dialog_error.c_str());
    }
}

static bool draw_ip_field(const char* label, const char* id, char* text, size_t size,
                          float dpi_scale)
{
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(DETAILS_LABEL * dpi_scale);
    ImGui::SetNextItemWidth(IP_FIELD_WIDTH * dpi_scale);
    return ImGui::InputText(id, text, size, ImGuiInputTextFlags_CharsDecimal);
}

// Which one it is, and its light.
static void draw_dialog_head(DeviceView& view, const PnDevice& device, bool changing,
                             float dpi_scale)
{
    const DcpDevice& dcp = device.dcp;
    draw_detail("Device", maker_text(dcp) + "  " + dcp.type, dpi_scale);
    draw_detail("MAC", frame_mac_text(dcp.mac), dpi_scale);
    draw_detail("IP", dcp.ip != 0 ? frame_ip_text(dcp.ip) : "none", dpi_scale);
    draw_detail("Name now", dcp.station_name.empty() ? "none" : dcp.station_name, dpi_scale);
    ImGui::Spacing();
    ImGui::BeginDisabled(changing);
    if (ImGui::Button(view.blinking ? "Stop Blinking" : "Blink Its Light"))
    {
        device_view_blink(view);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", view.blinking ? "Look for the light that blinks."
                                            : "to see which one it is");
    ImGui::Separator();
}

// What became of it, and the buttons. True when it is to be set now.
static bool draw_dialog_end(DeviceView& view, const char* button, bool possible)
{
    bool changing = is_changing(view);
    bool done = is_done(view);
    if (!view.dialog_error.empty())
    {
        colored_text(theme_colors().fault, "Nothing was sent: " + view.dialog_error + ".");
    }
    if (view.was_set)
    {
        draw_change(view);
    }
    ImGui::Spacing();
    bool busy = profinet_changing(view.pn); // also with a blink that isn't answered yet
    ImGui::BeginDisabled(busy || done || !view.sure || !possible);
    bool pressed = ImGui::Button(button);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(changing);
    if (ImGui::Button(done ? "Close" : "Cancel"))
    {
        view.blinking = false;
        view.dialog_is_open = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    if (pressed)
    {
        view.blinking = false;
        view.sure = false; // for each try anew
        view.dialog_error.clear();
    }
    return pressed;
}

static bool is_changing(const DeviceView& view)
{
    return view.was_set && profinet_changing(view.pn);
}

static bool is_done(const DeviceView& view)
{
    const PnChange& change = profinet_change(view.pn);
    return view.was_set && change.kind == view.dialog && change.state == PnChangeState::DONE;
}

static void draw_change(const DeviceView& view)
{
    const PnChange& change = profinet_change(view.pn);
    bool is_name = change.kind == PnChangeKind::NAME;
    if (change.kind != view.dialog)
    {
        return;
    }
    const ThemeColors& colors = theme_colors();
    switch (change.state)
    {
        case PnChangeState::NONE:
            break;
        case PnChangeState::CHECKING:
            colored_text(colors.hint,
                         is_name ? "Asking the network whether somebody has this name..."
                                 : "Asking the network whether somebody has this address...");
            break;
        case PnChangeState::SETTING:
            colored_text(colors.hint, "Sent. Waiting for the device's answer...");
            break;
        case PnChangeState::READING:
            colored_text(colors.hint, "Asking the device what it has now...");
            break;
        case PnChangeState::DONE:
            colored_text(colors.ok, "Done. " + change.text);
            break;
        case PnChangeState::FAILED:
            colored_text(colors.fault, change.text);
            break;
    }
}

// ---------------------------------------------------------------------------
//  Small things.
// ---------------------------------------------------------------------------

std::string device_view_text(const DeviceView& view, char separator)
{
    switch (view.page)
    {
        case DevicePage::EXPECTED:
            return text_table_text(expected_table(view), view.filter, separator);
        case DevicePage::PORTS:
            return text_table_text(port_table(view), view.filter, separator);
        case DevicePage::CABLES:
            return text_table_text(cable_table(view), view.filter, separator);
        case DevicePage::SERIALS:
            return text_table_text(serial_table(view), view.filter, separator);
        default:
            return text_table_text(device_table(view), view.filter, separator);
    }
}

// Every column, hidden or not, in the order of the page.
static TextTable device_table(const DeviceView& view)
{
    TextTable table;
    table.headers = { "Name",  "IP",   "Mask", "Gateway",          "MAC",
                      "Maker", "Type", "Role", "Vendor/Device ID", "Problems" };
    if (view.pn == nullptr)
    {
        return table;
    }
    const std::vector<PnDevice>& devices = profinet_devices(view.pn);
    for (size_t i : view.rows)
    {
        TextRow row;
        for (int column = COLUMN_NAME; column < COLUMN_COUNT; column++)
        {
            row.cells.push_back(column_text(devices[i], column));
        }
        std::string problems;
        for (const PnProblem& problem : pn_problems(devices, i, view.open_adapter))
        {
            problems += (problems.empty() ? "" : " ") + problem.text;
        }
        row.cells.push_back(problems);
        table.rows.push_back(row);
    }
    return table;
}

static void colored_text(ImU32 color, const std::string& text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

static const PnDevice* selected_device(const DeviceView& view)
{
    if (view.pn == nullptr || !view.has_selected)
    {
        return nullptr;
    }
    for (const PnDevice& device : profinet_devices(view.pn))
    {
        if (device.dcp.mac == view.selected)
        {
            return &device;
        }
    }
    return nullptr;
}

static PnLevel worst_level(const std::vector<PnProblem>& problems)
{
    PnLevel level = PnLevel::NOTE;
    for (const PnProblem& problem : problems)
    {
        level = std::min(level, problem.level);
    }
    return level;
}

static ImU32 level_color(PnLevel level)
{
    return level == PnLevel::FAULT     ? theme_colors().fault
           : level == PnLevel::WARNING ? theme_colors().warning
                                       : theme_colors().hint;
}

static std::string maker_text(const DcpDevice& dcp)
{
    std::string name = pn_vendor_text(dcp.vendor_id);
    return !name.empty() || !dcp.has_device_id ? name : "maker " + std::to_string(dcp.vendor_id);
}

static std::string name_text(const DcpDevice& dcp)
{
    return dcp.station_name.empty() ? frame_mac_text(dcp.mac) : dcp.station_name;
}

static std::string lower(std::string text)
{
    for (char& c : text)
    {
        c = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    return text;
}
