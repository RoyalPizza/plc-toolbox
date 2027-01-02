#include "gui/tables.hpp"

#include "enip.hpp"
#include "gui/theme.hpp"
#include "log.hpp"
#include "table_columns.hpp"

#include "imgui.h"

#include <cctype>
#include <cstdio>
#include <string>

// Click a header to sort, again to reverse, a third time for the original order.
constexpr ImGuiTableFlags TABLE_FLAGS =
    ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
    ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter |
    ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable |
    ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate;
constexpr int FROZEN_COLUMNS = 2; // name and IP stay put when scrolling sideways
constexpr int FROZEN_ROWS = 1;
constexpr float TOOLTIP_WIDTH_EM = 32.0f; // header help wraps at this many font heights
constexpr float SORT_ARROW_SCALE = 0.65f;  // the sort arrow's size in ImGui's TableHeader

// Connection Manager counters that count failures (see probe.cpp).
constexpr bool CONNECTION_COUNTER_IS_ERROR[CONNECTION_COUNTER_COUNT] = {
    false, true, true, true, false, false, false, true,
};

// A table's sort: column -1 for the original order.
struct TableSort
{
    int column = -1;
    bool descending = false;
};

// Kept here, not only in ImGui, so it can be set from the command line (--sort) and restored
// if a table is ever created again. Every table starts sorted by IP, smallest first.
static TableSort sorts[3] = {
    { COLUMN_IP, false },
    { PORT_COLUMN_IP, false },
    { MODULE_COLUMN_IP, false },
};

// A row's right-click menu asked for a counter reset (taken by gui_main after the frame).
static bool reset_requested = false;
static std::string reset_ip;
static bool connection_reset_requested = false;
static std::string connection_reset_ip;
static bool details_requested = false;
static std::string details_ip;
static bool busy = false;
static bool log_tooltips = false;
static int shown_tooltip = -1; // the column whose tooltip showed last frame, for the log

static void setup_columns(TableKind kind, int count, int hidden);
static const char* column_name(TableKind kind, int column);
static const char* column_short_name(TableKind kind, int column);
static const char* column_help(TableKind kind, int column);
static const Troubleshooting* column_troubleshooting(TableKind kind, int column);
static int column_counter_kind(TableKind kind, int column);
static void draw_troubleshooting(const Troubleshooting& trouble, int counter_kind);
static void header_row(TableKind kind, int count);
static void read_sort(TableKind kind);
static void setup_frozen();
static void draw_row_menu(const DeviceReport& report);
static void name_cells(const DeviceReport& report, bool problem);
static void text_cell(const char* text, ImU32 color);
static void centered_text(const char* text);
static void revision_cell(const Identity& identity);
static void serial_cell(const Identity& identity);
static void number_cell(bool valid, uint64_t value, bool is_error);
static bool contains_ignoring_case(const std::string& text, const std::string& part);
static bool port_has_problem(const EthernetPort& port);

