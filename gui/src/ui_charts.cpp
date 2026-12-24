// The Charts page: the chart list on the left, and on the right the selected
// chart's editor above its ImPlot plot, replaying the stored history as a
// last-known-value hold. See docs/gui-design.md section 7.5.
//
// A chart, unlike a device, is edited in place -- turning its knobs cascades
// nothing -- so the editor stages its fields and Apply writes them. Chart CRUD
// is stopped-only, like every other configuration change; the plot draws either
// way, which is the point of it.

#include "plc.hpp"
#include "project.hpp"
#include "theme.hpp"
#include "ui.hpp"

#include "imgui.h"
#include "implot.h"

#include <stdio.h>
#include <string.h>

#define LIST_WIDTH 200.0f

// What a brand new chart opens at. The interval is the finest detail drawn, so it is kept near
// the poll rates people use: a slower one hides changes that were recorded.
#define NEW_CHART_WINDOW_MS 60000
#define NEW_CHART_INTERVAL_MS 100

// One series at a time, refilled per draw. Scratch, not state.
static double plot_times[MAX_PLOT_POINTS];
static double plot_values[MAX_PLOT_POINTS];

// Recorded while drawing, done once the frame is drawn: every chart call
// reloads the project arrays, and the rest of the frame is holding indices
// into them.
struct ChartAction
{
    int add_chart;    // flag
    int del_chart;    // chart index, -1 for nothing
    int apply_chart;  // chart index, -1 for nothing
    int add_series;   // tag index, -1 for nothing
    int del_series;   // tag index, -1 for nothing
    int color_series; // tag index, -1 for nothing
    unsigned int color;
};

// ---------------------------------------------------------------------------
//  Small pieces.
// ---------------------------------------------------------------------------

static ImVec4 rgb_to_vec4(unsigned int rgb)
{
    return ImVec4(((rgb >> 16) & 0xff) / 255.0f, ((rgb >> 8) & 0xff) / 255.0f,
                  (rgb & 0xff) / 255.0f, 1.0f);
}

// Clicking a swatch walks the preset palette (section 7.5). A stored color that
// is not in the table -- there is no way to make one yet, but a project file is
// a project file -- starts the walk at the beginning.
static unsigned int next_palette_color(unsigned int color)
{
    for (int i = 0; i < PALETTE_COUNT; i++)
    {
        if (plc_palette_color(i) == color)
        {
            return plc_palette_color(i + 1);
        }
    }
    return plc_palette_color(0);
}

// "PLC / Group / Tag", which is how a series has to read on a legend where two
// devices can both have a tag called Level.
static void tag_label(Project* project, int tag_index, char* buf, int size)
{
    Tag* t = &project->tags[tag_index];
    Group* g = &project->groups[t->group_index];
    Plc* c = &project->plcs[g->plc_index];

    snprintf(buf, (size_t)size, "%s / %s / %s", c->name, g->name, t->name);
}

