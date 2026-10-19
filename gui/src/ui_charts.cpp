// The Charts page: the chart list on the left, and on the right the selected
// chart's editor above its ImPlot plot, replaying the stored history as a
// last-known-value hold. See docs/gui-design.md section 7.5.
//
// A chart, unlike a device, is edited in place -- turning its knobs cascades
// nothing -- so the editor stages its fields and Apply writes them. Chart CRUD
// is stopped-only, like every other configuration change; the plot draws either
// way, which is the point of it.

#include "plc.h"
#include "project.h"
#include "ui.h"

#include "imgui.h"
#include "implot.h"

#include <stdio.h>
#include <string.h>

#define LIST_WIDTH 200.0f

// What a brand new chart opens at. A minute of history sampled once a second
// is the width a trend is usually wanted at, and the editor is right there.
#define NEW_CHART_WINDOW_MS   60000
#define NEW_CHART_INTERVAL_MS  1000

static const ImVec4 COLOR_DIM = ImVec4(0.55f, 0.55f, 0.55f, 1.0f);

// One series at a time, refilled per draw. Scratch, not state.
static double g_times [MAX_PLOT_POINTS];
static double g_values[MAX_PLOT_POINTS];

// Recorded while drawing, done once the frame is drawn: every chart call
// reloads the project arrays, and the rest of the frame is holding indices
// into them.
struct ChartAction {
    int          add_chart;         // flag
    int          del_chart;         // chart index, -1 for nothing
    int          apply_chart;       // chart index, -1 for nothing
    int          add_series;        // tag index, -1 for nothing
    int          del_series;        // tag index, -1 for nothing
    int          color_series;      // tag index, -1 for nothing
    unsigned int color;
};

// ---------------------------------------------------------------------------
//  Small pieces.
// ---------------------------------------------------------------------------

static ImVec4 rgb_to_vec4(unsigned int rgb)
{
    return ImVec4(((rgb >> 16) & 0xff) / 255.0f,
                  ((rgb >>  8) & 0xff) / 255.0f,
                  ( rgb        & 0xff) / 255.0f,
                  1.0f);
}

// Clicking a swatch walks the preset palette (section 7.5). A stored color that
// is not in the table -- there is no way to make one yet, but a project file is
// a project file -- starts the walk at the beginning.
static unsigned int next_palette_color(unsigned int color)
{
    for (int i = 0; i < PALETTE_COUNT; i++)
        if (plc_palette_color(i) == color)
            return plc_palette_color(i + 1);
    return plc_palette_color(0);
}

// "PLC / Group / Tag", which is how a series has to read on a legend where two
// devices can both have a tag called Level.
static void tag_label(Project *p, int tag_index, char *buf, int size)
{
    Tag   *t = &p->tags[tag_index];
    Group *g = &p->groups[t->group_index];
    Plc   *c = &p->plcs[g->plc_index];

    snprintf(buf, (size_t)size, "%s / %s / %s", c->name, g->name, t->name);
}

static int chart_has_tag(Project *p, Chart *c, int tag_index)
{
    for (int s = 0; s < c->series_count; s++)
        if (p->chart_tags[c->first_series + s].tag_index == tag_index)
            return 1;
    return 0;
}

// ---------------------------------------------------------------------------
//  The chart list. New and Delete live here; renaming is the editor's name
//  field, because a chart is edited in place and Apply is already the button
//  that writes one.
// ---------------------------------------------------------------------------

static void draw_list(Project *p, Ui *ui, int ci, ChartAction *act)
{
    for (int i = 0; i < p->chart_count; i++) {
        ImGui::PushID(i);
        if (ImGui::Selectable(p->charts[i].name, i == ci))
            snprintf(ui->sel_chart, sizeof(ui->sel_chart), "%s", p->charts[i].name);
        ImGui::PopID();
    }

    ImGui::Separator();
    ImGui::BeginDisabled(p->running != 0);          // stopped only (7.5)

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##newchart", "new chart name",
                             ui->new_chart_name, sizeof(ui->new_chart_name));
    if (ImGui::Button("New chart"))
        act->add_chart = 1;

    ImGui::BeginDisabled(ci < 0);
    if (ImGui::Button("Delete chart"))
        act->del_chart = ci;
    ImGui::EndDisabled();

    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  The editor. Fields are staged in Ui and written by Apply, so a half-typed
//  window width is never a stored one.
// ---------------------------------------------------------------------------