void tables_draw_devices(const std::vector<const DeviceReport*>& reports,
                         const TableFilter& filter)
{
    const ThemeColors& colors = theme_colors();
    if (!ImGui::BeginTable("devices", DEVICE_COLUMN_COUNT, TABLE_FLAGS))
    {
        return;
    }
    int hidden = COLUMN_WEB_CONNECTIONS;
    for (const DeviceReport* report : reports)
    {
        hidden = report->web_io_connections.valid ? -1 : hidden;
    }
    setup_columns(TableKind::DEVICES, DEVICE_COLUMN_COUNT, hidden);
    header_row(TableKind::DEVICES, DEVICE_COLUMN_COUNT);
    read_sort(TableKind::DEVICES);

    std::vector<const DeviceReport*> rows;
    for (const DeviceReport* report : reports)
    {
        bool problem = probe_has_problem(*report);
        if ((filter.only_problems && !problem) || !tables_text_matches(*report, filter))
        {
            continue;
        }
        rows.push_back(report);
    }
    const TableSort& sort = sorts[(int)TableKind::DEVICES];
    table_sort_devices(rows, sort.column, sort.descending);

    for (const DeviceReport* report : rows)
    {
        ImGui::TableNextRow();
        name_cells(*report, probe_has_problem(*report));

        ImGui::TableNextColumn();
        text_cell(probe_result_text(report->result),
                  report->result == ProbeResult::OK ? colors.ok : colors.fault);

        const Identity& identity = report->identity;
        ImGui::TableNextColumn();
        centered_text(identity.valid ? identity.product_name.c_str() : "");
        ImGui::TableNextColumn();
        if (identity.valid)
        {
            revision_cell(identity);
        }
        ImGui::TableNextColumn();
        if (identity.valid)
        {
            std::string status = probe_identity_status_text(identity.status);
            text_cell(status.c_str(),
                      probe_identity_faulted(identity.status) ? colors.fault : colors.text);
        }

        const DlrState& dlr = report->dlr;
        ImGui::TableNextColumn();
        centered_text(dlr.topology.valid ? probe_dlr_topology_text(dlr.topology.value) : "");
        ImGui::TableNextColumn();
        if (dlr.network_status.valid)
        {
            text_cell(probe_dlr_status_text(dlr.network_status.value),
                      dlr.network_status.value == 0 ? colors.ok : colors.fault);
        }
        ImGui::TableNextColumn();
        if (dlr.has_supervisor)
        {
            std::string supervisor =
                enip_ip_text(dlr.supervisor_ip) + "  " + probe_mac_text(dlr.supervisor_mac);
            centered_text(supervisor.c_str());
        }
        ImGui::TableNextColumn();
        const ReadValue& open = report->web_io_connections;
        const ReadValue& limit = report->web_io_limit;
        std::string connections = open.valid ? std::to_string(open.value) : "-";
        if (open.valid && limit.valid)
        {
            connections += " / " + std::to_string(limit.value);
        }
        bool full = open.valid && limit.valid && open.value >= limit.value;
        text_cell(connections.c_str(), full ? colors.fault : colors.text);

        for (int i = 0; i < CONNECTION_COUNTER_COUNT; i++)
        {
            ImGui::TableNextColumn();
            number_cell(report->connections[i].valid, report->connections[i].value,
                        CONNECTION_COUNTER_IS_ERROR[i]);
        }

        ImGui::TableNextColumn();
        number_cell(!report->ports.empty(), table_device_port_errors(*report), true);
        ImGui::TableNextColumn();
        number_cell(!report->modules.empty(), (uint64_t)table_device_modules(*report, false),
                    false);
        ImGui::TableNextColumn();
        number_cell(!report->modules.empty(), (uint64_t)table_device_modules(*report, true), false);
        ImGui::TableNextColumn();
        number_cell(!report->modules.empty(), (uint64_t)table_device_bad_modules(*report), true);
        ImGui::TableNextColumn();
        if (identity.valid)
        {
            serial_cell(identity);
        }
        ImGui::TableNextColumn();
        text_cell(report->error.c_str(), colors.warning);
    }
    ImGui::EndTable();
}

