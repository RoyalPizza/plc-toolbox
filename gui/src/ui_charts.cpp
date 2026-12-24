// The Charts page: one toolbar, the names of the series, and the plot in all the
// room that is left. Choosing tags and settings are popups. See
// docs/gui-design.md section 7.5.
//
// A chart, unlike a device, is edited in place -- turning its knobs cascades
// nothing -- so the settings stage their fields and Save writes them. Chart CRUD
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
#include <time.h>

#define CHART_COMBO_WIDTH 220.0f
#define FIELD_WIDTH 160.0f
#define TAG_LIST_ROWS 14
#define MAX_WINDOW_SECONDS (7 * 24 * 3600)
#define CURSOR_VALUE_WIDTH 90.0f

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

// The tag's name, with its PLC in front only when there is more than one PLC to
// tell apart.
static void tag_label(const Project* project, int tag_index, char* buf, int size)
{
    const Tag* t = &project->tags[tag_index];
    const Plc* plc = &project->plcs[project->groups[t->group_index].plc_index];
    if (project->plc_count > 1)
    {
        snprintf(buf, (size_t)size, "%s / %s", plc->name, t->name);
        return;
    }
    snprintf(buf, (size_t)size, "%s", t->name);
}

// Keyed by id as well as index, since indices move when tags are added or deleted.
static bool series_is_hidden(const Project* project, const Ui* ui, int tag_index)
{
    return ui->hidden_tag_id[tag_index] == project->tags[tag_index].id;
}

// ---------------------------------------------------------------------------
//  The popups: a new chart, which tags are on this one, and its settings.
// ---------------------------------------------------------------------------

