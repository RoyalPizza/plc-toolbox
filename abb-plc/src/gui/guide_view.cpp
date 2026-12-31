#include "gui/guide_view.hpp"

#include "gui/theme.hpp"

#include "imgui.h"

#include <cstdio>

constexpr float LIST_WIDTH = 300.0f; // at 100%
constexpr float FIRST_COLUMN = 210.0f;
constexpr float DIAL_COLUMN = 125.0f; // both dials in the three-column tables
constexpr float TITLE_SCALE = 1.2f;

static void draw_section_list(GuideView& view, float dpi_scale);
static void draw_section(const GuideSection& section, int index, float dpi_scale);
static void draw_table(const GuideBlock& table, int id, float dpi_scale);

void guide_view_draw(GuideView& view, float dpi_scale)
{
    if (!view.filtered)
    {
        guide_filter(view.guide, view.search.data(), view.shown);
        view.filtered = true;
    }
    draw_section_list(view, dpi_scale);
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ImGui::GetStyle().ItemSpacing.x * 2.0f, 0.0f));
    ImGui::BeginChild("text", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    if (view.shown.sections.empty())
    {
        ImGui::TextDisabled("Nothing found. Try one word, such as a light or a module.");
    }
    for (int i = 0; i < (int)view.shown.sections.size(); i++)
    {
        if (i == view.jump_to)
        {
            ImGui::SetScrollHereY(0.0f);
            view.jump_to = -1;
        }
        draw_section(view.shown.sections[(size_t)i], i, dpi_scale);
    }
    ImGui::EndChild();
}

void guide_view_search(GuideView& view, const std::string& text)
{
    snprintf(view.search.data(), view.search.size(), "%s", text.c_str());
    view.filtered = false;
}

static void draw_section_list(GuideView& view, float dpi_scale)
{
    ImGui::BeginChild("sections", ImVec2(LIST_WIDTH * dpi_scale, 0.0f));
    ImGui::Spacing();
    float gap = ImGui::GetStyle().ItemSpacing.x;
    ImGui::Indent(gap);
    ImGui::SetNextItemWidth(-gap);
    if (ImGui::InputTextWithHint("##search", "Search: dials, STA2, Mod 01...", view.search.data(),
                                 view.search.size()))
    {
        view.filtered = false;
    }
    for (int i = 0; i < (int)view.shown.sections.size(); i++)
    {
        const std::string& title = view.shown.sections[(size_t)i].title;
        ImGui::PushID(i);
        if (!title.empty() && ImGui::Selectable(title.c_str()))
        {
            view.jump_to = i;
        }
        ImGui::PopID();
    }
    ImGui::Unindent(gap);
    ImGui::EndChild();
}

static void draw_section(const GuideSection& section, int index, float dpi_scale)
{
    ImGui::PushID(index);
    ImGui::Spacing();
    if (!section.title.empty())
    {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * TITLE_SCALE);
        ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().warning);
        ImGui::TextUnformatted(section.title.c_str());
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }
    for (int i = 0; i < (int)section.blocks.size(); i++)
    {
        const GuideBlock& block = section.blocks[(size_t)i];
        switch (block.type)
        {
            case GuideBlockType::PARAGRAPH:
                ImGui::TextWrapped("%s", block.text.c_str());
                break;

            case GuideBlockType::ITEM:
                ImGui::TextDisabled("%s", block.marker.c_str());
                ImGui::SameLine();
                ImGui::TextWrapped("%s", block.text.c_str());
                break;

            case GuideBlockType::TABLE:
                draw_table(block, i, dpi_scale);
                break;
        }
    }
    ImGui::Spacing();
    ImGui::PopID();
}

static void draw_table(const GuideBlock& table, int id, float dpi_scale)
{
    constexpr ImGuiTableFlags FLAGS =
        ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_NoSavedSettings;
    int columns = (int)table.rows.front().size();
    ImGui::PushID(id);
    if (ImGui::BeginTable("table", columns, FLAGS))
    {
        // The last column explains, so it gets the room.
        float width = (columns > 2 ? DIAL_COLUMN : FIRST_COLUMN) * dpi_scale;
        for (int i = 0; i < columns; i++)
        {
            bool last = i == columns - 1;
            ImGui::TableSetupColumn(table.rows.front()[(size_t)i].c_str(),
                                    last ? ImGuiTableColumnFlags_WidthStretch
                                         : ImGuiTableColumnFlags_WidthFixed,
                                    last ? 0.0f : width);
        }
        ImGui::TableHeadersRow();
        for (size_t row = 1; row < table.rows.size(); row++)
        {
            ImGui::TableNextRow();
            for (const std::string& cell : table.rows[row])
            {
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", cell.c_str());
            }
        }
        ImGui::EndTable();
    }
    ImGui::PopID();
}
