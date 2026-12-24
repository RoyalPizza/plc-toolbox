#include "theme.hpp"

#include <cstdint>

// Matsuri, 0xRRGGBB (themes/matsuri.md).
constexpr uint32_t WINDOW = 0x1E2235;
constexpr uint32_t PANEL = 0x262B42;
constexpr uint32_t TITLE_BAR = 0x161A2B;
constexpr uint32_t FRAME = 0x323856;
constexpr uint32_t FRAME_HOVER = 0x3D4466;
constexpr uint32_t BORDER = 0x3A4062;
constexpr uint32_t TEXT = 0xF6EEDF;
constexpr uint32_t TEXT_DISABLED = 0x8D93B0;
constexpr uint32_t ACCENT = 0xFF5A3C;
constexpr uint32_t ACCENT_SOFT = 0x5B3048;
constexpr uint32_t TAB = 0x363D63;
constexpr uint32_t TAB_SELECTED = 0x505A8F;
constexpr float ROUNDING = 8.0f;

// Status colours from Matsuri's lantern sequence.
constexpr uint32_t OK_COLOR = 0x6BD68A;    // mint green
constexpr uint32_t FAULT_COLOR = 0xFF5A3C; // vermilion

constexpr uint32_t CANVAS = 0x2A2F4A;
constexpr uint32_t PATTERN = 0x353B5C;     // the rings
constexpr uint32_t PATTERN_DOT = 0xFFB627; // the dots between them
constexpr float PATTERN_STEP = 30.0f;
constexpr uint32_t TOOL_COLORS[TOOL_COLOR_COUNT] = { 0xFF5A3C, 0xFFB627, 0xFFE14D, 0x6BD68A,
                                                     0x35C9C9, 0x5B8DEF, 0xB57BFF };
constexpr float TOOL_GAP = 24.0f;

constexpr float FRAME_PADDING_X = 8.0f;
constexpr float FRAME_PADDING_Y = 5.0f;
constexpr float ITEM_SPACING_X = 8.0f;
constexpr float ITEM_SPACING_Y = 6.0f;
constexpr float WINDOW_PADDING = 14.0f;
constexpr float CELL_PADDING_X = 8.0f;
constexpr float CELL_PADDING_Y = 4.0f;
constexpr float MODAL_DIM = 0.35f;
constexpr float SCROLLBAR_GRAB_MIX = 0.3f; // from the border colour toward disabled text

static ThemeColors colors;

static ImVec4 rgb(uint32_t value);
static ImVec4 mix(ImVec4 a, ImVec4 b, float t);

void theme_apply(float dpi_scale)
{
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle(); // sizes are scaled into the style: start fresh so they never compound
    ImGui::StyleColorsDark();

    style.WindowRounding = 0.0f;
    style.ChildRounding = ROUNDING;
    style.FrameRounding = ROUNDING;
    style.PopupRounding = ROUNDING;
    style.GrabRounding = ROUNDING;
    style.TabRounding = ROUNDING;
    style.ScrollbarRounding = ROUNDING;
    style.FramePadding = ImVec2(FRAME_PADDING_X, FRAME_PADDING_Y);
    style.ItemSpacing = ImVec2(ITEM_SPACING_X, ITEM_SPACING_Y);
    style.WindowPadding = ImVec2(WINDOW_PADDING, WINDOW_PADDING);
    style.CellPadding = ImVec2(CELL_PADDING_X, CELL_PADDING_Y);
    style.FrameBorderSize = 0.0f; // dark fields need no edge
    style.PopupBorderSize = 1.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.TabBorderSize = 0.0f;

    ImVec4* set = style.Colors;
    ImVec4 accent = rgb(ACCENT);
    ImVec4 soft = rgb(ACCENT_SOFT);
    ImVec4 frame = rgb(FRAME);
    ImVec4 hover = rgb(FRAME_HOVER);
    ImVec4 border = rgb(BORDER);
    ImVec4 window = rgb(WINDOW);
    ImVec4 panel = rgb(PANEL);
    ImVec4 none = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

    set[ImGuiCol_Text] = rgb(TEXT);
    set[ImGuiCol_TextDisabled] = rgb(TEXT_DISABLED);
    set[ImGuiCol_WindowBg] = window;
    set[ImGuiCol_ChildBg] = panel;
    set[ImGuiCol_PopupBg] = panel;
    set[ImGuiCol_Border] = border;
    set[ImGuiCol_BorderShadow] = none;
    set[ImGuiCol_FrameBg] = frame;
    set[ImGuiCol_FrameBgHovered] = hover;
    set[ImGuiCol_FrameBgActive] = hover;
    set[ImGuiCol_TitleBg] = window;
    set[ImGuiCol_TitleBgActive] = window;
    set[ImGuiCol_TitleBgCollapsed] = window;
    set[ImGuiCol_MenuBarBg] = rgb(TITLE_BAR);
    set[ImGuiCol_ScrollbarBg] = none;
    set[ImGuiCol_ScrollbarGrab] = mix(border, rgb(TEXT_DISABLED), SCROLLBAR_GRAB_MIX);
    set[ImGuiCol_ScrollbarGrabHovered] = rgb(TEXT_DISABLED);
    set[ImGuiCol_ScrollbarGrabActive] = accent;
    set[ImGuiCol_CheckMark] = accent;
    set[ImGuiCol_SliderGrab] = accent;
    set[ImGuiCol_SliderGrabActive] = accent;
    set[ImGuiCol_Button] = frame;
    set[ImGuiCol_ButtonHovered] = hover;
    set[ImGuiCol_ButtonActive] = soft;
    set[ImGuiCol_Header] = soft;
    set[ImGuiCol_HeaderHovered] = hover;
    set[ImGuiCol_HeaderActive] = soft;
    set[ImGuiCol_Separator] = border;
    set[ImGuiCol_SeparatorHovered] = accent;
    set[ImGuiCol_SeparatorActive] = accent;
    set[ImGuiCol_ResizeGrip] = none;
    set[ImGuiCol_InputTextCursor] = rgb(TEXT);
    set[ImGuiCol_Tab] = rgb(TAB);
    set[ImGuiCol_TabHovered] = rgb(TAB_SELECTED);
    set[ImGuiCol_TabSelected] = rgb(TAB_SELECTED);
    set[ImGuiCol_TabSelectedOverline] = accent;
    set[ImGuiCol_TabDimmed] = rgb(TAB);
    set[ImGuiCol_TabDimmedSelected] = rgb(TAB_SELECTED);
    set[ImGuiCol_TabDimmedSelectedOverline] = accent;
    set[ImGuiCol_TableHeaderBg] = rgb(TAB);
    set[ImGuiCol_TableBorderStrong] = border;
    set[ImGuiCol_TableBorderLight] = border;
    set[ImGuiCol_TableRowBg] = none;
    set[ImGuiCol_TableRowBgAlt] = ImVec4(1.0f, 1.0f, 1.0f, 0.025f);
    set[ImGuiCol_TextLink] = accent;
    set[ImGuiCol_TextSelectedBg] = soft;
    set[ImGuiCol_DragDropTarget] = accent;
    set[ImGuiCol_NavCursor] = accent;
    set[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, MODAL_DIM);

    colors.dim = rgb(TEXT_DISABLED);
    colors.ok = rgb(OK_COLOR);
    colors.fault = rgb(FAULT_COLOR);
    colors.accent = ImGui::ColorConvertFloat4ToU32(accent);

    style.ScaleAllSizes(dpi_scale);
    style.FontScaleDpi = dpi_scale;
}

