// PLC Enet Tool - GUI: log (Log tab and status bar)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "imgui.h"
#include "trace.hpp"
#include "gui.hpp"

#define LOG_LINES 2000
#define LOG_WIDTH 300

static char g_log[LOG_LINES][LOG_WIDTH];
static int  g_first;                   // oldest line
static int  g_count;
static bool g_scroll;                  // scroll the Log tab to the bottom next frame
static char g_status[LOG_WIDTH] = "Ready.";

static void add_line(const char *text)
{
    SYSTEMTIME t;
    GetLocalTime(&t);

    int index;
    if (g_count < LOG_LINES)
        index = (g_first + g_count++) % LOG_LINES;
    else
    {
        index = g_first;
        g_first = (g_first + 1) % LOG_LINES;
    }
    snprintf(g_log[index], LOG_WIDTH, "%02d:%02d:%02d  %s", t.wHour, t.wMinute, t.wSecond, text);
    g_scroll = true;
}

void log_msg(const char *fmt, ...)
{
    char    text[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    char *line = text;
    bool  first = true;
    while (line)
    {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = 0;
        trace("ui", "%s%s", first ? "" : "    ", line);
        if (first)
        {
            add_line(line);
            copy_text(g_status, sizeof(g_status), line);
        }
        else
        {
            char indented[LOG_WIDTH];
            snprintf(indented, sizeof(indented), "    %s", line);
            add_line(indented);
        }
        first = false;
        line = nl ? nl + 1 : NULL;
    }
}

const char *log_status(void)
{
    return g_status;
}

void log_tab(void)
{
    if (ImGui::Button("Copy all"))
    {
        static char all[LOG_LINES * 64];
        int         used = 0;
        for (int i = 0; i < g_count && used < (int)sizeof(all) - LOG_WIDTH - 2; i++)
            used += snprintf(all + used, sizeof(all) - used, "%s\r\n", g_log[(g_first + i) % LOG_LINES]);
        ImGui::SetClipboardText(all);
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear"))
        g_first = g_count = 0;

    ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    for (int i = 0; i < g_count; i++)
        ImGui::TextUnformatted(g_log[(g_first + i) % LOG_LINES]);
    if (g_scroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - ImGui::GetFontSize() * 3)
        ImGui::SetScrollHereY(1.0f);
    g_scroll = false;
    ImGui::EndChild();
}
