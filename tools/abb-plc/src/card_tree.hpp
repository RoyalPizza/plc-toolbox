#pragma once

#include "card.hpp"

#include <string>
#include <vector>

// The files and folders of a card as a tree, each with what it is for.

enum class Certainty
{
    MANUAL,  // ABB's manual says so
    LIKELY,  // from its name and place
    UNKNOWN, // no idea: purpose is ""
};

struct CardNode
{
    std::string name;
    std::string purpose;
    Certainty certainty = Certainty::UNKNOWN;
    int depth = 0;
    int file = -1; // into CardReport::files, -1 for a folder
    int next = 0;  // the first node after this one and everything in it
};

// Fills nodes parent first, folders before files, by name.
void card_tree_build(const CardReport& report, std::vector<CardNode>& nodes);

// What the file or folder at path (with '/') is for. Returns "" if unknown.
std::string card_purpose(const std::string& path, bool is_folder, Certainty& certainty);