void tables_draw_ports(const std::vector<const DeviceReport*>& reports, const TableFilter& filter)
{
    const ThemeColors& colors = theme_colors();
    if (!ImGui::BeginTable("ports", PORT_COLUMN_COUNT, TABLE_FLAGS))
    {
        return;
    }
    setup_columns(TableKind::PORTS, PORT_COLUMN_COUNT, -1);
    header_row(TableKind::PORTS, PORT_COLUMN_COUNT);
    read_sort(TableKind::PORTS);

    std::vector<PortRow> rows;
    for (const DeviceReport* report : reports)
    {
        if (!tables_text_matches(*report, filter))
        {
            continue;
        }
        for (const EthernetPort& port : report->ports)
        {
            if (filter.only_problems && !port_has_problem(port))
            {
                continue;
            }
            PortRow row;
            row.report = report;
            row.port = &port;
            rows.push_back(row);
        }
    }
    const TableSort& sort = sorts[(int)TableKind::PORTS];
    table_sort_ports(rows, sort.column, sort.descending);

    for (const PortRow& row : rows)
    {
        const EthernetPort& port = *row.port;
        ImGui::TableNextRow();
        name_cells(*row.report, port_has_problem(port));

        ImGui::TableNextColumn();
        std::string port_text = std::to_string(port.instance);
        if (!port.label.empty())
        {
            port_text += " " + port.label;
        }
        centered_text(port_text.c_str());
        ImGui::TableNextColumn();
        std::string link = probe_link_text(port);
        bool link_ok = link.find("full") != std::string::npos;
        text_cell(link.c_str(), link_ok ? colors.ok : colors.warning);
        ImGui::TableNextColumn();
        number_cell(port.has_interface_counters || port.has_media_counters,
                    probe_port_error_total(port), true);

        for (int i = 0; i < PORT_COUNTER_COLUMN_COUNT; i++)
        {
            ImGui::TableNextColumn();
            ReadValue counter = table_port_counter(port, i);
            number_cell(counter.valid, counter.value, PORT_COUNTER_COLUMNS[i].is_error);
        }
        ImGui::TableNextColumn();
        centered_text(port.has_mac ? probe_mac_text(port.mac).c_str() : "");
    }
    ImGui::EndTable();
}

void tables_draw_modules(const std::vector<const DeviceReport*>& reports,
                         const TableFilter& filter)
{
    const ThemeColors& colors = theme_colors();
    if (!ImGui::BeginTable("modules", MODULE_COLUMN_COUNT, TABLE_FLAGS))
    {
        return;
    }
    setup_columns(TableKind::MODULES, MODULE_COLUMN_COUNT, -1);
    header_row(TableKind::MODULES, MODULE_COLUMN_COUNT);
    read_sort(TableKind::MODULES);

    std::vector<ModuleRow> rows;
    for (const DeviceReport* report : reports)
    {
        if (!tables_text_matches(*report, filter))
        {
            continue;
        }
        for (const ModuleSlot& module : report->modules)
        {
            bool problem =
                !module.identity.valid || probe_identity_faulted(module.identity.status);
            if (filter.only_problems && !problem)
            {
                continue;
            }
            ModuleRow row;
            row.report = report;
            row.module = &module;
            rows.push_back(row);
        }
    }
    const TableSort& sort = sorts[(int)TableKind::MODULES];
    table_sort_modules(rows, sort.column, sort.descending);

    for (const ModuleRow& row : rows)
    {
        const ModuleSlot& module = *row.module;
        const Identity& identity = module.identity;
        bool problem = !identity.valid || probe_identity_faulted(identity.status);
        ImGui::TableNextRow();
        name_cells(*row.report, problem);
        ImGui::TableNextColumn();
        centered_text(std::to_string(module.slot).c_str());
        ImGui::TableNextColumn();
        if (!identity.valid)
        {
            text_cell("no answer", colors.fault);
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
        }
        else
        {
            centered_text(identity.product_name.c_str());
            ImGui::TableNextColumn();
            revision_cell(identity);
            ImGui::TableNextColumn();
            std::string status = probe_identity_status_text(identity.status);
            text_cell(status.c_str(),
                      probe_identity_faulted(identity.status) ? colors.fault : colors.text);
            ImGui::TableNextColumn();
            serial_cell(identity);
        }
        ImGui::TableNextColumn();
        text_cell(module.error.c_str(), colors.warning);
    }
    ImGui::EndTable();
}

void tables_set_sort(TableKind kind, int column, bool descending)
{
    TableSort& sort = sorts[(int)kind];
    sort.column = column;
    sort.descending = descending;
}

bool tables_take_details_request(std::string& ip)
{
    if (!details_requested)
    {
        return false;
    }
    details_requested = false;
    ip = details_ip;
    return true;
}

