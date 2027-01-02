#include "gui/text_table.hpp"

#include <cstring>

constexpr float MAX_TOOLTIP_WIDTH = 700.0f; // at 100%

static bool passes(const TextRow& row, const std::string& filter);
static std::string lower(std::string text);
static std::string csv_cell(const std::string& text);

void text_table_draw(const char* id, const TextTable& table, const char* filter, float dpi_scale)
{
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                      ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_NoSavedSettings;
    if (!ImGui::BeginTable(id, (int)table.headers.size(), FLAGS))
    {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    for (size_t i = 0; i < table.headers.size(); i++)
    {
        ImGui::TableSetupColumn(table.headers[i], ImGuiTableColumnFlags_WidthStretch,
                                table.widths[i]);
    }
    ImGui::TableHeadersRow();
    std::string wanted = lower(filter);
    for (const TextRow& row : table.rows)
    {
        if (!passes(row, wanted))
        {
            continue;
        }
        ImGui::TableNextRow();
        for (size_t i = 0; i < row.cells.size(); i++)
        {
            ImGui::TableNextColumn();
            const char* text = row.cells[i].c_str();
            float room = ImGui::GetContentRegionAvail().x;
            bool colored = i == 0 && row.color != 0;
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  colored ? row.color : ImGui::GetColorU32(ImGuiCol_Text));
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
            if (ImGui::CalcTextSize(text).x > room &&
                ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && ImGui::BeginTooltip())
            {
                ImGui::PushTextWrapPos(MAX_TOOLTIP_WIDTH * dpi_scale);
                ImGui::TextUnformatted(text);
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
    }
    ImGui::EndTable();
}

std::string text_table_text(const TextTable& table, const char* filter, char separator)
{
    TextRow headers;
    for (const char* header : table.headers)
    {
        headers.cells.push_back(header);
    }
    std::string wanted = lower(filter);
    std::string text;
    for (size_t i = 0; i <= table.rows.size(); i++)
    {
        const TextRow& row = i == 0 ? headers : table.rows[i - 1];
        if (i > 0 && !passes(row, wanted))
        {
            continue;
        }
        for (size_t c = 0; c < row.cells.size(); c++)
        {
            text += c > 0 ? std::string(1, separator) : "";
            text += separator == ',' ? csv_cell(row.cells[c]) : row.cells[c];
        }
        text += "\r\n";
    }
    return text;
}

// Quoted, and a name can't turn into a formula in Excel.
static std::string csv_cell(const std::string& text)
{
    bool formula = !text.empty() && strchr("=+-@", text[0]) != nullptr;
    std::string cell = formula ? "\"'" : "\"";
    for (char letter : text)
    {
        cell += letter == '"' ? "\"\"" : std::string(1, letter);
    }
    return cell + "\"";
}

static bool passes(const TextRow& row, const std::string& filter)
{
    std::string all;
    for (const std::string& cell : row.cells)
    {
        all += cell + " ";
    }
    return lower(all).find(filter) != std::string::npos;
}

static std::string lower(std::string text)
{
    for (char& c : text)
    {
        c = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    return text;
}
