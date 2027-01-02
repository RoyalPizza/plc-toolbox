#pragma once

// What was found: a row for each check, and the details under it. The file is written anew after
// every row, so that whatever happens next, what is known so far is there.

enum class Result
{
    PASS,
    FAIL,
    NOT_SUPPORTED, // by this PLC
    SKIPPED,       // nothing to check it with, or nobody did their part
};

constexpr const char* PRIVATE_NOTE =
    "PRIVATE: this file holds real tag names, values and addresses. Never put it in the public "
    "repo.";

// The file, and what it says at the top. False if it can't be written.
bool report_start(const char* path, const char* title);

// A finished check, also on the screen.
void report_row(Result result, const char* name, const char* format, ...);

// A detail, in the file only. It comes under the row that follows it.
void report_note(const char* format, ...);

// Something to do for the person in front of it, on the screen and in the file.
void report_say(const char* format, ...);

void report_save();
int report_count(Result result);

// Every row once more, on the screen.
void report_summary();
