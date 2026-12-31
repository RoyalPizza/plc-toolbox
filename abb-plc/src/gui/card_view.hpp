#pragma once

#include "card.hpp"
#include "card_tree.hpp"
#include "version_search.hpp"

#include "imgui.h"

#include <string>
#include <vector>

// The open card and what the page has worked out about it.
struct CardView
{
    CardReport report;
    std::vector<CardNode> tree;
    std::vector<VersionHit> versions;
    int versions_skipped = 0;
    bool versions_searched = false;
    std::string open_tab; // the detail tab to show on the next frame, or ""
};

// Shows this report from now on.
void card_view_set(CardView& view, const CardReport& report);

void card_view_search_versions(CardView& view);

// The SD Card page: the overview and the findings on top, the details in tabs under them.
// Returns true if another card in the same folder was picked, with its folder in picked.
bool card_view_draw(CardView& view, float dpi_scale, std::string& picked);

// The colour a severity is shown in.
ImU32 card_view_severity_color(Severity severity);
