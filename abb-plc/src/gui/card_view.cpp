#include "gui/card_view.hpp"

#include "gui/theme.hpp"

constexpr float LABEL_WIDTH = 170.0f; // at 100%
constexpr float SEVERITY_WIDTH = 95.0f;
constexpr ImGuiTableFlags LIST_FLAGS = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                       ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX |
                                       ImGuiTableFlags_ScrollY;

static void draw_facts(const CardReport& report, float dpi_scale);
static void draw_findings(const CardReport& report, float dpi_scale);
static void draw_items(const CardReport& report);
static void draw_results(const CardReport& report);
static void draw_files(const CardReport& report);
static void draw_text_file(const char* id, const std::string& text, const char* missing);
static void cell(const std::string& text);
static void colored_cell(const char* text, Severity severity);

void card_view_draw(const CardReport& report, float dpi_scale)
{
    draw_facts(report, dpi_scale);
    ImGui::Separator();
    draw_findings(report, dpi_scale);
    if (!ImGui::BeginTabBar("details"))
    {
        return;
    }
    if (ImGui::BeginTabItem("Set to Load"))
    {
        draw_items(report);
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Last Load"))
    {
        draw_results(report);
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Files"))
    {
        draw_files(report);
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("SDCARD.INI"))
    {
        draw_text_file("ini", report.ini_text, "This card has no SDCARD.INI.");
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("SDCARD.RDY"))
    {
        draw_text_file("rdy", report.result_text, "This card has no SDCARD.RDY.");
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

ImU32 card_view_severity_color(Severity severity)
{
    const ThemeColors& colors = theme_colors();
    switch (severity)
    {
        case Severity::PROBLEM:
            return colors.fault;
        case Severity::WARNING:
            return colors.warning;
        case Severity::INFO:
            return colors.hint;
        case Severity::OK:
            return colors.ok;
    }
    return colors.text;
}

static void draw_facts(const CardReport& report, float dpi_scale)
{
    if (!ImGui::BeginTable("facts", 2, ImGuiTableFlags_PadOuterX))
    {
        return;
    }
    ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, LABEL_WIDTH * dpi_scale);
    ImGui::TableSetupColumn("value");
    for (const CardFact& fact : report.facts)
    {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", fact.label.c_str());
        ImGui::TableNextColumn();
        ImU32 color = fact.severity == Severity::INFO ? theme_colors().text
                                                      : card_view_severity_color(fact.severity);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextWrapped("%s", fact.value.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::EndTable();
}

static void draw_findings(const CardReport& report, float dpi_scale)
{
    if (!ImGui::BeginTable("findings", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX))
    {
        return;
    }
    ImGui::TableSetupColumn("severity", ImGuiTableColumnFlags_WidthFixed,
                            SEVERITY_WIDTH * dpi_scale);
    ImGui::TableSetupColumn("text");
    if (report.findings.empty())
    {
        ImGui::TableNextRow();
        colored_cell(card_severity_text(Severity::OK), Severity::OK);
        cell("Nothing wrong found on this card.");
    }
    for (const CardFinding& finding : report.findings)
    {
        ImGui::TableNextRow();
        colored_cell(card_severity_text(finding.severity), finding.severity);
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", finding.text.c_str());
    }
    ImGui::EndTable();
}

static void draw_items(const CardReport& report)
{
    if (!ImGui::BeginTable("items", 5, LIST_FLAGS))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("What", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Loads", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Version", ImGuiTableColumnFlags_WidthStretch, 0.8f);
    ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Path in SDCARD.INI", ImGuiTableColumnFlags_WidthStretch, 4.0f);
    ImGui::TableHeadersRow();
    for (const CardItem& item : report.items)
    {
        ImGui::TableNextRow();
        cell(item.name);
        cell(item.active ? card_mode_text(item.mode) : "no (switched off)");
        cell(item.version);
        if (!item.has_file)
        {
            cell("");
        }
        else if (item.file < 0)
        {
            colored_cell("missing", Severity::PROBLEM);
        }
        else
        {
            colored_cell(card_size_text(report.files[(size_t)item.file].size).c_str(),
                         Severity::OK);
        }
        cell(item.path);
    }
    ImGui::EndTable();
}

static void draw_results(const CardReport& report)
{
    if (report.results.empty())
    {
        ImGui::TextDisabled("  The PLC hasn't written a result to this card.");
        return;
    }
    if (!ImGui::BeginTable("results", 2, LIST_FLAGS))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("What", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Result from the PLC", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableHeadersRow();
    for (const CardResult& result : report.results)
    {
        ImGui::TableNextRow();
        cell(result.key);
        colored_cell(result.text.c_str(), result.severity);
    }
    ImGui::EndTable();
}

static void draw_files(const CardReport& report)
{
    if (!ImGui::BeginTable("files", 3, LIST_FLAGS))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, 5.0f);
    ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Changed", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin((int)report.files.size());
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
        {
            const CardFile& file = report.files[(size_t)i];
            ImGui::TableNextRow();
            cell(file.path);
            cell(card_size_text(file.size));
            cell(card_time_text(file.write_time));
        }
    }
    ImGui::EndTable();
}

static void draw_text_file(const char* id, const std::string& text, const char* missing)
{
    if (text.empty())
    {
        ImGui::TextDisabled("  %s", missing);
        return;
    }
    // Read-only, so ImGui never writes to the buffer; this way the text can be selected.
    ImGui::PushID(id);
    ImGui::InputTextMultiline("##text", (char*)text.c_str(), text.size() + 1, ImVec2(-1.0f, -1.0f),
                              ImGuiInputTextFlags_ReadOnly);
    ImGui::PopID();
}

static void cell(const std::string& text)
{
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(text.c_str());
}

static void colored_cell(const char* text, Severity severity)
{
    ImGui::TableNextColumn();
    ImGui::PushStyleColor(ImGuiCol_Text, card_view_severity_color(severity));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}
