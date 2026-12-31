#pragma once

#include "guide.hpp"

#include <array>
#include <string>

// The Guide page: the panel guide with a search box and a list of its sections.
struct GuideView
{
    Guide guide;
    Guide shown;           // what the search leaves
    bool filtered = false; // shown is up to date
    std::array<char, 128> search = {};
    int jump_to = -1; // the section to scroll to on this frame
};

void guide_view_draw(GuideView& view, float dpi_scale);

// Puts text in the search box.
void guide_view_search(GuideView& view, const std::string& text);
