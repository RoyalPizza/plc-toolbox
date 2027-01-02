#pragma once

#include "imgui.h"

#include <string>
#include <vector>

// A plain table: what the pages beside the device table show, copy and save.

struct TextRow
{
    std::vector<std::string> cells;
    ImU32 color = 0; // of the first cell, 0 for ordinary text
};

struct TextTable
{
    std::vector<const char*> headers;
    std::vector<float> widths; // against each other
    std::vector<TextRow> rows;
};

// Only rows with the filter somewhere in them, whatever its case.
void text_table_draw(const char* id, const TextTable& table, const char* filter, float dpi_scale);

// The same rows, tab-separated or as CSV.
std::string text_table_text(const TextTable& table, const char* filter, char separator);
