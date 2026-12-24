// The Health page: a Check button, a problem count, and one row per PLC with
// its tags indented under it. It is plc_health_check and the structs it fills,
// put on screen (section 5.8), which is the whole of section 3.3 in one call.
//
// The button is disabled while recording, because the one-shot calls refuse to
// run then -- a second connection to a device the engine already holds answers
// a question nobody asked. Health is not persisted; the page shows the last
// check and when it ran.

#include "icons.hpp"
#include "plc.hpp"
#include "project.hpp"
#include "theme.hpp"
#include "ui.hpp"

#include "imgui.h"

#include <stdio.h>
#include <time.h>

static ImVec4 health_color(int health)
{
    if (health == HEALTH_GOOD)
    {
        return theme_colors().ok;
    }
    if (health == HEALTH_BAD)
    {
        return theme_colors().fault;
    }
    return theme_colors().dim;
}

static void clock_text(int64_t ms, char* buf, int size)
{
    time_t secs = (time_t)(ms / 1000);
    struct tm tm;

    if (localtime_s(&tm, &secs) != 0)
    {
        snprintf(buf, (size_t)size, "%lld", (long long)ms);
        return;
    }
    snprintf(buf, (size_t)size, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
}

static void draw_table(Project* project)
{
    const ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX |
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY;

    if (!ImGui::BeginTable("health", 3, flags, ImVec2(0.0f, 0.0f)))
    {
        return;
    }

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Health", ImGuiTableColumnFlags_WidthFixed, ui_px(90.0f));
    ImGui::TableSetupColumn("Detail", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    for (int i = 0; i < project->plc_count; i++)
    {
        Plc* plc = &project->plcs[i];

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(plc->name);
        ImGui::TableNextColumn();
        ImGui::TextColored(health_color(plc->health), "%s", plc_health_name(plc->health));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(plc->health_text);

        // A device that would not connect counts as one problem and leaves its
        // tags unknown -- they were never checked, and calling them bad would
        // bury the one real fault under a tag-shaped pile of unknowns.
        for (int group_index = 0; group_index < project->group_count; group_index++)
        {
            Group* g = &project->groups[group_index];
            if (g->plc_index != i)
            {
                continue;
            }

            for (int k = 0; k < g->tag_count; k++)
            {
                Tag* t = &project->tags[g->first_tag + k];

                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Indent();
                ImGui::TextWrapped("%s / %s", g->name, t->name);
                ImGui::Unindent();
                ImGui::TableNextColumn();
                ImGui::TextColored(health_color(t->health), "%s", plc_health_name(t->health));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted("");
            }
        }
    }

    ImGui::EndTable();
}

void ui_health_toolbar(Project* project, Ui* ui)
{
    char when[32];

    ImGui::BeginDisabled(project->running != 0 || project->plc_count == 0);
    if (theme_tool_button(ICON_HEALTH "  Check now", TOOL_LEMON, false,
                          "Connect to every PLC and look for every tag"))
    {
        int problems = plc_health_check(project);
        if (problems < 0)
        {
            ui_error(ui);
        }
        else
        {
            ui->health_problems = problems;
            ui->health_checked_ms = plc_wall_ms();
            ui_status(ui, "health check: %d problem%s", problems, problems == 1 ? "" : "s");
        }
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (!ui->health_checked_ms)
    {
        // The engine sets these same fields as it polls, so the table can be
        // full before Check has ever run. Saying where the numbers came from
        // beats a page that looks checked and is not.
        int known = 0;
        for (int i = 0; i < project->plc_count; i++)
        {
            if (project->plcs[i].health != HEALTH_UNKNOWN)
            {
                known = 1;
            }
        }

        if (project->running)
        {
            ImGui::TextColored(theme_colors().dim, "stop recording to check");
        }
        else if (known)
        {
            ImGui::TextColored(theme_colors().dim,
                               "not checked -- the table is what the last run saw");
        }
        else
        {
            ImGui::TextColored(theme_colors().dim, "not checked yet");
        }
    }
    else
    {
        clock_text(ui->health_checked_ms, when, sizeof(when));
        ImGui::TextColored(ui->health_problems ? theme_colors().fault : theme_colors().ok,
                           "%d problem%s at %s", ui->health_problems,
                           ui->health_problems == 1 ? "" : "s", when);
    }
}

void ui_health(Project* project, Ui* ui)
{
    (void)ui; // it is all in the project
    draw_table(project);
}
