#include "stress.hpp"

#ifndef NDEBUG

#include "log.hpp"
#include "tag_list.hpp"

#include "imgui.h"

#include <crtdbg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// The only address a stressed app may dial: the silent PLC of library-sim.exe, on this computer.
#define SAFE_ADDRESS "127.0.0.22"
#define TOOLBAR_HEIGHT 65.0f
#define LONG_TEXT 700 // longer than any name may be

static bool is_on;
static unsigned random_state;
static ImVec2 mouse;
static int held_button = -1; // being dragged, until frames_left runs out
static int frames_left;
static int clicks_left; // of a double click
static int frame;
static int fill_step; // of filling in a form: type, Tab, type, Enter
static std::string last_status;
static std::string clipboard;

static int pick(int count)
{
    random_state = random_state * 1664525u + 1013904223u;
    return (int)((random_state >> 8) % (unsigned)count);
}

static const char* get_clipboard(ImGuiContext*)
{
    return clipboard.c_str();
}

static void set_clipboard(ImGuiContext*, const char* text)
{
    clipboard = text;
}

void stress_start(unsigned seed)
{
    is_on = true;
    random_state = seed;

    // Not the real clipboard, and a failed assert ends the program instead of asking.
    ImGui::GetPlatformIO().Platform_GetClipboardTextFn = get_clipboard;
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = set_clipboard;
    _set_error_mode(_OUT_TO_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
}

bool stress_is_on()
{
    return is_on;
}

static void press(ImGuiKey key, bool control)
{
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, control);
    io.AddKeyEvent(key, true);
    io.AddKeyEvent(key, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
}

static void type_text()
{
    static const char* const words[] = {
        "Speed",
        "Temperature",
        "Running",
        "Counter",
        "\\Main.Speed",
        "Program:Main.Line[2].Run",
        "A..B",
        "\\",
        "50",
        "-1",
        "1e300",
        "99999999999999",
        "pump spd",
        "Line3_Pump04.",
        "Spare_Pumps[",
        "Spare_Pumps[3].Dr",
        "Program:Line2.st",
        "0",
        "true",
        " x\t",
        "%s%n%d",
        "'); --",
        "\xE6\x8E\xA8\xE7\xA7\xBB",
    };
    ImGuiIO& io = ImGui::GetIO();
    int choice = pick((int)(sizeof(words) / sizeof(words[0])) + 3);
    if (choice == 0)
    {
        io.AddInputCharactersUTF8(std::string(LONG_TEXT, 'L').c_str());
    }
    else if (choice <= 2)
    {
        char address[32];
        snprintf(address, sizeof(address), "127.0.0.%d", 21 + pick(4));
        press(ImGuiKey_A, true);
        io.AddInputCharactersUTF8(address);
    }
    else
    {
        io.AddInputCharactersUTF8(words[choice - 3]);
    }
}

static void press_something()
{
    static const ImGuiKey keys[] = {
        ImGuiKey_Enter,     ImGuiKey_Enter,      ImGuiKey_Escape,    ImGuiKey_Tab,
        ImGuiKey_F2,        ImGuiKey_UpArrow,    ImGuiKey_DownArrow, ImGuiKey_Space,
        ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_Backspace, ImGuiKey_Delete,
        ImGuiKey_PageUp,    ImGuiKey_PageDown,   ImGuiKey_Home,      ImGuiKey_End,
    };
    static const ImGuiKey with_control[] = { ImGuiKey_A, ImGuiKey_C, ImGuiKey_V, ImGuiKey_X,
                                             ImGuiKey_Z };
    if (pick(3) == 0)
    {
        press(with_control[pick(5)], true);
        return;
    }
    press(keys[pick((int)(sizeof(keys) / sizeof(keys[0])))], false);
}

static void move_mouse(ImVec2 size)
{
    float x = (float)pick((int)size.x + 1);
    float y = (float)pick((int)size.y + 1);
    switch (pick(5))
    {
        case 0: // the title row and toolbar
            y = (float)pick((int)TOOLBAR_HEIGHT);
            break;
        case 1: // the rows' buttons
            x = size.x - (float)pick(120);
            y = TOOLBAR_HEIGHT + (float)pick(300);
            break;
        case 2: // close by, which is where a popup opens
            x = mouse.x + (float)(pick(200) - 60);
            y = mouse.y + (float)(pick(200) - 60);
            break;
    }
    mouse = ImVec2(x, y);
}

static void resize(void* window)
{
    SetWindowPos((HWND)window, nullptr, 0, 0, 300 + pick(1700), 200 + pick(1000),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// Typing at random can make any address. Only this computer may ever be dialled.
static void keep_addresses_safe(Project* project)
{
    for (int i = 0; i < project->plc_count; i++)
    {
        Plc* plc = &project->plcs[i];
        if (plc->protocol != PROTO_SIM && strncmp(plc->address, "127.0.0.", 8) != 0)
        {
            snprintf(plc->address, sizeof(plc->address), "%s", SAFE_ADDRESS);
        }
    }
}

// The list of tags is loaded, stopped halfway and loaded again, whatever else goes on.
static void load_tags(const Project* project)
{
    if (project->plc_count == 0 || pick(300) != 0)
    {
        return;
    }
    const Plc& plc = project->plcs[pick(project->plc_count)];
    if (plc.protocol == PROTO_ABCIP)
    {
        pick(4) == 0 ? tag_list_stop(plc.address) : tag_list_load(plc.address);
    }
}

void stress_frame(Project* project, const char* status, void* window)
{
    ImGuiIO& io = ImGui::GetIO();
    if (last_status != status)
    {
        last_status = status;
        log_info("stress: %d: %.200s", frame, status);
    }
    keep_addresses_safe(project);
    load_tags(project);
    if (++frame % 1000 == 0)
    {
        log_info("stress: frame %d, %d plcs, %d groups, %d tags, %d charts, %d rows, %s", frame,
                 project->plc_count, project->group_count, project->tag_count,
                 project->chart_count, project->value_rows,
                 project->running ? "recording" : "stopped");
    }

    if (held_button >= 0)
    {
        if (pick(2) == 0)
        {
            mouse.x += (float)(pick(120) - 60);
            mouse.y += (float)(pick(60) - 30);
        }
        io.AddMousePosEvent(mouse.x, mouse.y);
        if (--frames_left <= 0)
        {
            io.AddMouseButtonEvent(held_button, false);
            held_button = -1;
        }
        return;
    }
    if (clicks_left > 0)
    {
        clicks_left--;
        io.AddMouseButtonEvent(0, true);
        io.AddMouseButtonEvent(0, false);
        return;
    }

    if (fill_step > 0)
    {
        fill_step--;
        if (fill_step % 4 == 3)
        {
            type_text();
        }
        else if (fill_step % 4 == 1)
        {
            press(fill_step > 4 && pick(2) == 0 ? ImGuiKey_Tab : ImGuiKey_Enter, false);
        }
        return;
    }

    io.AddMousePosEvent(mouse.x, mouse.y);
    int choice = pick(100);
    if (choice < 45)
    {
        move_mouse(io.DisplaySize);
        io.AddMousePosEvent(mouse.x, mouse.y);
    }
    else if (choice < 65)
    {
        clicks_left = 1;
        fill_step = pick(3) == 0 ? 8 : 0;
    }
    else if (choice < 70)
    {
        clicks_left = 2;
    }
    else if (choice < 76)
    {
        held_button = pick(3);
        frames_left = 1 + pick(12);
        io.AddMouseButtonEvent(held_button, true);
    }
    else if (choice < 82)
    {
        io.AddKeyEvent(ImGuiMod_Shift, pick(2) == 0);
        io.AddMouseWheelEvent(0.0f, (float)(pick(9) - 4));
        io.AddKeyEvent(ImGuiMod_Shift, false);
    }
    else if (choice < 90)
    {
        type_text();
    }
    else if (choice < 99)
    {
        press_something();
    }
    else if (pick(4) == 0)
    {
        resize(window);
    }
}

bool stress_loses_graphics()
{
    return pick(700) == 0;
}

void stress_dialog_path(bool saving, char* path, int size)
{
    snprintf(path, (size_t)size,
             saving         ? "stress-new.plcproj"
             : pick(3) == 0 ? "missing.plcproj"
                            : "stress-open.plcproj");
}

#endif
