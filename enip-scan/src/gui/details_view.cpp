#include "gui/details_view.hpp"

#include "enip.hpp"
#include "log.hpp"
#include "gui/theme.hpp"
#include "report.hpp"

#include "imgui.h"

#include <cstdio>
#include <string>

constexpr float WINDOW_WIDTH = 900.0f; // at 100%
constexpr float WINDOW_HEIGHT = 620.0f;
constexpr ImGuiTableFlags POINT_TABLE_FLAGS =
    ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerV |
    ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit;

static void draw_summary(const DeviceReport& report);
static void draw_safety_points(DetailsView& view);
static void label_value(const char* label, const std::string& value, ImU32 color);

void details_view_open(DetailsView& view, const DeviceReport& report,
                       const ProbeSettings& settings, HWND notify, UINT message)
{
    // A read for the previous device stops first (one request's wait at most).
    if (view.job.running)
    {
        ULONGLONG started = GetTickCount64();
        details_cancel(view.job);
        log_info("details: stopped the read of %s in %d ms", view.job.report.ip.c_str(),
                 (int)(GetTickCount64() - started));
    }
    view.open = true;
    view.place = true;
    view.report = report;
    view.settings = settings;
    view.have_details = false;
    details_start(view.job, report, settings, notify, message);
}

void details_view_on_message(DetailsView& view)
{
    if (details_check_finished(view.job))
    {
        view.have_details = true;
    }
}

