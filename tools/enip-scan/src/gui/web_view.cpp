#include "gui/web_view.hpp"

#include "file.hpp"
#include "gui/theme.hpp"
#include "utf8.hpp"

#include "imgui.h"

#include <commdlg.h>
#include <shellapi.h>

#include <cstdio>

constexpr float WINDOW_WIDTH = 1080.0f; // at 100%
constexpr float WINDOW_HEIGHT = 520.0f;
constexpr float LOGIN_WIDTH = 200.0f;
constexpr int TABLE_COLUMNS = 8;

static void draw_rows(WebView& view, float height);
static void start_read(WebView& view, const std::string& snapshots_folder, HWND notify,
                       UINT message);
static void export_csv(WebView& view, HWND owner);
static std::string count_text(const ReadValue& current, const ReadValue& limit);

void web_view_open(WebView& view, const std::vector<DeviceReport>& reports)
{
    view.open = true;
    view.place = true;
    for (const DeviceReport& report : reports)
    {
        if (!probe_is_point_adapter(report.identity))
        {
            continue;
        }
        bool known = false;
        for (WebRow& row : view.rows)
        {
            if (row.result.ip == report.ip)
            {
                row.result.name = report.name;
                known = true;
            }
        }
        if (!known)
        {
            WebRow row;
            row.result.name = report.name;
            row.result.ip = report.ip;
            view.rows.push_back(row);
        }
    }
}

void web_view_on_message(WebView& view, std::vector<DeviceReport>& reports)
{
    LONG done = InterlockedCompareExchange(&view.scan.done, 0, 0);
    int read = 0;
    for (LONG i = 0; i < done && i < (LONG)view.scan.results.size(); i++)
    {
        const WebResult& result = view.scan.results[i];
        read += result.outcome == WebOutcome::OK ? 1 : 0;
        for (WebRow& row : view.rows)
        {
            if (row.result.ip == result.ip)
            {
                row.result = result;
            }
        }
    }
    web_view_apply(view, reports);
    if (web_scan_check_finished(view.scan))
    {
        char text[96];
        snprintf(text, sizeof(text), "Read %d of %d adapters. Saved to ", read,
                 (int)view.scan.results.size());
        view.status = text + view.scan.folder;
    }
}

void web_view_apply(const WebView& view, std::vector<DeviceReport>& reports)
{
    for (DeviceReport& report : reports)
    {
        for (const WebRow& row : view.rows)
        {
            if (row.result.ip == report.ip)
            {
                report.web_io_connections = row.result.connections.io_current;
                report.web_io_limit = row.result.connections.io_limit;
            }
        }
    }
}