static void draw_new_popup(Ui* ui, ChartAction* act)
{
    if (!ImGui::BeginPopup("newchart"))
    {
        return;
    }
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(ui_px(CHART_COMBO_WIDTH));
    bool entered =
        ImGui::InputTextWithHint("##name", "chart name", ui->new_chart_name,
                                 sizeof(ui->new_chart_name), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Create") || entered)
    {
        act->add_chart = 1;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Every tag in the project, ticked if it is on the chart. Clicking the colour of
// a ticked one changes it.
static void draw_tags_popup(Project* project, int chart_index, ChartAction* act)
{
    if (!ImGui::BeginPopup("charttags"))
    {
        return;
    }
    Chart* c = &project->charts[chart_index];
    char label[MAX_NAME * 2 + 8];
    if (project->tag_count == 0)
    {
        ImGui::TextUnformatted("Add tags on the Tags page first.");
    }

    float row = ImGui::GetFrameHeight();
    bool scrolls = project->tag_count > TAG_LIST_ROWS;
    if (scrolls)
    {
        ImGui::BeginChild("list", ImVec2(ui_px(560.0f), row * TAG_LIST_ROWS));
    }
    for (int i = 0; i < project->tag_count; i++)
    {
        const ChartTag* on_chart = nullptr;
        for (int s = 0; s < c->series_count; s++)
        {
            if (project->chart_tags[c->first_series + s].tag_index == i)
            {
                on_chart = &project->chart_tags[c->first_series + s];
            }
        }

        ImGui::PushID(i);
        bool ticked = on_chart != nullptr;
        if (ImGui::Checkbox("##on", &ticked))
        {
            (ticked ? act->add_series : act->del_series) = i;
        }
        ImGui::SameLine();
        if (on_chart == nullptr)
        {
            ImGui::Dummy(ImVec2(row, row));
        }
        else if (ImGui::ColorButton("##color", rgb_to_vec4(on_chart->color),
                                    ImGuiColorEditFlags_NoTooltip, ImVec2(row, row)))
        {
            act->color_series = i;
            act->color = next_palette_color(on_chart->color);
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        tag_label(project, i, label, sizeof(label));
        ImGui::TextUnformatted(label);
        ImGui::PopID();
    }
    if (scrolls)
    {
        ImGui::EndChild();
    }
    ImGui::EndPopup();
}

// Fields are staged in Ui and written by Save, so a half-typed number is never a
// stored one.
static void draw_settings_popup(Project* project, Ui* ui, int chart_index, ChartAction* act)
{
    if (!ImGui::BeginPopup("chartsettings"))
    {
        return;
    }
    Chart* c = &project->charts[chart_index];
    if (ui->chart_edit_id != c->id || ImGui::IsWindowAppearing())
    {
        snprintf(ui->chart_name, sizeof(ui->chart_name), "%s", c->name);
        ui->chart_window_ms = c->window_ms;
        ui->chart_interval_ms = c->interval_ms;
        ui->chart_y_auto = c->y_auto;
        ui->chart_y_min = c->y_min;
        ui->chart_y_max = c->y_max;
        ui->chart_edit_id = c->id;
    }

    ImGui::PushItemWidth(ui_px(FIELD_WIDTH));
    ImGui::InputText("Name", ui->chart_name, sizeof(ui->chart_name));
    int seconds = ui->chart_window_ms / 1000;
    if (ImGui::InputInt("Seconds shown", &seconds, 10, 60))
    {
        seconds = seconds < 1 ? 1 : seconds > MAX_WINDOW_SECONDS ? MAX_WINDOW_SECONDS : seconds;
        ui->chart_window_ms = seconds * 1000;
    }
    bool y_auto = ui->chart_y_auto != 0;
    if (ImGui::Checkbox("Fit the scale to the values", &y_auto))
    {
        ui->chart_y_auto = y_auto ? 1 : 0;
    }
    ImGui::BeginDisabled(y_auto);
    ImGui::InputDouble("Lowest", &ui->chart_y_min, 0.0, 0.0, "%.3f");
    ImGui::InputDouble("Highest", &ui->chart_y_max, 0.0, 0.0, "%.3f");
    ImGui::EndDisabled();
    ImGui::PopItemWidth();

    if (ImGui::Button("Save"))
    {
        act->apply_chart = chart_index;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete chart"))
    {
        act->del_chart = chart_index;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------
//  The toolbar: which chart, what is on it, and moving through time.
// ---------------------------------------------------------------------------

// A button that opens a popup, greyed out while recording (stopped only, 7.5).
static void popup_button(const Project* project, const char* text, const char* popup)
{
    ImGui::SameLine();
    ImGui::BeginDisabled(project->running != 0);
    if (ImGui::Button(text))
    {
        ImGui::OpenPopup(popup);
    }
    ImGui::EndDisabled();
    if (project->running && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Stop recording to change this");
    }

    // The popup is drawn next; open it under its button, not over it.
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y));
}

static void draw_toolbar(Project* project, Ui* ui, int chart_index, ChartAction* act)
{
    ImGui::SetNextItemWidth(ui_px(CHART_COMBO_WIDTH));
    if (ImGui::BeginCombo("##chart",
                          chart_index < 0 ? "no chart" : project->charts[chart_index].name))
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
        ImGui::EndCombo();
    }

    popup_button(project, "New chart", "newchart");
    draw_new_popup(ui, act);
    if (chart_index < 0)
    {
        return;
    }
    popup_button(project, "Choose tags", "charttags");
    draw_tags_popup(project, chart_index, act);
    popup_button(project, "Settings", "chartsettings");
    draw_settings_popup(project, ui, chart_index, act);

    ImGui::SameLine(0.0f, ui_px(24.0f));
    if (project->running)
    {
        if (ImGui::Button(ui->chart_paused ? "Resume" : "Pause"))
        {
            ui->chart_paused = !ui->chart_paused;
        }
        ImGui::SameLine();
    }
    if (project->running && !ui->chart_paused)
    {
        ImGui::TextColored(theme_colors().dim, "live");
        return;
    }
    if (ImGui::Button("Go to newest"))
    {
        ui->chart_refit = 1;
    }
    ImGui::SameLine();
    ImGui::TextColored(theme_colors().dim, "drag to move, scroll to zoom");
}

// The names of the series, wrapped over as many lines as they need. Ours rather
// than ImPlot's, which sits on top of the data. Clicking one hides its line.
static void draw_legend(Project* project, Ui* ui, int chart_index)
{
    const Chart* c = &project->charts[chart_index];
    char label[MAX_NAME * 2 + 8];
    if (c->series_count == 0)
    {
        ImGui::TextColored(theme_colors().dim, "No tags on this chart yet. Press Choose tags.");
        return;
    }

    float swatch = ImGui::GetTextLineHeight();
    float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    for (int s = 0; s < c->series_count; s++)
    {
        const ChartTag* ct = &project->chart_tags[c->first_series + s];
        tag_label(project, ct->tag_index, label, sizeof(label));
        float width = swatch + gap + ImGui::CalcTextSize(label).x;
        if (s > 0 && ImGui::GetItemRectMax().x + ui_px(20.0f) + width < right)
        {
            ImGui::SameLine(0.0f, ui_px(20.0f));
        }

        ImGui::PushID(s);
        ImVec2 at = ImGui::GetCursorScreenPos();
        bool hidden = series_is_hidden(project, ui, ct->tag_index);
        if (ImGui::InvisibleButton("##name", ImVec2(width, swatch)))
        {
            ui->hidden_tag_id[ct->tag_index] = hidden ? 0 : project->tags[ct->tag_index].id;
        }
        ImGui::SetItemTooltip(hidden ? "Click to show" : "Click to hide");
        ImU32 dim = ImGui::GetColorU32(theme_colors().dim);
        ImGui::GetWindowDrawList()->AddRectFilled(
            at, ImVec2(at.x + swatch, at.y + swatch),
            hidden ? dim : ImGui::GetColorU32(rgb_to_vec4(ct->color)), ui_px(3.0f));
        ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + swatch + gap, at.y),
                                            hidden ? dim : ImGui::GetColorU32(ImGuiCol_Text),
                                            label);
        ImGui::PopID();
    }
}

// ---------------------------------------------------------------------------
//  The plot. Re-queried every frame, on purpose, the same as the tag table.
// ---------------------------------------------------------------------------

// A line under the mouse, and what every series was at that moment. The values
// are the recorded ones, not read off the drawn line.
static void draw_cursor(Project* project, const Ui* ui, const Chart* c, int64_t newest_ms)
{
    double at_seconds = ImPlot::GetPlotMousePos().x;
    int64_t at_ms = (int64_t)(at_seconds * 1000.0);

    ImPlotRect view = ImPlot::GetPlotLimits();
    ImPlot::PushPlotClipRect();
    ImPlot::GetPlotDrawList()->AddLine(ImPlot::PlotToPixels(at_seconds, view.Y.Min),
                                       ImPlot::PlotToPixels(at_seconds, view.Y.Max),
                                       ImGui::GetColorU32(ImGuiCol_TextDisabled));
    ImPlot::PopPlotClipRect();

    if (!ImGui::BeginTooltip())
    {
        return;
    }
    time_t seconds = (time_t)(at_ms / 1000);
    struct tm local = {};
    localtime_s(&local, &seconds);
    ImGui::Text("%02d:%02d:%02d.%03d", local.tm_hour, local.tm_min, local.tm_sec,
                (int)(at_ms % 1000));
    ImGui::Separator();

    for (int s = 0; s < c->series_count; s++)
    {
        const ChartTag* ct = &project->chart_tags[c->first_series + s];
        if (series_is_hidden(project, ui, ct->tag_index))
        {
            continue;
        }
        char text[64] = "no data";
        Value v = {};
        if (at_ms <= newest_ms && project_value_at(project, ct->tag_index, at_ms, &v) > 0 &&
            v.good)
        {
            plc_value_text(v, text, sizeof(text));
        }
        ImGui::TextColored(rgb_to_vec4(ct->color), "%s", text);
        ImGui::SameLine(ui_px(CURSOR_VALUE_WIDTH));
        char label[MAX_NAME * 2 + 8];
        tag_label(project, ct->tag_index, label, sizeof(label));
        ImGui::TextUnformatted(label);
    }
    ImGui::EndTooltip();
}

static void draw_plot(Project* project, Ui* ui, int chart_index)
{
    Chart* c = &project->charts[chart_index];
    char label[MAX_NAME * 2 + 8];

    // Live, the window slides with the clock. Paused or stopped it holds still, so
    // the axes belong to whoever is looking and any part of the history can be
    // reached by dragging and scrolling.
    bool live = project->running && !ui->chart_paused;
    if (ui->chart_view_id != c->id)
    {
        ui->chart_view_id = c->id;
        ui->chart_refit = 1;
    }

    if (!ImPlot::BeginPlot("##plot", ImVec2(-1.0f, -1.0f),
                           ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText))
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

        if (series_is_hidden(project, ui, ct->tag_index))
        {
            continue;
        }

        // A bool is one or the other, so it steps. Numbers join up from poll to
        // poll. A bad row came back NaN, which draws as a gap (section 7.5).
        bool steps = project->tags[ct->tag_index].type == TAG_BOOL;
        int n = project_curve(project, ct->tag_index, from_ms, to_ms, c->interval_ms, plot_times,
                              plot_values, MAX_PLOT_POINTS);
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

    if (ImPlot::IsPlotHovered())
    {
        draw_cursor(project, ui, c, newest_ms);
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

    if (chart_index < 0 && project->chart_count > 0)
    {
        chart_index = 0;
        snprintf(ui->sel_chart, sizeof(ui->sel_chart), "%s", project->charts[0].name);
    }

    memset(&act, 0, sizeof(act));
    act.del_chart = act.apply_chart = -1;
    act.add_series = act.del_series = act.color_series = -1;

    draw_toolbar(project, ui, chart_index, &act);
    if (chart_index < 0)
    {
        ImGui::TextColored(theme_colors().dim, "No chart yet. Press New chart.");
    }
    else
    {
        draw_legend(project, ui, chart_index);
        ImGui::BeginChild("plot");
        draw_plot(project, ui, chart_index);
        ImGui::EndChild();
    }

    apply(project, ui, chart_index, &act);
}