bool tables_take_connection_reset_request(std::string& ip)
{
    if (!connection_reset_requested)
    {
        return false;
    }
    connection_reset_requested = false;
    ip = connection_reset_ip;
    return true;
}

bool tables_take_reset_request(std::string& ip)
{
    if (!reset_requested)
    {
        return false;
    }
    reset_requested = false;
    ip = reset_ip;
    return true;
}

void tables_set_log_tooltips(bool on)
{
    log_tooltips = on;
}

void tables_set_busy(bool is_busy)
{
    busy = is_busy;
}

bool tables_text_matches(const DeviceReport& report, const TableFilter& filter)
{
    if (filter.text.empty())
    {
        return true;
    }
    return contains_ignoring_case(report.name, filter.text) ||
           contains_ignoring_case(report.ip, filter.text) ||
           contains_ignoring_case(report.identity.product_name, filter.text);
}

// Short names (the full name is in the header tooltip), and the remembered sort restored on
// a freshly created table.
static void setup_columns(TableKind kind, int count, int hidden)
{
    setup_frozen();
    const TableSort& sort = sorts[(int)kind];
    for (int column = 0; column < count; column++)
    {
        ImGuiTableColumnFlags flags = 0;
        if (column == sort.column)
        {
            flags |= ImGuiTableColumnFlags_DefaultSort;
            if (sort.descending)
            {
                flags |= ImGuiTableColumnFlags_PreferSortDescending;
            }
        }
        if (column == hidden)
        {
            flags |= ImGuiTableColumnFlags_Disabled;
        }
        ImGui::TableSetupColumn(column_short_name(kind, column), flags);
    }
}

static const char* column_name(TableKind kind, int column)
{
    switch (kind)
    {
        case TableKind::DEVICES:
            return table_device_column_name(column);
        case TableKind::PORTS:
            return table_port_column_name(column);
        case TableKind::MODULES:
            return table_module_column_name(column);
    }
    return "";
}

static const char* column_short_name(TableKind kind, int column)
{
    switch (kind)
    {
        case TableKind::DEVICES:
            return table_device_column_short_name(column);
        case TableKind::PORTS:
            return table_port_column_short_name(column);
        case TableKind::MODULES:
            return table_module_column_short_name(column);
    }
    return "";
}

static const char* column_help(TableKind kind, int column)
{
    switch (kind)
    {
        case TableKind::DEVICES:
            return table_device_column_help(column);
        case TableKind::PORTS:
            return table_port_column_help(column);
        case TableKind::MODULES:
            return table_module_column_help(column);
    }
    return "";
}

// The header row, drawn cell by cell (TableHeadersRow can't show a tooltip or center): hovering
// a header shows its full name and what the column means.
static void header_row(TableKind kind, int count)
{
    int showing = -1;
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    for (int column = 0; column < count; column++)
    {
        if (!ImGui::TableSetColumnIndex(column))
        {
            continue;
        }
        ImGui::PushID(column);
        // Centered in the room left of the sort arrow (TableHeader draws its label at the
        // cursor and the arrow at the cell's right edge).
        const char* label = ImGui::TableGetColumnName(column);
        float arrow = ImGui::GetFontSize() * SORT_ARROW_SCALE + ImGui::GetStyle().FramePadding.x;
        float room = ImGui::GetContentRegionAvail().x - arrow;
        float width = ImGui::CalcTextSize(label).x;
        if (room > width)
        {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room - width) * 0.5f);
        }
        ImGui::TableHeader(label);
        ImGui::PopID();
        // A short delay that a slightly moving mouse doesn't restart (the default tooltip
        // flags also want the mouse to stand still, which a hand on a mouse rarely does).
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            continue;
        }
        showing = column;
        if (log_tooltips && shown_tooltip != column)
        {
            log_info("tooltip shown: %s", column_name(kind, column));
        }
        if (ImGui::BeginTooltip())
        {
            ImGui::TextUnformatted(column_name(kind, column));
            ImGui::Separator();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * TOOLTIP_WIDTH_EM);
            ImGui::TextUnformatted(column_help(kind, column));
            const Troubleshooting* trouble = column_troubleshooting(kind, column);
            if (trouble != nullptr)
            {
                draw_troubleshooting(*trouble, column_counter_kind(kind, column));
            }
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
    shown_tooltip = showing;
}

