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
static bool begin_tab(const CardView& view, const char* name);
static bool draw_card_picker(const CardReport& report, std::string& picked);
static std::string card_label(const std::string& card);
static void draw_files(const CardView& view);
static bool draw_node(const CardReport& report, const CardNode& node);
static void draw_versions(CardView& view);
static std::string versions_text(const CardView& view);
static void draw_text_file(const char* id, const std::string& text, const char* missing);
static void cell(const std::string& text);
static void colored_cell(const char* text, Severity severity);

void card_view_set(CardView& view, const CardReport& report)
{
    view.report = report;
    card_tree_build(view.report, view.tree);
    view.versions.clear();
    view.versions_searched = false;
}

void card_view_search_versions(CardView& view)
{
    version_search(view.report, view.versions, view.versions_skipped);
    view.versions_searched = true;
}

bool card_view_draw(CardView& view, float dpi_scale, std::string& picked)
{
    const CardReport& report = view.report;
    bool changed = draw_card_picker(report, picked);
    draw_facts(report, dpi_scale);
    ImGui::Separator();
    draw_findings(report, dpi_scale);
    if (ImGui::BeginTabBar("details"))
    {
        if (begin_tab(view, "Set to Load"))
        {
            draw_items(report);
            ImGui::EndTabItem();
        }
        if (begin_tab(view, "Last Load"))
        {
            draw_results(report);
            ImGui::EndTabItem();
        }
        if (begin_tab(view, "Files"))
        {
            draw_files(view);
            ImGui::EndTabItem();
        }
        if (begin_tab(view, "Versions"))
        {
            draw_versions(view);
            ImGui::EndTabItem();
        }
        if (begin_tab(view, "SDCARD.INI"))
        {
            draw_text_file("ini", report.ini_text, "This card has no SDCARD.INI.");
            ImGui::EndTabItem();
        }
        if (begin_tab(view, "SDCARD.RDY"))
        {
            draw_text_file("rdy", report.result_text, "This card has no SDCARD.RDY.");
            ImGui::EndTabItem();
        }
        view.open_tab.clear();
        ImGui::EndTabBar();
    }
    return changed;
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

static bool begin_tab(const CardView& view, const char* name)
{
    return ImGui::BeginTabItem(name, nullptr,
                               view.open_tab == name ? ImGuiTabItemFlags_SetSelected
                                                     : ImGuiTabItemFlags_None);
}

// Only when the opened folder holds more than one card.
static bool draw_card_picker(const CardReport& report, std::string& picked)
{
    if (report.cards.size() < 2)
    {
        return false;
    }
    bool changed = false;
    ImGui::SetCursorPosX(ImGui::GetStyle().CellPadding.x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme_colors().warning),
                       "This folder holds %d cards. Showing", (int)report.cards.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-ImGui::GetStyle().CellPadding.x);
    if (ImGui::BeginCombo("##card", card_label(report.base).c_str()))
    {
        for (const std::string& card : report.cards)
        {
            if (ImGui::Selectable(card_label(card).c_str(), card == report.base) &&
                card != report.base)
            {
                picked = card;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

static std::string card_label(const std::string& card)
{
    return card.empty() ? "The opened folder itself" : card.substr(0, card.size() - 1);
}

static void draw_files(const CardView& view)
{
    if (!ImGui::BeginTable("files", 4, LIST_FLAGS))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("What it is", ImGuiTableColumnFlags_WidthStretch, 4.0f);
    ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthStretch, 0.7f);
    ImGui::TableSetupColumn("Changed", ImGuiTableColumnFlags_WidthStretch, 1.1f);
    ImGui::TableHeadersRow();
    int depth = 0; // of the open folders around the current row
    size_t i = 0;
    while (i < view.tree.size())
    {
        const CardNode& node = view.tree[i];
        while (depth > node.depth)
        {
            ImGui::TreePop();
            depth--;
        }
        ImGui::PushID((int)i);
        bool open = draw_node(view.report, node);
        ImGui::PopID();
        if (node.file < 0 && open)
        {
            ImGui::TreePush(node.name.c_str());
            depth++;
            i++;
        }
        else
        {
            i = (size_t)node.next;
        }
    }
    while (depth > 0)
    {
        ImGui::TreePop();
        depth--;
    }
    ImGui::EndTable();
}

// One row. Returns true if it is an open folder.
static bool draw_node(const CardReport& report, const CardNode& node)
{
    constexpr ImGuiTreeNodeFlags FOLDER = ImGuiTreeNodeFlags_DefaultOpen |
                                          ImGuiTreeNodeFlags_NoTreePushOnOpen |
                                          ImGuiTreeNodeFlags_SpanAllColumns;
    constexpr ImGuiTreeNodeFlags LEAF = ImGuiTreeNodeFlags_Leaf |
                                        ImGuiTreeNodeFlags_SpanAllColumns |
                                        ImGuiTreeNodeFlags_NoTreePushOnOpen;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    bool folder = node.file < 0;
    ImGui::PushStyleColor(ImGuiCol_Text, folder ? theme_colors().warning : theme_colors().text);
    bool open = ImGui::TreeNodeEx("node", folder ? FOLDER : LEAF, "%s", node.name.c_str());
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", node.name.c_str());

    ImGui::TableNextColumn();
    switch (node.certainty)
    {
        case Certainty::MANUAL:
            ImGui::TextWrapped("%s", node.purpose.c_str());
            break;
        case Certainty::LIKELY:
            ImGui::TextWrapped("Probably: %s", node.purpose.c_str());
            break;
        case Certainty::UNKNOWN:
            ImGui::TextDisabled("Not known");
            break;
    }
    if (folder)
    {
        cell("");
        cell("");
        return open;
    }
    cell(card_size_text(report.files[(size_t)node.file].size));
    cell(card_time_text(report.files[(size_t)node.file].write_time));
    return false;
}

static void draw_versions(CardView& view)
{
    ImGui::SetCursorPosX(ImGui::GetStyle().CellPadding.x);
    if (ImGui::Button("Search for Versions"))
    {
        card_view_search_versions(view);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(view.versions.empty());
    if (ImGui::Button("Copy List"))
    {
        ImGui::SetClipboardText(versions_text(view).c_str());
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (!view.versions_searched)
    {
        ImGui::TextWrapped(
            "Looks inside every file for text like 3.8.1.58. ABB doesn't say where a "
            "program keeps the firmware version it was made for, so it may not be "
            "there.");
        return;
    }
    ImGui::TextWrapped("%d found. %d files skipped: packed, too big or unreadable.",
                       (int)view.versions.size(), view.versions_skipped);
    if (!ImGui::BeginTable("versions", 5, LIST_FLAGS))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Found", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Times", ImGuiTableColumnFlags_WidthStretch, 0.5f);
    ImGui::TableSetupColumn("What it might be", ImGuiTableColumnFlags_WidthStretch, 2.4f);
    ImGui::TableSetupColumn("Text around it", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableHeadersRow();
    for (const VersionHit& hit : view.versions)
    {
        const std::string& path = view.report.files[(size_t)hit.file].path;
        ImGui::TableNextRow();
        cell(hit.version);
        cell(std::to_string(hit.count));
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", hit.hint.c_str());
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", hit.around.c_str());
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", path.c_str());
    }
    ImGui::EndTable();
}

static std::string versions_text(const CardView& view)
{
    std::string text = "Versions found in " + view.report.name + "\r\n";
    for (const VersionHit& hit : view.versions)
    {
        text += hit.version + "  x" + std::to_string(hit.count) + "  " +
                view.report.files[(size_t)hit.file].path + "  [" + hit.around + "]\r\n";
    }
    text += std::to_string(view.versions_skipped) + " files skipped\r\n";
    return text;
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
