#pragma once

#include "imgui.h"

// Matsuri's colours (dev-standards themes/matsuri.md): navy, warm cream text, a vermilion
// accent, a faint network grid behind the content (not Matsuri's Japanese shippo: this tool
// isn't Japanese-themed). Plus the status colours this app needs.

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
    ImU32 ok = 0;         // mint: healthy
    ImU32 fault = 0;      // vermilion red: something is wrong
    ImU32 warning = 0;    // marigold: recent errors, waiting for data
    ImU32 fault_row = 0;  // the background of a row with a problem
    ImU32 ring_badge = 0; // teal: marks ring ports
    ImU32 dark_text = 0;  // text on a bright badge
};

// Sets Dear ImGui's style for Matsuri at this monitor scale.
void theme_apply(float dpi_scale);

const ThemeColors& theme_colors();

// Draws the network grid into the rectangle (screen pixels), anchored to its top-left corner.
void theme_draw_pattern(ImDrawList* draw, ImVec2 min, ImVec2 max, float dpi_scale);
