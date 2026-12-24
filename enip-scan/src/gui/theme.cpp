#include "gui/theme.hpp"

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
constexpr uint32_t VIEWER = 0x2A2F4A;
constexpr uint32_t TAB = 0x363D63;
constexpr uint32_t TAB_SELECTED = 0x505A8F;
constexpr uint32_t HINT = 0xC9CCE0;
constexpr uint32_t PATTERN_COLOR = 0x353B5C;
constexpr uint32_t PATTERN_ACCENT = 0xFFB627;
constexpr uint8_t SHADOW_ALPHA = 140;
constexpr float ROUNDING = 8.0f;

// Status colours from Matsuri's lantern sequence.
constexpr uint32_t OK_COLOR = 0x6BD68A;      // mint green
constexpr uint32_t FAULT_COLOR = 0xFF5A3C;   // vermilion
constexpr uint32_t WARNING_COLOR = 0xFFB627; // marigold
constexpr uint32_t RING_COLOR = 0x35C9C9;    // teal
constexpr uint32_t FAULT_ROW = 0x4A2338;     // a dark red tint on the panel
constexpr uint32_t CLOSE_HOVER = 0xC42B1C;   // Windows' own red

constexpr float FRAME_PADDING_X = 8.0f;
constexpr float FRAME_PADDING_Y = 5.0f;
constexpr float ITEM_SPACING_X = 8.0f;
constexpr float ITEM_SPACING_Y = 6.0f;
constexpr float WINDOW_PADDING = 14.0f;
constexpr float CELL_PADDING_X = 8.0f;
constexpr float CELL_PADDING_Y = 4.0f;
constexpr uint8_t HOVER_ALPHA = 30;
constexpr float MODAL_DIM = 0.35f;
constexpr float SCROLLBAR_GRAB_MIX = 0.3f; // from the border colour toward disabled text

// The network grid, in pixels at 100%: node spacing, node radius, link width. Every fifth
// node is a gold "device", the rest plain junctions.
constexpr float GRID_STEP = 36.0f;
constexpr float GRID_NODE = 1.8f;
constexpr float GRID_DEVICE = 2.6f;
constexpr float GRID_LINE = 1.0f;
constexpr int GRID_DEVICE_EVERY = 7;
constexpr uint8_t GRID_LINE_ALPHA = 70;    // of the pattern colour, over the window colour
constexpr uint8_t GRID_DEVICE_ALPHA = 110; // the gold devices, kept dim

static ThemeColors colors;

static ImVec4 rgb(uint32_t value);
static ImU32 rgb_u32(uint32_t value);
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

    colors.viewer = rgb_u32(VIEWER);
    colors.panel = rgb_u32(PANEL);
    colors.border = rgb_u32(BORDER);
    colors.accent = rgb_u32(ACCENT);
    colors.text = rgb_u32(TEXT);
    colors.text_disabled = rgb_u32(TEXT_DISABLED);
    colors.hint = rgb_u32(HINT);
    colors.shadow = IM_COL32(0, 0, 0, SHADOW_ALPHA);
    colors.window_button_hover = IM_COL32(255, 255, 255, HOVER_ALPHA);
    colors.close_button_hover = rgb_u32(CLOSE_HOVER);
    colors.ok = rgb_u32(OK_COLOR);
    colors.fault = rgb_u32(FAULT_COLOR);
    colors.warning = rgb_u32(WARNING_COLOR);
    colors.fault_row = rgb_u32(FAULT_ROW);
    colors.ring_badge = rgb_u32(RING_COLOR);
    colors.dark_text = rgb_u32(WINDOW);

    style.ScaleAllSizes(dpi_scale);
    style.FontScaleDpi = dpi_scale;
}

const ThemeColors& theme_colors()
{
    return colors;
}

// Nodes on a square grid joined by thin links, like a network map, with a gold device now and
// then. Faint, so it never fights the tables.
void theme_draw_pattern(ImDrawList* draw, ImVec2 min, ImVec2 max, float dpi_scale)
{
    float step = GRID_STEP * dpi_scale;
    int columns = (int)((max.x - min.x) / step) + 2;
    int rows = (int)((max.y - min.y) / step) + 2;
    float line = GRID_LINE * dpi_scale;
    ImU32 link = (rgb_u32(PATTERN_COLOR) & ~IM_COL32_A_MASK) |
                 ((ImU32)GRID_LINE_ALPHA << IM_COL32_A_SHIFT);
    ImU32 device = (rgb_u32(PATTERN_ACCENT) & ~IM_COL32_A_MASK) |
                   ((ImU32)GRID_DEVICE_ALPHA << IM_COL32_A_SHIFT);
    draw->PushClipRect(min, max, true);
    for (int j = 0; j <= rows; j++)
    {
        float y = min.y + (float)j * step;
        draw->AddLine(ImVec2(min.x, y), ImVec2(max.x, y), link, line);
    }
    for (int i = 0; i <= columns; i++)
    {
        float x = min.x + (float)i * step;
        draw->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), link, line);
    }
    for (int j = 0; j <= rows; j++)
    {
        for (int i = 0; i <= columns; i++)
        {
            ImVec2 center(min.x + (float)i * step, min.y + (float)j * step);
            bool is_device = (i * 3 + j * 5) % GRID_DEVICE_EVERY == 0;
            draw->AddCircleFilled(center, (is_device ? GRID_DEVICE : GRID_NODE) * dpi_scale,
                                  is_device ? device : link);
        }
    }
    draw->PopClipRect();
}

static ImVec4 rgb(uint32_t value)
{
    return ImVec4((float)((value >> 16) & 0xFF) / 255.0f, (float)((value >> 8) & 0xFF) / 255.0f,
                  (float)(value & 0xFF) / 255.0f, 1.0f);
}

static ImU32 rgb_u32(uint32_t value)
{
    return IM_COL32((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF, 255);
}

static ImVec4 mix(ImVec4 a, ImVec4 b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1.0f);
}