static void draw_editor(Project *p, Ui *ui, int ci, ChartAction *act)
{
    Chart *c = &p->charts[ci];

    if (ui->chart_edit_id != c->id) {
        snprintf(ui->chart_name, sizeof(ui->chart_name), "%s", c->name);
        ui->chart_window_ms   = c->window_ms;
        ui->chart_interval_ms = c->interval_ms;
        ui->chart_y_auto      = c->y_auto;
        ui->chart_y_min       = c->y_min;
        ui->chart_y_max       = c->y_max;
        ui->chart_edit_id     = c->id;
    }

    ImGui::BeginDisabled(p->running != 0);          // stopped only (7.5)

    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputText("Name##chart", ui->chart_name, sizeof(ui->chart_name));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    ImGui::InputInt("Window (ms)", &ui->chart_window_ms, 1000, 10000);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    ImGui::InputInt("Interval (ms)", &ui->chart_interval_ms, 100, 1000);

    bool y_auto = (ui->chart_y_auto != 0);
    if (ImGui::Checkbox("Y auto", &y_auto))
        ui->chart_y_auto = y_auto ? 1 : 0;

    ImGui::SameLine();
    ImGui::BeginDisabled(y_auto);
    ImGui::SetNextItemWidth(110.0f);
    ImGui::InputDouble("Y min", &ui->chart_y_min, 0.0, 0.0, "%.3f");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    ImGui::InputDouble("Y max", &ui->chart_y_max, 0.0, 0.0, "%.3f");
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Button("Apply"))
        act->apply_chart = ci;

    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  The series list, and the combo that adds one.
// ---------------------------------------------------------------------------

