#pragma once

#include "imgui.h"

// Matsuri's colours (dev-standards themes/matsuri.md): navy, warm cream text, a vermilion
// accent, a colour for every tool, and faint shippo rings behind the panels. The font stays
// Segoe UI: Matsuri's textbook font makes 1, l and I hard to tell apart in tag names.

enum
{
    TOOL_VERMILION,
    TOOL_MARIGOLD,
    TOOL_LEMON,
    TOOL_MINT,
    TOOL_TEAL,
    TOOL_BLUE,
    TOOL_LAVENDER,
    TOOL_COLOR_COUNT
};

struct ThemeColors
{
    ImVec4 dim;   // secondary text
    ImVec4 ok;    // mint: healthy
    ImVec4 fault; // vermilion: something is wrong
    ImU32 accent;
};

// Sets Dear ImGui's style at this monitor scale.
void theme_apply(float dpi_scale);

const ThemeColors& theme_colors();

// The canvas behind the panels, with its pattern.
void theme_draw_canvas(ImDrawList* draw, ImVec2 min, ImVec2 max, float dpi_scale);

// A flat toolbar button in its own colour: filled while active, else only under the mouse.
bool theme_tool_button(const char* label, int tool_color, bool active, const char* tooltip);

// The space between toolbar groups, with a thin line in it. Continues the same line.
void theme_tool_gap(void);