static const Troubleshooting* column_troubleshooting(TableKind kind, int column)
{
    switch (kind)
    {
        case TableKind::DEVICES:
            return table_device_column_troubleshooting(column);
        case TableKind::PORTS:
            return table_port_column_troubleshooting(column);
        case TableKind::MODULES:
            return table_module_column_troubleshooting(column);
    }
    return nullptr;
}

// 0: not a counter; 1: a port counter (can be reset); 2: a connection counter (can't).
static int column_counter_kind(TableKind kind, int column)
{
    switch (kind)
    {
        case TableKind::DEVICES:
            if (column >= COLUMN_COUNTERS && column < COLUMN_PORT_ERRORS)
            {
                return 2;
            }
            return column == COLUMN_PORT_ERRORS ? 1 : 0;
        case TableKind::PORTS:
            return column >= PORT_COLUMN_ERROR_TOTAL && column < PORT_COLUMN_MAC ? 1 : 0;
        case TableKind::MODULES:
            return 0;
    }
    return 0;
}

// The troubleshooting part of a header tooltip, set apart under its own heading.
static void draw_troubleshooting(const Troubleshooting& trouble, int counter_kind)
{
    const ThemeColors& colors = theme_colors();
    const char* labels[3] = { "Normal", "Likely causes", "How to tell" };
    const char* texts[3] = { trouble.normal, trouble.causes, trouble.check };

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, colors.warning);
    ImGui::TextUnformatted("Troubleshooting");
    ImGui::PopStyleColor();
    for (int i = 0; i < 3; i++)
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, colors.hint);
        ImGui::TextUnformatted(labels[i]);
        ImGui::PopStyleColor();
        ImGui::TextUnformatted(texts[i]);
    }
    if (counter_kind != 0)
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, colors.hint);
        ImGui::TextUnformatted("Is it still happening?");
        ImGui::PopStyleColor();
        ImGui::TextUnformatted(table_climb_test(counter_kind == 1));
    }
}

// Takes a header click into the remembered sort.
static void read_sort(TableKind kind)
{
    ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
    if (specs == nullptr)
    {
        return;
    }
    TableSort& sort = sorts[(int)kind];
    sort.column = specs->SpecsCount > 0 ? specs->Specs[0].ColumnIndex : -1;
    sort.descending =
        specs->SpecsCount > 0 && specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
    specs->SpecsDirty = false;
}

static void setup_frozen()
{
    ImGui::TableSetupScrollFreeze(FROZEN_COLUMNS, FROZEN_ROWS);
}

