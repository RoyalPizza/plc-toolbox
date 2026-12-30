#pragma once

#include "card.hpp"

#include "imgui.h"

// The SD Card page: the overview and the findings on top, the details in tabs under them.
void card_view_draw(const CardReport& report, float dpi_scale);

// The colour a severity is shown in.
ImU32 card_view_severity_color(Severity severity);