void details_view_draw(DetailsView& view, float dpi_scale, HWND notify, UINT message)
{
    if (!view.open)
    {
        return;
    }
    if (view.place)
    {
        ImGui::SetNextWindowSize(ImVec2(WINDOW_WIDTH * dpi_scale, WINDOW_HEIGHT * dpi_scale));
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always,
                                ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowFocus();
        view.place = false;
    }
    std::string title = "Details: " +
                        (view.report.name.empty() ? view.report.ip
                                                  : view.report.name + "  " + view.report.ip) +
                        "###details";
    if (!ImGui::Begin(title.c_str(), &view.open, ImGuiWindowFlags_NoSavedSettings |
                                                     ImGuiWindowFlags_NoCollapse))
    {
        ImGui::End();
        return;
    }

    draw_summary(view.report);
    ImGui::Spacing();
    ImGui::Separator();
    draw_safety_points(view);

    ImGui::Spacing();
    ImGui::BeginDisabled(view.job.running);
    if (ImGui::Button("Read Details Again"))
    {
        details_view_open(view, view.report, view.settings, notify, message);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Close"))
    {
        view.open = false;
    }
    ImGui::End();
}

void details_view_shutdown(DetailsView& view)
{
    details_wait(view.job);
}

// What the last refresh already knows about the device, in one place.
static void draw_summary(const DeviceReport& report)
{
    const ThemeColors& colors = theme_colors();
    const Identity& identity = report.identity;
    if (identity.valid)
    {
        char revision[32];
        snprintf(revision, sizeof(revision), "%u.%03u", identity.revision_major,
                 identity.revision_minor);
        char serial[16];
        snprintf(serial, sizeof(serial), "%08X", identity.serial);
        label_value("Product", identity.product_name, colors.text);
        label_value("Revision", revision, colors.text);
        label_value("Serial", serial, colors.text);
        label_value("Status", probe_identity_status_text(identity.status),
                    probe_identity_faulted(identity.status) ? colors.fault : colors.text);
    }
    else
    {
        label_value("Result", probe_result_text(report.result), colors.fault);
    }

    const DlrState& dlr = report.dlr;
    if (dlr.topology.valid)
    {
        std::string ring = std::string(probe_dlr_topology_text(dlr.topology.value));
        if (dlr.network_status.valid)
        {
            ring += ", " + std::string(probe_dlr_status_text(dlr.network_status.value));
        }
        if (dlr.has_supervisor)
        {
            ring += ", supervisor " + enip_ip_text(dlr.supervisor_ip) + " " +
                    probe_mac_text(dlr.supervisor_mac);
        }
        bool ring_ok = !dlr.network_status.valid || dlr.network_status.value == 0;
        label_value("Ring", ring, ring_ok ? colors.text : colors.fault);
    }

    const ReadValue& opens = report.connections[0];
    if (opens.valid)
    {
        char text[160];
        snprintf(text, sizeof(text), "%u opens, %u other rejects, %u resource rejects, "
                                     "%u timeouts",
                 opens.value, report.connections[3].value, report.connections[2].value,
                 report.connections[7].value);
        bool bad = report.connections[3].value > 0 || report.connections[2].value > 0 ||
                   report.connections[7].value > 0;
        label_value("Connections", text, bad ? colors.fault : colors.text);
    }
    for (const EthernetPort& port : report.ports)
    {
        char label[32];
        snprintf(label, sizeof(label), "Port %d", port.instance);
        uint64_t errors = probe_port_error_total(port);
        std::string text = probe_link_text(port) + ", " + std::to_string(errors) + " errors";
        label_value(label, text, errors > 0 ? colors.fault : colors.text);
    }
    if (!report.connection_reset.empty())
    {
        label_value("Connection counter reset", report.connection_reset, colors.hint);
    }
    if (!report.counter_reset.empty())
    {
        label_value("Port counter reset", report.counter_reset, colors.hint);
    }
    label_value("Read at", report_time_text(report.read_time), colors.hint);
}

// The POINT Guard safety modules' points: every fault, or every point.
static void draw_safety_points(DetailsView& view)
{
    const ThemeColors& colors = theme_colors();
    ImGui::Spacing();
    if (!details_has_product_data(view.report))
    {
        ImGui::TextUnformatted("Product-Specific Data");
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("None for this kind of device yet. So far: the fault cause of each "
                            "point of the POINT Guard safety modules (1734-IB8S, OB8S, OBV2S, "
                            "IE4S) in a 1734-AENTR rack.");
        ImGui::PopTextWrapPos();
        return;
    }
    ImGui::TextUnformatted("POINT Guard Safety Points");
    if (view.job.running || !view.have_details)
    {
        ImGui::TextUnformatted("Reading every safety module through the adapter...");
        return;
    }

    const DeviceDetails& details = view.job.details;
    if (!details.error.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, colors.fault);
        ImGui::Text("Couldn't read: %s", details.error.c_str());
        ImGui::PopStyleColor();
        return;
    }

    int points = 0;
    int faults = 0;
    for (const SafetyModuleDetails& module : details.safety_modules)
    {
        for (const PointFault& fault : module.points)
        {
            points++;
            faults += (!fault.valid || fault.code != 0) ? 1 : 0;
        }
    }
    ImGui::PushStyleColor(ImGuiCol_Text, faults > 0 ? colors.fault : colors.ok);
    ImGui::Text("%d of %d points report a fault or couldn't be read, in %d safety modules.",
                faults, points, (int)details.safety_modules.size());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::Checkbox("Show All Points", &view.show_all_points);
    ImGui::TextDisabled("Read %s in %d ms. Point numbers as in Studio 5000 (Pt00 = 0).",
                        report_time_text(details.read_time).c_str(), details.read_ms);

    float buttons = ImGui::GetFrameHeightWithSpacing() * 1.5f;
    if (!ImGui::BeginTable("points", 4, POINT_TABLE_FLAGS, ImVec2(0.0f, -buttons)))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Slot");
    ImGui::TableSetupColumn("Module");
    ImGui::TableSetupColumn("Point");
    ImGui::TableSetupColumn("Fault Cause", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    for (const SafetyModuleDetails& module : details.safety_modules)
    {
        for (const PointFault& fault : module.points)
        {
            bool bad = !fault.valid || fault.code != 0;
            if (!bad && !view.show_all_points)
            {
                continue;
            }
            ImGui::TableNextRow();
            if (bad)
            {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, colors.fault_row);
            }
            ImGui::TableNextColumn();
            ImGui::Text("%d", module.slot);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(module.product.c_str());
            ImGui::TableNextColumn();
            ImGui::Text(fault.test_output ? "Test output %d" : "Pt%02d", fault.point);
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, bad ? colors.fault : colors.ok);
            ImGui::TextUnformatted(fault.text.c_str());
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndTable();
}

static void label_value(const char* label, const std::string& value, ImU32 color)
{
    ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().hint);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::SameLine(ImGui::GetFontSize() * 9.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
}
