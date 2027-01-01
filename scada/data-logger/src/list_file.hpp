#pragma once

// Lists that people make by hand or in Excel: tag names, and alarms.

#include "decide.hpp"

#include <string>
#include <vector>

// Reads a whole file as UTF-8: from UTF-8, from UTF-16 with its mark as PowerShell and Excel write
// it, or else from the computer's own code page. False, and told of, if it can't be read.
bool list_read(const std::string& path, std::string& text);

// One name a line. What follows a tab is not part of it.
std::vector<std::string> list_names(const std::string& text);

// A table with a heading: name and condition, and severity, title and description if wanted, in
// any order. What is left out keeps severity_id 0, no title, or description_given false. Divided
// by commas, semicolons or tabs. errors has every line that is wrong, with its number.
std::vector<Alarm> list_alarms(const std::string& text,
                               const std::vector<AlarmSeverity>& severities,
                               std::vector<std::string>& errors);

// "true", "false", "above 80", "below 5", "outside 2 8", from words[at] on. Moves at past it.
bool list_condition(const std::vector<std::string>& words, size_t& at, Alarm& alarm);
// By its name. False if there is none like that.
bool list_severity(const std::string& name, const std::vector<AlarmSeverity>& severities,
                   int64_t& id);
bool list_number(const std::string& text, double& number);
