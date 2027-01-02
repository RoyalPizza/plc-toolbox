#pragma once

// --stress <seed>: a careless user at full speed, for debug builds only. Clicks, drags, types,
// pastes and resizes at random until --delay is up. The same seed makes the same moves. See
// docs/gui-design.md section 7.9.

#ifndef NDEBUG

#include "project.hpp"

void stress_start(unsigned seed);
bool stress_is_on();

// Before ImGui::NewFrame.
void stress_frame(Project* project, const char* status, void* window);

// Now and then, as if the graphics driver had been restarted.
bool stress_loses_graphics();

// What the file dialog would have answered.
void stress_dialog_path(bool saving, char* path, int size);

#endif
