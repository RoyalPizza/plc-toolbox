#pragma once

#include "imgui.h"

// Matsuri's colours (dev-standards themes/matsuri.md): navy, warm cream text, a vermilion
// accent. Same as enip-scan, and like it without the Japanese pattern and title.

struct ThemeColors
{
    ImVec4 dim;   // secondary text
    ImVec4 ok;    // mint: healthy
    ImVec4 fault; // vermilion: something is wrong
};

// Sets Dear ImGui's style at this monitor scale.
void theme_apply(float dpi_scale);

const ThemeColors& theme_colors();
