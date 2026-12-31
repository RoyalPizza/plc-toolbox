#pragma once

#include <string>
#include <vector>

// The panel guide (docs/guide.md), read into parts the Guide page can draw and search. Knows only
// the Markdown that file uses: ## headings, paragraphs, lists and tables.

enum class GuideBlockType
{
    PARAGRAPH,
    ITEM, // a list line, with its bullet or number in marker
    TABLE,
};

struct GuideBlock
{
    GuideBlockType type = GuideBlockType::PARAGRAPH;
    std::string marker;
    std::string text;
    std::vector<std::vector<std::string>> rows; // the first is the header
};

struct GuideSection
{
    std::string title; // "" for the text before the first heading
    std::vector<GuideBlock> blocks;
};

struct Guide
{
    std::vector<GuideSection> sections;
};

void guide_parse(const std::string& markdown, Guide& out);

// The parts that have every word of search, in any case. A section whose title has them all is
// kept whole; in a table only the matching rows are. An empty search keeps everything.
void guide_filter(const Guide& guide, const std::string& search, Guide& out);