static void draw_series(Project *p, Ui *ui, int ci, ChartAction *act)
{
    Chart *c = &p->charts[ci];
    char   label[MAX_NAME * 3 + 8];

    ImGui::BeginDisabled(p->running != 0);          // stopped only (7.5)

    for (int s = 0; s < c->series_count; s++) {
        ChartTag *ct = &p->chart_tags[c->first_series + s];

        ImGui::PushID(s);
        if (ImGui::ColorButton("##swatch", rgb_to_vec4(ct->color),
                               ImGuiColorEditFlags_NoTooltip,
                               ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()))) {
            act->color_series = ct->tag_index;
            act->color        = next_palette_color(ct->color);
        }
        ImGui::SameLine();

        tag_label(p, ct->tag_index, label, sizeof(label));
        ImGui::TextUnformatted(label);
        ImGui::SameLine();

        if (ImGui::SmallButton("remove"))
            act->del_series = ct->tag_index;
        ImGui::PopID();
    }

    if (c->series_count == 0)
        ImGui::TextColored(COLOR_DIM, "no series yet");

    // The combo holds a tag index across frames, which nothing else in the GUI
    // does (section 7.3). It is a cursor rather than a selection -- nothing is
    // stored against it -- so it is validated here instead of being carried as
    // a name.
    if (ui->add_series_tag < 0 || ui->add_series_tag >= p->tag_count)
        ui->add_series_tag = 0;

    if (p->tag_count > 0) {
        tag_label(p, ui->add_series_tag, label, sizeof(label));
        ImGui::SetNextItemWidth(320.0f);
        if (ImGui::BeginCombo("##series", label)) {
            for (int i = 0; i < p->tag_count; i++) {
                if (chart_has_tag(p, c, i))
                    continue;
                tag_label(p, i, label, sizeof(label));
                ImGui::PushID(i);
                if (ImGui::Selectable(label, i == ui->add_series_tag))
                    ui->add_series_tag = i;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(chart_has_tag(p, c, ui->add_series_tag) != 0);
        if (ImGui::Button("Add series"))
            act->add_series = ui->add_series_tag;
        ImGui::EndDisabled();
    } else {
        ImGui::TextColored(COLOR_DIM, "no tags configured");
    }

    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  The plot. Re-queried every frame, on purpose, the same as the tag table.
// ---------------------------------------------------------------------------

static void draw_plot(Project *p, Ui *ui, int ci)
{
    Chart *c = &p->charts[ci];
    char   label[MAX_NAME * 3 + 8];

    // Play/pause freezes the window end (section 3.5): paused draws
    // [frozen_to - window, frozen_to] and stops moving.
    if (ImGui::Button(ui->chart_paused ? "Play" : "Pause")) {
        ui->chart_paused = !ui->chart_paused;
        if (ui->chart_paused)
            ui->chart_frozen_to_ms = plc_wall_ms();
    }
    ImGui::SameLine();
    if (ui->chart_paused)
        ImGui::TextColored(COLOR_DIM, "paused -- pan and zoom are yours");
    else
        ImGui::TextColored(COLOR_DIM, "%d ms window, %d ms samples",
                           c->window_ms, c->interval_ms);

    int64_t to_ms   = ui->chart_paused ? ui->chart_frozen_to_ms : plc_wall_ms();
    int64_t from_ms = to_ms - c->window_ms;

    if (!ImPlot::BeginPlot("##plot", ImVec2(-1.0f, -1.0f)))
        return;

    ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

    // While playing the window slides, so the axis is driven; paused, we stop
    // driving it and ImPlot's own pan and zoom take over.
    if (!ui->chart_paused)
        ImPlot::SetupAxisLimits(ImAxis_X1, (double)from_ms / 1000.0, (double)to_ms / 1000.0,
                                ImPlotCond_Always);
    if (c->y_auto)
        ImPlot::SetupAxis(ImAxis_Y1, 0, ImPlotAxisFlags_AutoFit);
    else
        ImPlot::SetupAxisLimits(ImAxis_Y1, c->y_min, c->y_max, ImPlotCond_Always);

    for (int s = 0; s < c->series_count; s++) {
        ChartTag *ct = &p->chart_tags[c->first_series + s];

        int n = project_series(p, ct->tag_index, from_ms, to_ms, c->interval_ms,
                               g_times, g_values, MAX_PLOT_POINTS);
        if (n <= 0)
            continue;

        // PlotStairs, not PlotLine: a held value is a step function, and a
        // slope between two change points is data nobody sampled. A bad row
        // came back NaN, which draws as a gap (section 7.5).
        ImPlotSpec spec;
        spec.LineColor  = rgb_to_vec4(ct->color);
        spec.LineWeight = 2.0f;

        tag_label(p, ct->tag_index, label, sizeof(label));
        ImPlot::PlotStairs(label, g_times, g_values, n, spec);
    }

    ImPlot::EndPlot();
}

// ---------------------------------------------------------------------------
//  What the frame asked for, done now that the frame is drawn.
// ---------------------------------------------------------------------------

static void apply(Project *p, Ui *ui, int ci, ChartAction *act)
{
    if (act->add_chart) {
        int added = project_add_chart(p, ui->new_chart_name,
                                      NEW_CHART_WINDOW_MS, NEW_CHART_INTERVAL_MS);
        if (added < 0) {
            ui_error(ui);
            return;
        }
        snprintf(ui->sel_chart, sizeof(ui->sel_chart), "%s", p->charts[added].name);
        ui->chart_edit_id = 0;                  // reload the editor from the new chart
        ui_status(ui, "added chart %s", p->charts[added].name);
        ui->new_chart_name[0] = 0;
        return;
    }

    if (act->apply_chart >= 0) {
        if (project_update_chart(p, act->apply_chart, ui->chart_name,
                                 ui->chart_window_ms, ui->chart_interval_ms,
                                 ui->chart_y_auto, ui->chart_y_min, ui->chart_y_max) < 0) {
            ui_error(ui);
            return;
        }
        snprintf(ui->sel_chart, sizeof(ui->sel_chart), "%s", ui->chart_name);
        ui->chart_edit_id = 0;                  // reload, in case a value was clamped
        ui_status(ui, "saved chart %s", ui->chart_name);
        return;
    }

    if (act->del_chart >= 0) {
        char name[MAX_NAME];
        snprintf(name, sizeof(name), "%s", p->charts[act->del_chart].name);
        if (project_delete_chart(p, act->del_chart) < 0)
            ui_error(ui);
        else
            ui_status(ui, "deleted chart %s", name);
        ui->sel_chart[0]  = 0;
        ui->chart_edit_id = 0;
        return;
    }

    if (ci < 0)
        return;

    if (act->add_series >= 0) {
        unsigned int color = plc_palette_color(p->charts[ci].series_count);
        if (project_add_chart_tag(p, ci, act->add_series, color) < 0)
            ui_error(ui);
        else
            ui_status(ui, "added a series");
        return;
    }

    if (act->del_series >= 0) {
        if (project_delete_chart_tag(p, ci, act->del_series) < 0)
            ui_error(ui);
        else
            ui_status(ui, "removed a series");
        return;
    }

    if (act->color_series >= 0) {
        if (project_set_chart_color(p, ci, act->color_series, act->color) < 0)
            ui_error(ui);
    }
}

// ---------------------------------------------------------------------------

void ui_charts(Project *p, Ui *ui)
{
    ChartAction act;
    int         ci = -1;

    if (!p->db) {
        ImGui::TextUnformatted("No project open. File > New or File > Open.");
        return;
    }

    // Held by name, re-found every frame, cleared when it stops resolving.
    if (ui->sel_chart[0]) {
        ci = project_find_chart(p, ui->sel_chart);
        if (ci < 0)
            ui->sel_chart[0] = 0;
    }

    memset(&act, 0, sizeof(act));
    act.del_chart = act.apply_chart = -1;
    act.add_series = act.del_series = act.color_series = -1;

    ImGui::BeginChild("chartlist", ImVec2(LIST_WIDTH, 0.0f), ImGuiChildFlags_Borders);
    draw_list(p, ui, ci, &act);
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("chart", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    if (ci < 0) {
        ImGui::TextColored(COLOR_DIM, "Select a chart, or make one.");
    } else {
        draw_editor(p, ui, ci, &act);
        ImGui::Separator();
        draw_series(p, ui, ci, &act);
        ImGui::Separator();
        draw_plot(p, ui, ci);
    }
    ImGui::EndChild();

    apply(p, ui, ci, &act);
}