// Name and IP, on a tinted row when something is wrong.
static void name_cells(const DeviceReport& report, bool problem)
{
    if (problem)
    {
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, theme_colors().fault_row);
    }
    // The name is a selectable spanning the row, so the whole row takes the right click.
    ImGui::TableNextColumn();
    ImGui::PushID(ImGui::TableGetRowIndex());
    float cell_x = ImGui::GetCursorPosX();
    ImGui::Selectable("##row", false,
                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap |
                          ImGuiSelectableFlags_AllowDoubleClick);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
    {
        details_requested = true;
        details_ip = report.ip;
    }
    if (ImGui::BeginPopupContextItem("row menu"))
    {
        // The table may be sorted anew while the menu is open. It must not go over to the device
        // that is in this row then.
        static std::string menu_ip;
        if (ImGui::IsWindowAppearing())
        {
            menu_ip = report.ip;
        }
        if (menu_ip == report.ip)
        {
            draw_row_menu(report);
        }
        else
        {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    // The name over the selectable, centered in its own cell (a spanning selectable's label
    // would center across the whole row).
    ImGui::SameLine();
    ImGui::SetCursorPosX(cell_x);
    centered_text(report.name.empty() ? "-" : report.name.c_str());
    ImGui::TableNextColumn();
    centered_text(report.ip.c_str());
}

static void draw_row_menu(const DeviceReport& report)
{
    std::string title = (report.name.empty() ? report.ip : report.name + "  " + report.ip);
    ImGui::TextDisabled("%s", title.c_str());
    ImGui::Separator();
    if (ImGui::MenuItem("Details..."))
    {
        details_requested = true;
        details_ip = report.ip;
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Everything about this device in one window, plus what only this kind\n"
                          "of device can tell (POINT Guard safety point faults for adapters).\n"
                          "Double-clicking a row opens it too.");
    }
    bool adapter = probe_can_reset_counters(report.identity);
    if (ImGui::MenuItem("Reset Port Counters", nullptr, false, adapter && !busy))
    {
        reset_requested = true;
        reset_ip = report.ip;
    }
    if (!adapter && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Only for 1734-AENT/AENTR adapters and 843ES safety encoders.");
    }
    else if (busy && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Wait for the refresh to finish.");
    }
    else if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Sets this device's Ethernet port counters (statistics only) to zero,\n"
                          "then reads every device again. No setting or configuration changes.\n"
                          "The counts from just before go to enip-scan.log.");
    }

    bool connections = probe_can_reset_connections(report);
    if (ImGui::MenuItem("Reset Connection Counters...", nullptr, false, connections && !busy))
    {
        connection_reset_requested = true;
        connection_reset_ip = report.ip;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("%s", !connections ? "Only for Rockwell devices that gave their connection "
                                               "counters."
                                : busy       ? "Wait for the refresh to finish."
                                             : "Sets this device's open, close, reject and timeout "
                                               "counts to zero,\nas RSLinx's Reset Counters does. "
                                               "Asks first.");
    }
}

static void text_cell(const char* text, ImU32 color)
{
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    centered_text(text);
    ImGui::PopStyleColor();
}

// Text in the middle of the cell. The cursor never moves past the cell's edge, so centering
// can't widen an auto-fitting column.
static void centered_text(const char* text)
{
    float room = ImGui::GetContentRegionAvail().x;
    float width = ImGui::CalcTextSize(text).x;
    if (room > width)
    {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room - width) * 0.5f);
    }
    ImGui::TextUnformatted(text);
}

static void revision_cell(const Identity& identity)
{
    char text[16];
    snprintf(text, sizeof(text), "%u.%03u", identity.revision_major, identity.revision_minor);
    centered_text(text);
}

static void serial_cell(const Identity& identity)
{
    char text[16];
    snprintf(text, sizeof(text), "%08X", identity.serial);
    centered_text(text);
}

// Blank when not read; red when an error counter isn't zero.
static void number_cell(bool valid, uint64_t value, bool is_error)
{
    if (!valid)
    {
        text_cell("-", ImGui::GetColorU32(ImGuiCol_TextDisabled));
        return;
    }
    char text[24];
    snprintf(text, sizeof(text), "%llu", (unsigned long long)value);
    const ThemeColors& colors = theme_colors();
    text_cell(text, is_error && value > 0 ? colors.fault : colors.text);
}

static bool contains_ignoring_case(const std::string& text, const std::string& part)
{
    if (part.size() > text.size())
    {
        return false;
    }
    for (size_t start = 0; start + part.size() <= text.size(); start++)
    {
        bool same = true;
        for (size_t i = 0; i < part.size() && same; i++)
        {
            same = tolower((unsigned char)text[start + i]) == tolower((unsigned char)part[i]);
        }
        if (same)
        {
            return true;
        }
    }
    return false;
}

static bool port_has_problem(const EthernetPort& port)
{
    if (probe_port_error_total(port) > 0)
    {
        return true;
    }
    return probe_link_text(port).find("HALF") != std::string::npos;
}
