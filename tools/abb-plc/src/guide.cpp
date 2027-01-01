#include "guide.hpp"

#include "ini.hpp"

#include <cctype>

static void add_line(GuideSection& section, const std::string& line, bool new_block);
static void add_row(GuideSection& section, const std::string& line, bool new_block);
static bool is_ruler(const std::string& line);
static size_t marker_len(const std::string& line);
static std::string plain(const std::string& text);
static std::string lower(const std::string& text);
static bool has_words(const std::string& text, const std::vector<std::string>& words);

void guide_parse(const std::string& markdown, Guide& out)
{
    out = Guide{};
    out.sections.push_back({});
    bool new_block = true;
    size_t start = 0;
    while (start < markdown.size())
    {
        size_t end = markdown.find('\n', start);
        end = end == std::string::npos ? markdown.size() : end;
        std::string line = ini_trim(markdown.substr(start, end - start));
        start = end + 1;
        if (line.empty())
        {
            new_block = true;
        }
        else if (line.rfind("## ", 0) == 0)
        {
            out.sections.push_back({ plain(line.substr(3)), {} });
            new_block = true;
        }
        else if (line.rfind("# ", 0) == 0)
        {
            new_block = true; // the document's own title: the page has one
        }
        else if (line[0] == '|')
        {
            add_row(out.sections.back(), line, new_block);
            new_block = false;
        }
        else
        {
            add_line(out.sections.back(), line, new_block);
            new_block = false;
        }
    }
}

void guide_filter(const Guide& guide, const std::string& search, Guide& out)
{
    std::vector<std::string> words;
    std::string wanted = lower(search) + " ";
    size_t start = 0;
    for (size_t i = 0; i < wanted.size(); i++)
    {
        if (wanted[i] == ' ')
        {
            if (i > start)
            {
                words.push_back(wanted.substr(start, i - start));
            }
            start = i + 1;
        }
    }

    out = Guide{};
    for (const GuideSection& section : guide.sections)
    {
        if (has_words(section.title, words))
        {
            out.sections.push_back(section);
            continue;
        }
        GuideSection kept;
        kept.title = section.title;
        for (const GuideBlock& block : section.blocks)
        {
            if (block.type != GuideBlockType::TABLE)
            {
                if (has_words(section.title + " " + block.text, words))
                {
                    kept.blocks.push_back(block);
                }
                continue;
            }
            GuideBlock table;
            table.type = GuideBlockType::TABLE;
            table.rows.push_back(block.rows.front());
            for (size_t i = 1; i < block.rows.size(); i++)
            {
                std::string row = section.title;
                for (const std::string& cell : block.rows[i])
                {
                    row += " " + cell;
                }
                if (has_words(row, words))
                {
                    table.rows.push_back(block.rows[i]);
                }
            }
            if (table.rows.size() > 1)
            {
                kept.blocks.push_back(table);
            }
        }
        if (!kept.blocks.empty())
        {
            out.sections.push_back(kept);
        }
    }
}

// A list line starts a block; any other line goes on with the one before it.
static void add_line(GuideSection& section, const std::string& line, bool new_block)
{
    size_t marker = marker_len(line);
    if (marker == 0 && !new_block && !section.blocks.empty() &&
        section.blocks.back().type != GuideBlockType::TABLE)
    {
        section.blocks.back().text += " " + plain(line);
        return;
    }
    GuideBlock block;
    if (marker > 0)
    {
        block.type = GuideBlockType::ITEM;
        block.marker = line[0] == '-' ? "-" : line.substr(0, marker - 1);
    }
    block.text = plain(line.substr(marker));
    section.blocks.push_back(block);
}

static void add_row(GuideSection& section, const std::string& line, bool new_block)
{
    if (is_ruler(line))
    {
        return;
    }
    std::vector<std::string> cells;
    size_t start = 1; // after the first '|'
    size_t bar = line.find('|', start);
    while (bar != std::string::npos)
    {
        cells.push_back(plain(ini_trim(line.substr(start, bar - start))));
        start = bar + 1;
        bar = line.find('|', start);
    }
    if (new_block || section.blocks.empty() || section.blocks.back().type != GuideBlockType::TABLE)
    {
        GuideBlock table;
        table.type = GuideBlockType::TABLE;
        section.blocks.push_back(table);
    }
    section.blocks.back().rows.push_back(cells);
}

// "| --- | --- |", under a table's header.
static bool is_ruler(const std::string& line)
{
    return line.find_first_not_of("|-: ") == std::string::npos;
}

// The length of "- " or "12. " at the start of a line, 0 if it isn't a list line.
static size_t marker_len(const std::string& line)
{
    if (line.rfind("- ", 0) == 0)
    {
        return 2;
    }
    size_t digits = 0;
    while (digits < line.size() && isdigit((unsigned char)line[digits]))
    {
        digits++;
    }
    return digits > 0 && line.compare(digits, 2, ". ") == 0 ? digits + 2 : 0;
}

// Without the marks for code and bold.
static std::string plain(const std::string& text)
{
    std::string result;
    for (char c : text)
    {
        if (c != '`' && c != '*')
        {
            result += c;
        }
    }
    return result;
}

static std::string lower(const std::string& text)
{
    std::string result = text;
    for (char& c : result)
    {
        c = (char)tolower((unsigned char)c);
    }
    return result;
}

static bool has_words(const std::string& text, const std::vector<std::string>& words)
{
    std::string in = lower(text);
    for (const std::string& word : words)
    {
        if (in.find(word) == std::string::npos)
        {
            return false;
        }
    }
    return true;
}
