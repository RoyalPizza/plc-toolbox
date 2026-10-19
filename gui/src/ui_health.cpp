// The Health page: a Check button, a problem count, and one row per PLC with
// its tags indented under it. It is plc_health_check and the structs it fills,
// put on screen (section 5.8), which is the whole of section 3.3 in one call.
//
// The button is disabled while recording, because the one-shot calls refuse to
// run then -- a second connection to a device the engine already holds answers
// a question nobody asked. Health is not persisted; the page shows the last
// check and when it ran.

#include "plc.h"
#include "project.h"
#include "ui.h"

#include "imgui.h"

#include <stdio.h>
#include <time.h>

static const ImVec4 COLOR_GOOD = ImVec4(0.45f, 0.85f, 0.50f, 1.0f);
static const ImVec4 COLOR_BAD  = ImVec4(0.95f, 0.40f, 0.40f, 1.0f);
static const ImVec4 COLOR_DIM  = ImVec4(0.55f, 0.55f, 0.55f, 1.0f);

static ImVec4 health_color(int health)
{
    if (health == HEALTH_GOOD)
        return COLOR_GOOD;
    if (health == HEALTH_BAD)
        return COLOR_BAD;
    return COLOR_DIM;
}

static void clock_text(int64_t ms, char *buf, int size)
{
    time_t    secs = (time_t)(ms / 1000);
    struct tm tm;

    if (localtime_s(&tm, &secs) != 0) {
        snprintf(buf, (size_t)size, "%lld", (long long)ms);
        return;
    }
    snprintf(buf, (size_t)size, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
}

static void draw_table(Project *p)
{
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY;

    if (!ImGui::BeginTable("health", 3, flags, ImVec2(0.0f, 0.0f)))
        return;

    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name",   ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Health", ImGuiTableColumnFlags_WidthFixed, 90.0f);
    ImGui::TableSetupColumn("Detail", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    for (int i = 0; i < p->plc_count; i++) {
        Plc *plc = &p->plcs[i];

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
        for (int gi = 0; gi < p->group_count; gi++) {
            Group *g = &p->groups[gi];
            if (g->plc_index != i)
                continue;

            for (int k = 0; k < g->tag_count; k++) {
                Tag *t = &p->tags[g->first_tag + k];

                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Indent();
                ImGui::Text("%s / %s", g->name, t->name);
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

void ui_health(Project *p, Ui *ui)
{
    char when[32];

    if (!p->db) {
        ImGui::TextUnformatted("No project open. File > New or File > Open.");
        return;
    }

    ImGui::BeginDisabled(p->running != 0 || p->plc_count == 0);
    if (ImGui::Button("Check")) {
        int problems = plc_health_check(p);
        if (problems < 0) {
            ui_error(ui);
        } else {
            ui->health_problems   = problems;
            ui->health_checked_ms = plc_wall_ms();
            ui_status(ui, "health check: %d problem%s", problems, problems == 1 ? "" : "s");
        }
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (!ui->health_checked_ms) {
        // The engine sets these same fields as it polls, so the table can be
        // full before Check has ever run. Saying where the numbers came from
        // beats a page that looks checked and is not.
        int known = 0;
        for (int i = 0; i < p->plc_count; i++)
            if (p->plcs[i].health != HEALTH_UNKNOWN)
                known = 1;

        if (p->running)
            ImGui::TextColored(COLOR_DIM, "stop recording to check");
        else if (known)
            ImGui::TextColored(COLOR_DIM, "not checked -- the table is what the last run saw");
        else
            ImGui::TextColored(COLOR_DIM, "not checked yet");
    } else {
        clock_text(ui->health_checked_ms, when, sizeof(when));
        ImGui::TextColored(ui->health_problems ? COLOR_BAD : COLOR_GOOD,
                           "%d problem%s at %s",
                           ui->health_problems, ui->health_problems == 1 ? "" : "s", when);
    }

    ImGui::Separator();
    draw_table(p);
}
