#pragma once

#include <windows.h>

// The window's title row, drawn by us: app icon, menus, the app's name in Japanese, and the
// window buttons. Taken from Hanko. Windows still does the dragging, resizing and snapping.

// Handles the messages that make the row work. True: answer Windows with *result.
bool title_bar_message(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, LRESULT* result);

// Both inside BeginMenuBar, with the menus between them.
void title_bar_begin(void);
void title_bar_end(HWND hwnd);