const ThemeColors& theme_colors()
{
    return colors;
}

void theme_draw_canvas(ImDrawList* draw, ImVec2 min, ImVec2 max, float dpi_scale)
{
    ImU32 ring = ImGui::ColorConvertFloat4ToU32(rgb(PATTERN));
    ImU32 dot = ImGui::ColorConvertFloat4ToU32(rgb(PATTERN_DOT));
    float step = PATTERN_STEP * dpi_scale;
    int columns = (int)((max.x - min.x) / step) + 2;
    int rows = (int)((max.y - min.y) / step) + 2;

    draw->PushClipRect(min, max, true);
    draw->AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(rgb(CANVAS)));
    for (int j = -1; j <= rows; j++)
    {
        for (int i = -1; i <= columns; i++)
        {
            ImVec2 center(min.x + (float)i * step, min.y + (float)j * step);
            if ((i + j) % 2 == 0)
            {
                draw->AddCircle(center, step, ring, 0, 1.5f * dpi_scale);
            }
            else
            {
                draw->AddCircleFilled(center, 2.5f * dpi_scale, dot);
            }
        }
    }
    draw->PopClipRect();
}

bool theme_tool_button(const char* label, int tool_color, bool active, const char* tooltip)
{
    ImVec4 color = rgb(TOOL_COLORS[tool_color]);
    ImGui::PushStyleColor(ImGuiCol_Button, active ? color : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? color : rgb(FRAME_HOVER));
    ImGui::PushStyleColor(ImGuiCol_Text, active ? rgb(WINDOW) : color);
    bool pressed = ImGui::Button(label);
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("%s", tooltip);
    }
    return pressed;
}

void theme_tool_gap(void)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    float gap = TOOL_GAP * style.FontScaleDpi;
    ImGui::SameLine(0.0f, gap);
    ImVec2 at = ImGui::GetCursorScreenPos();
    float x = (float)(int)(at.x - gap / 2.0f) + 0.5f;
    ImGui::GetWindowDrawList()->AddLine(
        ImVec2(x, at.y + style.FramePadding.y),
        ImVec2(x, at.y + ImGui::GetFrameHeight() - style.FramePadding.y),
        ImGui::GetColorU32(ImGuiCol_Separator));
}

static ImVec4 rgb(uint32_t value)
{
    return ImVec4((float)((value >> 16) & 0xFF) / 255.0f, (float)((value >> 8) & 0xFF) / 255.0f,
                  (float)(value & 0xFF) / 255.0f, 1.0f);
}

static ImVec4 mix(ImVec4 a, ImVec4 b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1.0f);
}