static int chart_has_tag(Project* project, Chart* c, int tag_index)
{
    for (int s = 0; s < c->series_count; s++)
    {
        if (project->chart_tags[c->first_series + s].tag_index == tag_index)
        {
            return 1;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
//  The chart list. New and Delete live here; renaming is the editor's name
//  field, because a chart is edited in place and Apply is already the button
//  that writes one.
// ---------------------------------------------------------------------------

static void draw_list(Project* project, Ui* ui, int chart_index, ChartAction* act)
{
    for (int i = 0; i < project->chart_count; i++)
    {
        ImGui::PushID(i);
        if (ImGui::Selectable(project->charts[i].name, i == chart_index))
        {
            snprintf(ui->sel_chart, sizeof(ui->sel_chart), "%s", project->charts[i].name);
        }
        ImGui::PopID();
    }

    ImGui::Separator();
    ImGui::BeginDisabled(project->running != 0); // stopped only (7.5)

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##newchart", "new chart name", ui->new_chart_name,
                             sizeof(ui->new_chart_name));
    if (ImGui::Button("New chart"))
    {
        act->add_chart = 1;
    }

    ImGui::BeginDisabled(chart_index < 0);
    if (ImGui::Button("Delete chart"))
    {
        act->del_chart = chart_index;
    }
    ImGui::EndDisabled();

    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  The editor. Fields are staged in Ui and written by Apply, so a half-typed
//  window width is never a stored one.
// ---------------------------------------------------------------------------

static void draw_editor(Project* project, Ui* ui, int chart_index, ChartAction* act)
{
    Chart* c = &project->charts[chart_index];

    if (ui->chart_edit_id != c->id)
    {
        snprintf(ui->chart_name, sizeof(ui->chart_name), "%s", c->name);
        ui->chart_window_ms = c->window_ms;
        ui->chart_interval_ms = c->interval_ms;
        ui->chart_y_auto = c->y_auto;
        ui->chart_y_min = c->y_min;
        ui->chart_y_max = c->y_max;
        ui->chart_edit_id = c->id;
    }

    ImGui::BeginDisabled(project->running != 0); // stopped only (7.5)

    ImGui::SetNextItemWidth(ui_px(200.0f));
    ImGui::InputText("Name##chart", ui->chart_name, sizeof(ui->chart_name));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_px(130.0f));
    ImGui::InputInt("Window (ms)", &ui->chart_window_ms, 1000, 10000);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_px(130.0f));
    ImGui::InputInt("Interval (ms)", &ui->chart_interval_ms, 100, 1000);

    bool y_auto = (ui->chart_y_auto != 0);
    if (ImGui::Checkbox("Y auto", &y_auto))
    {
        ui->chart_y_auto = y_auto ? 1 : 0;
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(y_auto);
    ImGui::SetNextItemWidth(ui_px(110.0f));
    ImGui::InputDouble("Y min", &ui->chart_y_min, 0.0, 0.0, "%.3f");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_px(110.0f));
    ImGui::InputDouble("Y max", &ui->chart_y_max, 0.0, 0.0, "%.3f");
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Button("Apply"))
    {
        act->apply_chart = chart_index;
    }

    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  The series list, and the combo that adds one.
// ---------------------------------------------------------------------------

static void draw_series(Project* project, Ui* ui, int chart_index, ChartAction* act)
{
    Chart* c = &project->charts[chart_index];
    char label[MAX_NAME * 3 + 8];

    ImGui::BeginDisabled(project->running != 0); // stopped only (7.5)

    for (int s = 0; s < c->series_count; s++)
    {
        ChartTag* ct = &project->chart_tags[c->first_series + s];

        ImGui::PushID(s);
        if (ImGui::ColorButton("##swatch", rgb_to_vec4(ct->color), ImGuiColorEditFlags_NoTooltip,
                               ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight())))
        {
            act->color_series = ct->tag_index;
            act->color = next_palette_color(ct->color);
        }
        ImGui::SameLine();

        tag_label(project, ct->tag_index, label, sizeof(label));
        ImGui::TextUnformatted(label);
        ImGui::SameLine();

        if (ImGui::SmallButton("remove"))
        {
            act->del_series = ct->tag_index;
        }
        ImGui::PopID();
    }

    if (c->series_count == 0)
    {
        ImGui::TextColored(theme_colors().dim, "no series yet");
    }

    // The combo holds a tag index across frames, which nothing else in the GUI
    // does (section 7.3). It is a cursor rather than a selection -- nothing is
    // stored against it -- so it is validated here instead of being carried as
    // a name.
    if (ui->add_series_tag < 0 || ui->add_series_tag >= project->tag_count)
    {
        ui->add_series_tag = 0;
    }

    if (project->tag_count > 0)
    {
        tag_label(project, ui->add_series_tag, label, sizeof(label));
        ImGui::SetNextItemWidth(ui_px(320.0f));
        if (ImGui::BeginCombo("##series", label))
        {
            for (int i = 0; i < project->tag_count; i++)
            {
                if (chart_has_tag(project, c, i))
                {
                    continue;
                }
                tag_label(project, i, label, sizeof(label));
                ImGui::PushID(i);
                if (ImGui::Selectable(label, i == ui->add_series_tag))
                {
                    ui->add_series_tag = i;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(chart_has_tag(project, c, ui->add_series_tag) != 0);
        if (ImGui::Button("Add series"))
        {
            act->add_series = ui->add_series_tag;
        }
        ImGui::EndDisabled();
    }
    else
    {
        ImGui::TextColored(theme_colors().dim, "no tags configured");
    }

    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  The plot. Re-queried every frame, on purpose, the same as the tag table.
// ---------------------------------------------------------------------------

static void draw_plot(Project* project, Ui* ui, int chart_index)
{
    Chart* c = &project->charts[chart_index];
    char label[MAX_NAME * 3 + 8];

    // Live, the window slides with the clock. Paused or stopped it holds still, so
    // the axes belong to whoever is looking and any part of the history can be
    // reached by dragging and scrolling.
    bool live = project->running && !ui->chart_paused;
    if (ui->chart_view_id != c->id)
    {
        ui->chart_view_id = c->id;
        ui->chart_refit = 1;
    }

    if (project->running)
    {
        if (ImGui::Button(ui->chart_paused ? "Resume" : "Pause"))
        {
            ui->chart_paused = !ui->chart_paused;
        }
        ImGui::SameLine();
    }
    if (live)
    {
        ImGui::TextColored(theme_colors().dim, "live");
    }
    else
    {
        if (ImGui::Button("Go to newest"))
        {
            ui->chart_refit = 1;
        }
        ImGui::SameLine();
        ImGui::TextColored(theme_colors().dim, "drag to move, scroll to zoom");
    }

    if (!ImPlot::BeginPlot("##plot", ImVec2(-1.0f, -1.0f)))
    {
        return;
    }

    int64_t newest_ms = project->recorded_to_ms ? project->recorded_to_ms : plc_wall_ms();
    ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);
    if (live || ui->chart_refit)
    {
        ImPlot::SetupAxisLimits(ImAxis_X1, (double)(newest_ms - c->window_ms) / 1000.0,
                                (double)newest_ms / 1000.0, ImPlotCond_Always);
        ui->chart_refit = 0;
    }
    if (c->y_auto)
    {
        ImPlot::SetupAxis(ImAxis_Y1, nullptr, ImPlotAxisFlags_AutoFit);
    }
    else
    {
        ImPlot::SetupAxisLimits(ImAxis_Y1, c->y_min, c->y_max, ImPlotCond_Always);
    }

    // Whatever part of the history is on screen, and nothing past the last tick:
    // a held value drawn beyond it would claim data nobody read.
    ImPlotRect view = ImPlot::GetPlotLimits();
    int64_t from_ms = (int64_t)(view.X.Min * 1000.0);
    int64_t to_ms = (int64_t)(view.X.Max * 1000.0);
    if (to_ms > newest_ms)
    {
        to_ms = newest_ms;
    }

    for (int s = 0; s < c->series_count; s++)
    {
        ChartTag* ct = &project->chart_tags[c->first_series + s];

        // A bool is one or the other, so it steps. Numbers join up from poll to
        // poll. A bad row came back NaN, which draws as a gap (section 7.5).
        bool steps = project->tags[ct->tag_index].type == TAG_BOOL;
        int n = steps ? project_series(project, ct->tag_index, from_ms, to_ms, c->interval_ms,
                                       plot_times, plot_values, MAX_PLOT_POINTS)
                      : project_curve(project, ct->tag_index, from_ms, to_ms, c->interval_ms,
                                      plot_times, plot_values, MAX_PLOT_POINTS);
        if (n <= 0)
        {
            continue;
        }

        ImPlotSpec spec;
        spec.LineColor = rgb_to_vec4(ct->color);
        spec.LineWeight = ui_px(2.0f);

        tag_label(project, ct->tag_index, label, sizeof(label));
        if (steps)
        {
            ImPlot::PlotStairs(label, plot_times, plot_values, n, spec);
        }
        else
        {
            ImPlot::PlotLine(label, plot_times, plot_values, n, spec);
        }
    }

    ImPlot::EndPlot();
}

// ---------------------------------------------------------------------------
//  What the frame asked for, done now that the frame is drawn.
// ---------------------------------------------------------------------------

static void apply(Project* project, Ui* ui, int chart_index, ChartAction* act)
{
    if (act->add_chart)
    {
        int added = project_add_chart(project, ui->new_chart_name, NEW_CHART_WINDOW_MS,
                                      NEW_CHART_INTERVAL_MS);
        if (added < 0)
        {
            ui_error(ui);
            return;
        }
        snprintf(ui->sel_chart, sizeof(ui->sel_chart), "%s", project->charts[added].name);
        ui->chart_edit_id = 0; // reload the editor from the new chart
        ui_status(ui, "added chart %s", project->charts[added].name);
        ui->new_chart_name[0] = 0;
        return;
    }

    if (act->apply_chart >= 0)
    {
        if (project_update_chart(project, act->apply_chart, ui->chart_name, ui->chart_window_ms,
                                 ui->chart_interval_ms, ui->chart_y_auto, ui->chart_y_min,
                                 ui->chart_y_max) < 0)
        {
            ui_error(ui);
            return;
        }
        snprintf(ui->sel_chart, sizeof(ui->sel_chart), "%s", ui->chart_name);
        ui->chart_edit_id = 0; // reload, in case a value was clamped
        ui->chart_refit = 1;
        ui_status(ui, "saved chart %s", ui->chart_name);
        return;
    }

    if (act->del_chart >= 0)
    {
        char name[MAX_NAME];
        snprintf(name, sizeof(name), "%s", project->charts[act->del_chart].name);
        if (project_delete_chart(project, act->del_chart) < 0)
        {
            ui_error(ui);
        }
        else
        {
            ui_status(ui, "deleted chart %s", name);
        }
        ui->sel_chart[0] = 0;
        ui->chart_edit_id = 0;
        return;
    }

    if (chart_index < 0)
    {
        return;
    }

    if (act->add_series >= 0)
    {
        unsigned int color = plc_palette_color(project->charts[chart_index].series_count);
        if (project_add_chart_tag(project, chart_index, act->add_series, color) < 0)
        {
            ui_error(ui);
        }
        else
        {
            ui_status(ui, "added a series");
        }
        return;
    }

    if (act->del_series >= 0)
    {
        if (project_delete_chart_tag(project, chart_index, act->del_series) < 0)
        {
            ui_error(ui);
        }
        else
        {
            ui_status(ui, "removed a series");
        }
        return;
    }

    if (act->color_series >= 0)
    {
        if (project_set_chart_color(project, chart_index, act->color_series, act->color) < 0)
        {
            ui_error(ui);
        }
    }
}

// ---------------------------------------------------------------------------

void ui_charts(Project* project, Ui* ui)
{
    ChartAction act;
    int chart_index = -1;

    if (!project->db)
    {
        ImGui::TextUnformatted("No project open. File > New or File > Open.");
        return;
    }

    // Held by name, re-found every frame, cleared when it stops resolving.
    if (ui->sel_chart[0])
    {
        chart_index = project_find_chart(project, ui->sel_chart);
        if (chart_index < 0)
        {
            ui->sel_chart[0] = 0;
        }
    }

    memset(&act, 0, sizeof(act));
    act.del_chart = act.apply_chart = -1;
    act.add_series = act.del_series = act.color_series = -1;

    ImGui::BeginChild("chartlist", ImVec2(ui_px(LIST_WIDTH), 0.0f), ImGuiChildFlags_Borders);
    draw_list(project, ui, chart_index, &act);
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("chart", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    if (chart_index < 0)
    {
        ImGui::TextColored(theme_colors().dim, "Select a chart, or make one.");
    }
    else
    {
        draw_editor(project, ui, chart_index, &act);
        ImGui::Separator();
        draw_series(project, ui, chart_index, &act);
        ImGui::Separator();
        draw_plot(project, ui, chart_index);
    }
    ImGui::EndChild();

    apply(project, ui, chart_index, &act);
}
