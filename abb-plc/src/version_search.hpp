#pragma once

#include "card.hpp"

#include <string>
#include <vector>

// Looks inside a card's files for text that looks like a version number ("3.8.1.58"). Nobody
// documents where a program keeps the versions it was built with, so this shows everything found
// and lets a person judge.

struct VersionHit
{
    std::string version;
    int file = -1;      // into CardReport::files
    int count = 0;      // times in this file
    std::string around; // the readable text around the first one
    std::string hint;   // what it might be, or ""
};

// Reads every file and fills hits, program files first. skipped counts the files that can't be
// searched: packed ones, and ones too big or unreadable.
void version_search(const CardReport& report, std::vector<VersionHit>& hits, int& skipped);

// Searches one file's bytes, for text of one byte and of two bytes (UTF-16) a character.
void version_search_bytes(const std::string& bytes, int file, std::vector<VersionHit>& hits);