void web_view_draw(WebView& view, float dpi_scale, const std::string& snapshots_folder,
                   HWND notify, UINT message)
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
    if (!ImGui::Begin("Read Web Pages", &view.open,
                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::End();
        return;
    }

    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted("Reads the connections in use from the web pages of 1734-AENT and "
                           "1734-AENTR adapters, which don't give them over EtherNet/IP. It only "
                           "reads. Try one adapter first: a wrong login can lock its web pages for "
                           "a minute, and the login may cross the network unencrypted.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    ImGui::BeginDisabled(view.scan.running);
    ImGui::SetNextItemWidth(LOGIN_WIDTH * dpi_scale);
    ImGui::InputTextWithHint("##user", "User name", view.user.data(), view.user.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(LOGIN_WIDTH * dpi_scale);
    ImGui::InputTextWithHint("##password", "Password", view.password.data(),
                             view.password.size(), ImGuiInputTextFlags_Password);
    ImGui::SameLine();
    ImGui::TextUnformatted("Leave empty if the pages open without a login.");
    ImGui::EndDisabled();

    draw_rows(view, -2.0f * ImGui::GetFrameHeightWithSpacing());
    if (view.scan.running)
    {
        ImGui::Text("Reading: %d of %d adapters",
                    (int)InterlockedCompareExchange(&view.scan.done, 0, 0),
                    (int)view.scan.results.size());
    }
    else
    {
        ImGui::TextUnformatted(view.rows.empty()
                                   ? "No 1734-AENT or 1734-AENTR in the last refresh."
                                   : view.status.c_str());
    }

    int selected = 0;
    for (const WebRow& row : view.rows)
    {
        selected += row.selected ? 1 : 0;
    }
    if (view.scan.running)
    {
        if (ImGui::Button("Stop"))
        {
            web_scan_stop(view.scan);
        }
    }
    else
    {
        ImGui::BeginDisabled(selected == 0);
        if (ImGui::Button("Read Selected"))
        {
            start_read(view, snapshots_folder, notify, message);
        }
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(view.scan.running || view.rows.empty());
    if (ImGui::Button("Select All"))
    {
        for (WebRow& row : view.rows)
        {
            row.selected = true;
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(view.scan.running || view.rows.empty());
    if (ImGui::Button("Export CSV..."))
    {
        export_csv(view, notify);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(view.scan.running || view.scan.folder.empty());
    if (ImGui::Button("Open Folder"))
    {
        std::vector<wchar_t> folder;
        if (utf8_to_wide(view.scan.folder, folder))
        {
            ShellExecuteW(nullptr, L"open", folder.data(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Close"))
    {
        view.open = false;
    }
    ImGui::End();
}

void web_view_test(WebView& view, const std::vector<DeviceReport>& reports, int port)
{
    web_view_open(view, reports);
    view.scan.port = port;
    snprintf(view.user.data(), view.user.size(), "admin");
    snprintf(view.password.data(), view.password.size(), "secret");
    for (WebRow& row : view.rows)
    {
        row.selected = true;
    }
}

void web_view_shutdown(WebView& view)
{
    web_scan_shutdown(view.scan);
    SecureZeroMemory(view.password.data(), view.password.size());
}

static void draw_rows(WebView& view, float height)
{
    const ThemeColors& colors = theme_colors();
    ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_SizingFixedFit;
    if (!ImGui::BeginTable("web", TABLE_COLUMNS, flags, ImVec2(0.0f, height)))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name");
    ImGui::TableSetupColumn("IP");
    ImGui::TableSetupColumn("I/O (Open / Limit)");
    ImGui::TableSetupColumn("I/O Max Seen");
    ImGui::TableSetupColumn("Messages (Open / Limit)");
    ImGui::TableSetupColumn("Uptime");
    ImGui::TableSetupColumn("CPU");
    ImGui::TableSetupColumn("Result", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < view.rows.size(); i++)
    {
        WebRow& row = view.rows[i];
        const WebConnections& found = row.result.connections;
        ImGui::PushID((int)i);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(view.scan.running);
        ImGui::Checkbox(row.result.name.empty() ? "##name" : row.result.name.c_str(),
                        &row.selected);
        ImGui::EndDisabled();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(row.result.ip.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(count_text(found.io_current, found.io_limit).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(
            found.io_max.valid ? std::to_string(found.io_max.value).c_str() : "-");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(count_text(found.message_current, found.message_limit).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(found.uptime.empty() ? "-" : found.uptime.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(found.cpu.empty() ? "-" : found.cpu.c_str());
        ImGui::TableNextColumn();
        std::string outcome = web_outcome_text(row.result.outcome);
        if (!row.result.error.empty())
        {
            outcome += ": " + row.result.error;
        }
        ImU32 color = row.result.outcome == WebOutcome::OK         ? colors.ok
                      : row.result.outcome == WebOutcome::NOT_READ ? colors.hint
                                                                   : colors.warning;
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(outcome.c_str());
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::EndTable();
}

static void start_read(WebView& view, const std::string& snapshots_folder, HWND notify,
                       UINT message)
{
    view.scan.results.clear();
    for (const WebRow& row : view.rows)
    {
        if (row.selected)
        {
            WebResult result;
            result.name = row.result.name;
            result.ip = row.result.ip;
            view.scan.results.push_back(result);
        }
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    char folder[48];
    snprintf(folder, sizeof(folder), "%04d-%02d-%02d_%02d%02d%02d_web\\", now.wYear, now.wMonth,
             now.wDay, now.wHour, now.wMinute, now.wSecond);
    view.scan.folder = snapshots_folder + folder;
    view.scan.user = view.user.data();
    view.scan.password = view.password.data();
    view.status.clear();
    if (!web_scan_start(view.scan, notify, message))
    {
        view.status = "Couldn't start (see enip-scan.log).";
    }
}

// Asks where, then saves every adapter in the window with its last result.
static void export_csv(WebView& view, HWND owner)
{
    wchar_t path[MAX_PATH] = L"connections.csv";
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = L"CSV files\0*.csv\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrTitle = L"Export CSV";
    dialog.lpstrDefExt = L"csv";
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dialog))
    {
        return; // cancelled
    }
    std::vector<WebResult> results;
    for (const WebRow& row : view.rows)
    {
        results.push_back(row.result);
    }
    std::string name;
    bool saved = utf8_from_wide(path, name) && file_write_all(name, web_scan_csv(results));
    view.status = saved ? "Exported to " + name
                        : "Couldn't save the CSV. Is it open in Excel? (see enip-scan.log)";
}

static std::string count_text(const ReadValue& current, const ReadValue& limit)
{
    if (!current.valid)
    {
        return "-";
    }
    return std::to_string(current.value) + " / " +
           (limit.valid ? std::to_string(limit.value) : "?");
}
