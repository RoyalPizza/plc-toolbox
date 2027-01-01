#pragma once

#include "imgui.h"

// Matsuri (dev-standards themes/matsuri.md): navy, warm cream text, a vermilion accent and the
// shippo pattern, plus this app's status and tool colours.

struct ThemeColors
{
    ImU32 viewer = 0; // behind the content, under the pattern
    ImU32 panel = 0;  // cards floating on the pattern
    ImU32 border = 0;
    ImU32 accent = 0; // vermilion: the title, focus
    ImU32 text = 0;
    ImU32 text_disabled = 0;
    ImU32 hint = 0;
    ImU32 shadow = 0; // under cards
    ImU32 window_button_hover = 0;
    ImU32 close_button_hover = 0;
    ImU32 ok = 0;        // mint: healthy
    ImU32 fault = 0;     // vermilion: something is wrong
    ImU32 warning = 0;   // marigold: worth checking
    ImU32 tool_open = 0; // toolbar icons, one colour each
    ImU32 tool_card = 0;
    ImU32 tool_reload = 0;
    ImU32 tool_copy = 0;
    ImU32 tool_scan = 0;
    ImU32 tool_guide = 0;
};

// Sets Dear ImGui's style for Matsuri at this monitor scale.
void theme_apply(float dpi_scale);

const ThemeColors& theme_colors();

// Draws the shippo pattern into the rectangle (screen pixels), anchored to its top-left corner.
void theme_draw_pattern(ImDrawList* draw, ImVec2 min, ImVec2 max, float dpi_scale);
