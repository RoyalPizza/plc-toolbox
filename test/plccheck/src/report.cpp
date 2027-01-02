#include "report.hpp"

#include "log.hpp"
#include "plc.hpp"

#include <stdarg.h>
#include <stdio.h>

#include <string>
#include <vector>

struct ReportRow
{
    Result result;
    std::string name;
    std::string text;
    std::vector<std::string> notes;
};

static std::string file_path;
static std::string title_text;
static std::vector<ReportRow> rows;
static std::vector<std::string> waiting; // notes for the next row
static int64_t start_ms = 0;

static std::string format_text(const char* format, va_list args);
static const char* result_name(Result result);
static std::string row_line(const ReportRow& row);

bool report_start(const char* path, const char* title)
{
    file_path = path;
    title_text = title;
    start_ms = plc_monotonic_ms();
    FILE* file = fopen(path, "wb");
    if (file == nullptr)
    {
        return false;
    }
    fclose(file);
    return true;
}

void report_row(Result result, const char* name, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    ReportRow row = { result, name, format_text(format, args), waiting };
    va_end(args);
    waiting.clear();
    log_output("%s", row_line(row).c_str());
    rows.push_back(row);
    report_save();
}

void report_note(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    waiting.push_back(format_text(format, args));
    va_end(args);
}

void report_say(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    std::string text = format_text(format, args);
    va_end(args);
    char time[32];
    snprintf(time, sizeof(time), "%8.1f s  ", (plc_monotonic_ms() - start_ms) / 1000.0);
    log_output(">> %s", text.c_str());
    waiting.push_back(time + text);
}

void report_save()
{
    if (file_path.empty())
    {
        return;
    }
    FILE* file = fopen(file_path.c_str(), "wb");
    if (file == nullptr)
    {
        log_error("can't write the report %s", file_path.c_str());
        return;
    }
    fprintf(file, "%s\n\n%s\n\n", PRIVATE_NOTE, title_text.c_str());
    for (const ReportRow& row : rows)
    {
        fprintf(file, "%s\n", row_line(row).c_str());
    }
    fprintf(file, "\n%d pass, %d fail, %d not supported, %d skipped\n\n\nDETAILS\n",
            report_count(Result::PASS), report_count(Result::FAIL),
            report_count(Result::NOT_SUPPORTED), report_count(Result::SKIPPED));
    for (const ReportRow& row : rows)
    {
        fprintf(file, "\n%s\n", row_line(row).c_str());
        for (const std::string& note : row.notes)
        {
            fprintf(file, "    %s\n", note.c_str());
        }
    }
    for (const std::string& note : waiting)
    {
        fprintf(file, "\n%s", note.c_str());
    }
    fclose(file);
}

int report_count(Result result)
{
    int count = 0;
    for (const ReportRow& row : rows)
    {
        count += row.result == result ? 1 : 0;
    }
    return count;
}

void report_summary()
{
    log_output("");
    for (const ReportRow& row : rows)
    {
        log_output("%s", row_line(row).c_str());
    }
    log_output("\n%d pass, %d fail, %d not supported, %d skipped", report_count(Result::PASS),
               report_count(Result::FAIL), report_count(Result::NOT_SUPPORTED),
               report_count(Result::SKIPPED));
}

static std::string format_text(const char* format, va_list args)
{
    char text[2048];
    vsnprintf(text, sizeof(text), format, args);
    return text;
}

static const char* result_name(Result result)
{
    switch (result)
    {
        case Result::PASS:
            return "PASS";
        case Result::FAIL:
            return "FAIL";
        case Result::NOT_SUPPORTED:
            return "NOT SUPPORTED";
        case Result::SKIPPED:
            return "SKIPPED";
    }
    return "";
}

static std::string row_line(const ReportRow& row)
{
    char start[96];
    snprintf(start, sizeof(start), "%-14s %-22s ", result_name(row.result), row.name.c_str());
    return start + row.text;
}
