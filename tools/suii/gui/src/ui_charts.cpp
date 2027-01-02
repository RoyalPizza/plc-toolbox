// The Charts page. Each tag has a lane of its own, or they all share one plot; either way
// every plot shows the same stretch of time and moves together. Choosing tags and settings
// are popups. See docs/gui-design.md section 7.5.
//
// Chart CRUD is stopped-only, like every other configuration change; the plots draw either
// way, which is the point of them.

#include "icons.hpp"
#include "plc.hpp"
#include "project.hpp"
#include "theme.hpp"
#include "ui.hpp"

#include "imgui.h"
#include "implot.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define CHART_COMBO_WIDTH 180.0f
#define FIELD_WIDTH 160.0f
#define TAG_LIST_ROWS 14
#define MAX_WINDOW_SECONDS (7 * 24 * 3600)
#define CURSOR_VALUE_WIDTH 90.0f
#define LEGEND_MAX_SHARE 0.35f // of the page

#define LANE_PADDING 6.0f
#define LANE_SPACING 2.0f
#define NUMBER_LANE_SHARE 2.2f // an on/off lane is 1
#define MIN_LANE_HEIGHT 28.0f  // of an on/off lane
#define MAX_BOOL_HEIGHT 70.0f
#define TIME_AXIS_EXTRA 10.0f
#define NOTE_MARGIN 16.0f
#define SCROLL_STEP 60.0f
#define CURVE_PIXELS 1500    // a curve that moved by less than one of these is not read again
#define CURVE_BUDGET_MS 12.0 // a frame, for reading curves
#define BOX_PADDING 3.0f
#define BOX_SPACING 2.0f
#define BOX_DISTANCE 8.0f  // from the bar
#define BOX_MAX_SHARE 0.7f // of a plot's height, for all its boxes together
#define DOT_RADIUS 3.0f
#define MIN_VIEW_SECONDS 0.02
#define MAX_VIEW_SECONDS (366.0 * 24 * 3600)

// What a brand new chart opens at. The interval is the finest detail drawn, so it is kept near
// the poll rates people use: a slower one hides changes that were recorded.
#define NEW_CHART_WINDOW_MS 60000
#define NEW_CHART_INTERVAL_MS 100

// The curves on screen, by tag index. Reading one costs up to a few milliseconds, and the engine
// waits for the frame, so one is kept until it would look different: section 7.5. Whose it is
// stands in Ui, so that a change of project empties them all.
struct KeptCurve
{
    double times[MAX_PLOT_POINTS];
    double values[MAX_PLOT_POINTS];
    int count;
    int64_t from_ms, to_ms; // what was asked for
    int type;
    int value_rows; // in the project at the time
};

static KeptCurve kept_curves[MAX_TAGS];
static double curve_budget_ms; // left for reading curves in this frame

// Where the bar crosses a curve, in pixels, and the box beside it.
struct Crossing
{
    ImU32 color;
    float y;
    float box_y;
    float width;
    char text[64];
};

static Crossing crossings[MAX_TAGS];
static ImVec2 tooltip_size; // as it was in the frame before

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

static ChartAction action;

// Where the mouse is on whichever plot it is over, and where the plots are.
struct PlotMouse
{
    bool hovered;
    double time; // unix seconds
    float plot_x, plot_width;
    float boxes_from, boxes_to; // the values beside the bar, on the plot under the mouse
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

// Popups all open from ui_charts, whatever asked for them, so they share one ID scope.
static void open_popup(Ui* ui, const char* name, ImVec2 at)
{
    ui->chart_popup = name;
    ui->chart_popup_x = at.x;
    ui->chart_popup_y = at.y;
}

// Held by name, re-found every frame. The first chart stands in for none.
static int current_chart(Project* project, Ui* ui)
{
    int chart_index = ui->sel_chart[0] ? project_find_chart(project, ui->sel_chart) : -1;
    if (chart_index < 0 && project->chart_count > 0)
    {
        chart_index = 0;
        snprintf(ui->sel_chart, sizeof(ui->sel_chart), "%s", project->charts[0].name);
    }
    return chart_index;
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
        float widest = 0.0f;
        for (int i = 0; i < project->tag_count; i++)
        {
            tag_label(project, i, label, sizeof(label));
            float width = ImGui::CalcTextSize(label).x;
            widest = width > widest ? width : widest;
        }
        const ImGuiStyle& style = ImGui::GetStyle();
        float list_width = widest + 2.0f * (row + style.ItemSpacing.x) + style.ScrollbarSize;
        float most = ImGui::GetMainViewport()->WorkSize.x * 0.8f;
        ImGui::BeginChild("list",
                          ImVec2(list_width < most ? list_width : most, row * TAG_LIST_ROWS),
                          ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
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

// Right-clicking a plot. The settings live here, so they take no room on the page.
static void draw_menu_popup(Project* project, Ui* ui)
{
    if (!ImGui::BeginPopup("chartmenu"))
    {
        return;
    }
    bool stopped = project->running == 0;
    const char* note = stopped ? nullptr : "stop recording first";
    const char* next = nullptr;
    if (ImGui::MenuItem("Chart settings...", note, false, stopped))
    {
        next = "chartsettings";
    }
    if (ImGui::MenuItem("Choose tags...", note, false, stopped))
    {
        next = "charttags";
    }
    ImGui::Separator();
    if (ImGui::MenuItem("A lane for each tag", nullptr, ui->chart_together == 0))
    {
        ui->chart_together = !ui->chart_together;
    }
    if (next != nullptr)
    {
        ImVec2 at = ImGui::GetWindowPos();
        open_popup(ui, next, at);
    }
    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------
//  Moving through time. Every plot shows the same span, chart_from to chart_to.
// ---------------------------------------------------------------------------

static void remember_view(Ui* ui)
{
    if (ui->chart_back_count == CHART_BACK_MAX)
    {
        memmove(ui->chart_back, ui->chart_back + 1,
                sizeof(ui->chart_back[0]) * (CHART_BACK_MAX - 1));
        ui->chart_back_count--;
    }
    ui->chart_back[ui->chart_back_count].from = ui->chart_from;
    ui->chart_back[ui->chart_back_count].to = ui->chart_to;
    ui->chart_back_count++;
}

// About the middle. Live, the right edge goes back to now by itself.
static void zoom(Ui* ui, double factor)
{
    double middle = (ui->chart_from + ui->chart_to) / 2.0;
    double half = (ui->chart_to - ui->chart_from) / 2.0 * factor;
    if (half * 2.0 < MIN_VIEW_SECONDS || half * 2.0 > MAX_VIEW_SECONDS)
    {
        return;
    }
    remember_view(ui);
    ui->chart_from = middle - half;
    ui->chart_to = middle + half;
}

// Live, the view slides with the clock and keeps whatever width it was zoomed to. Paused or
// stopped it holds still.
static void follow_time(Project* project, Ui* ui, const Chart* c, int64_t newest_ms)
{
    if (ui->chart_view_id != c->id)
    {
        ui->chart_view_id = c->id;
        ui->chart_refit = 1;
        ui->chart_back_count = 0;
    }
    bool live = project->running && !ui->chart_paused;
    double newest = (double)newest_ms / 1000.0;
    if (ui->chart_refit)
    {
        ui->chart_from = newest - (double)c->window_ms / 1000.0;
        ui->chart_to = newest;
        ui->chart_refit = 0;
    }
    else if (live)
    {
        ui->chart_from = newest - (ui->chart_to - ui->chart_from);
        ui->chart_to = newest;
    }
}

// ---------------------------------------------------------------------------
//  This page's part of the toolbar.
// ---------------------------------------------------------------------------

static void draw_chart_combo(Project* project, Ui* ui, int chart_index)
{
    ImGui::SetNextItemWidth(ui_px(CHART_COMBO_WIDTH));
    bool open = ImGui::BeginCombo("##chart", chart_index < 0 ? "no chart"
                                                             : project->charts[chart_index].name);
    ImVec2 below(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y);
    if (!open)
    {
        return;
    }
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
    ImGui::BeginDisabled(project->running != 0);
    if (ImGui::Selectable(ICON_NEW "  New chart..."))
    {
        open_popup(ui, "newchart", below);
    }
    ImGui::EndDisabled();
    ImGui::EndCombo();
}

void ui_charts_toolbar(Project* project, Ui* ui)
{
    int chart_index = current_chart(project, ui);
    draw_chart_combo(project, ui, chart_index);

    ImGui::BeginDisabled(chart_index < 0);
    ImGui::SameLine();
    ImVec2 below = ImGui::GetCursorScreenPos();
    below.y += ImGui::GetFrameHeight();
    ImGui::BeginDisabled(project->running != 0);
    if (theme_tool_button(ICON_CHOOSE, TOOL_LEMON, false,
                          project->running ? "Choose tags (stop recording first)"
                                           : "Choose the tags on this chart"))
    {
        open_popup(ui, "charttags", below);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (theme_tool_button(ICON_LANES, TOOL_LAVENDER, ui->chart_together == 0,
                          "A lane for each tag, or all of them on one scale"))
    {
        ui->chart_together = !ui->chart_together;
    }

    theme_tool_gap();
    if (theme_tool_button(ICON_HAND, TOOL_MARIGOLD, ui->chart_select == 0, "Drag to move"))
    {
        ui->chart_select = 0;
    }
    ImGui::SameLine();
    if (theme_tool_button(ICON_SELECT, TOOL_TEAL, ui->chart_select != 0,
                          "Drag over a stretch of time to zoom into it"))
    {
        ui->chart_select = 1;
    }

    theme_tool_gap();
    if (theme_tool_button(ICON_ZOOM_OUT, TOOL_BLUE, false, "Zoom out (or the mouse wheel)"))
    {
        zoom(ui, 2.0);
    }
    ImGui::SameLine();
    if (theme_tool_button(ICON_ZOOM_IN, TOOL_BLUE, false, "Zoom in (or the mouse wheel)"))
    {
        zoom(ui, 0.5);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(ui->chart_back_count == 0);
    if (theme_tool_button(ICON_BACK, TOOL_BLUE, false, "Back to the view before"))
    {
        ui->chart_back_count--;
        ui->chart_from = ui->chart_back[ui->chart_back_count].from;
        ui->chart_to = ui->chart_back[ui->chart_back_count].to;
    }
    ImGui::EndDisabled();

    theme_tool_gap();
    ImGui::BeginDisabled(!project->running);
    if (theme_tool_button(ui->chart_paused ? ICON_PLAY : ICON_PAUSE, TOOL_MINT,
                          project->running && ui->chart_paused,
                          ui->chart_paused ? "Follow the newest values again"
                                           : "Hold the chart still; recording carries on"))
    {
        ui->chart_paused = !ui->chart_paused;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (theme_tool_button(ICON_NEWEST, TOOL_MINT, false, "Go to the newest values"))
    {
        ui->chart_refit = 1;
        ui->chart_paused = 0;
    }
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------
//  The names. In lanes each one heads its own lane; together they are a legend.
// ---------------------------------------------------------------------------

static void draw_swatch(ImVec2 at, float size, ImU32 color)
{
    ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + size, at.y + size), color,
                                              ui_px(3.0f));
}

// Wrapped over as many lines as they need. Clicking one hides its line.
static void draw_legend(Project* project, Ui* ui, const Chart* c)
{
    char label[MAX_NAME * 2 + 8];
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
        draw_swatch(at, swatch, hidden ? dim : ImGui::GetColorU32(rgb_to_vec4(ct->color)));
        ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + swatch + gap, at.y),
                                            hidden ? dim : ImGui::GetColorU32(ImGuiCol_Text),
                                            label);
        ImGui::PopID();
    }
}

// What a series was at a moment, as recorded: not read off the drawn line. False if nobody knows.
static bool value_text(Project* project, int tag_index, int64_t at_ms, int64_t newest_ms,
                       char* text, int size)
{
    Value v = {};
    if (at_ms <= newest_ms && project_value_at(project, tag_index, at_ms, &v) > 0 && v.good)
    {
        plc_value_text(v, text, size);
        return true;
    }
    snprintf(text, (size_t)size, "no data");
    return false;
}

// Swatch and name on the left, the newest value on the right.
static void draw_lane_header(Project* project, const ChartTag* ct, int64_t newest_ms)
{
    char label[MAX_NAME * 2 + 8];
    char text[64];
    tag_label(project, ct->tag_index, label, sizeof(label));
    value_text(project, ct->tag_index, newest_ms, newest_ms, text, sizeof(text));

    ImVec2 at = ImGui::GetCursorScreenPos();
    float line = ImGui::GetTextLineHeight();
    float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    float right = at.x + ImGui::GetContentRegionAvail().x - ui_px(LANE_PADDING);
    float value_x = right - ImGui::CalcTextSize(text).x;
    ImU32 color = ImGui::GetColorU32(rgb_to_vec4(ct->color));
    ImDrawList* draw = ImGui::GetWindowDrawList();

    at.x += ui_px(LANE_PADDING);
    draw_swatch(at, line, color);
    float name_x = at.x + line + gap;
    char fitted[sizeof(label)];
    snprintf(fitted, sizeof(fitted), "%s", label);
    bool cut = ui_fit_name(fitted, sizeof(fitted), value_x - 2.0f * gap - name_x);
    draw->AddText(ImVec2(name_x, at.y), ImGui::GetColorU32(ImGuiCol_Text), fitted);
    draw->AddText(ImVec2(value_x, at.y), color, text);

    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, line));
    if (cut)
    {
        ImGui::SetItemTooltip("%s", label);
    }
}

// ---------------------------------------------------------------------------
//  The plots. Re-queried every frame, on purpose, the same as the tag table.
// ---------------------------------------------------------------------------

static double precise_ms()
{
    LARGE_INTEGER now, per_second;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&per_second);
    return 1000.0 * (double)now.QuadPart / (double)per_second.QuadPart;
}

static void clock_text(int64_t at_ms, char* text, int size)
{
    time_t seconds = (time_t)(at_ms / 1000);
    struct tm local = {};
    localtime_s(&local, &seconds);
    snprintf(text, (size_t)size, "%02d:%02d:%02d.%03d", local.tm_hour, local.tm_min, local.tm_sec,
             (int)(at_ms % 1000));
}

// Text in a frame of its own, over whatever is there.
static void draw_box(ImDrawList* draw, ImVec2 at, float width, ImU32 border, const char* text)
{
    ImVec2 to(at.x + width, at.y + ImGui::GetTextLineHeight() + 2.0f * ui_px(1.0f));
    draw->AddRectFilled(at, to, ImGui::GetColorU32(ImGuiCol_PopupBg), ui_px(BOX_PADDING));
    draw->AddRect(at, to, border, ui_px(BOX_PADDING));
    draw->AddText(ImVec2(at.x + ui_px(BOX_PADDING), at.y + ui_px(1.0f)),
                  ImGui::GetColorU32(ImGuiCol_Text), text);
}

static float box_width(const char* text)
{
    return ImGui::CalcTextSize(text).x + 2.0f * ui_px(BOX_PADDING);
}

// Next to the mouse, clear of the boxes: how long a stretch is selected, and with one plot for
// all of them, whose the values at the bar are.
static void draw_cursor_tooltip(Project* project, const Ui* ui, const Chart* c,
                                const PlotMouse* mouse, int64_t newest_ms)
{
    if (!ui->chart_selecting && !ui->chart_together)
    {
        return;
    }
    ImVec2 at = ImGui::GetMousePos();
    ImVec2 room = ImGui::GetMainViewport()->Size;
    float apart = ui_px(2.0f * BOX_DISTANCE);
    float right = fmaxf(at.x, mouse->boxes_to) + apart;
    float left = (mouse->boxes_to > 0.0f ? fminf(at.x, mouse->boxes_from) : at.x) - apart;
    bool fits = right + tooltip_size.x <= room.x;
    float x = fits ? right : fmaxf(0.0f, left - tooltip_size.x);
    float y = fmaxf(0.0f, fminf(at.y + apart, room.y - tooltip_size.y));
    ImGui::SetNextWindowPos(ImVec2(x, y));
    if (!ImGui::BeginTooltip())
    {
        return;
    }
    char text[64];
    clock_text(ui->chart_cursor_ms, text, sizeof(text));
    ImGui::TextUnformatted(text);
    if (ui->chart_selecting)
    {
        ImGui::Text("%.3f s selected", fabs(ui->chart_select_to - ui->chart_select_from));
    }
    if (ui->chart_together)
    {
        ImGui::Separator();
        for (int s = 0; s < c->series_count; s++)
        {
            const ChartTag* ct = &project->chart_tags[c->first_series + s];
            if (series_is_hidden(project, ui, ct->tag_index))
            {
                continue;
            }
            char label[MAX_NAME * 2 + 8];
            value_text(project, ct->tag_index, ui->chart_cursor_ms, newest_ms, text, sizeof(text));
            ImGui::TextColored(rgb_to_vec4(ct->color), "%s", text);
            ImGui::SameLine(ui_px(CURSOR_VALUE_WIDTH));
            tag_label(project, ct->tag_index, label, sizeof(label));
            ImGui::TextUnformatted(label);
        }
    }
    tooltip_size = ImGui::GetWindowSize();
    ImGui::EndTooltip();
}

// The bar and the stretch being selected, drawn on every plot.
static void draw_marks(const Ui* ui)
{
    ImPlotRect view = ImPlot::GetPlotLimits();
    ImDrawList* draw = ImPlot::GetPlotDrawList();
    ImPlot::PushPlotClipRect();
    if (ui->chart_selecting)
    {
        ImVec4 band = ImGui::GetStyle().Colors[ImGuiCol_PlotHistogram];
        band.w = 0.25f;
        ImVec2 a = ImPlot::PlotToPixels(ui->chart_select_from, view.Y.Max);
        ImVec2 b = ImPlot::PlotToPixels(ui->chart_select_to, view.Y.Min);
        draw->AddRectFilled(ImVec2(a.x < b.x ? a.x : b.x, a.y), ImVec2(a.x < b.x ? b.x : a.x, b.y),
                            ImGui::GetColorU32(band));
    }
    if (ui->chart_cursor_ms)
    {
        double at = (double)ui->chart_cursor_ms / 1000.0;
        draw->AddLine(
            ImPlot::PlotToPixels(at, view.Y.Min), ImPlot::PlotToPixels(at, view.Y.Max),
            ImGui::GetColorU32(ui->chart_pin_ms ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    }
    ImPlot::PopPlotClipRect();
}

// How high the line is at a moment, as it is drawn. False where there is none.
static bool curve_height(const KeptCurve& curve, double at, double* height)
{
    if (curve.count <= 0 || at < curve.times[0] || at > curve.times[curve.count - 1])
    {
        return false;
    }
    int low = 0; // the last point that is not later
    int high = curve.count;
    while (high - low > 1)
    {
        int middle = (low + high) / 2;
        (curve.times[middle] <= at ? low : high) = middle;
    }
    double value = curve.values[low];
    if (curve.type != TAG_BOOL && low + 1 < curve.count && curve.times[low] < at)
    {
        double part = (at - curve.times[low]) / (curve.times[low + 1] - curve.times[low]);
        value += part * (curve.values[low + 1] - value);
    }
    *height = value;
    return isfinite(value);
}

// Each box beside its line, moved no further than it takes for none to lie on another.
static void place_boxes(int count, float top, float bottom, float height)
{
    for (int i = 1; i < count; i++) // from the top down
    {
        Crossing moving = crossings[i];
        int to = i;
        for (; to > 0 && crossings[to - 1].y > moving.y; to--)
        {
            crossings[to] = crossings[to - 1];
        }
        crossings[to] = moving;
    }
    float step = height + ui_px(BOX_SPACING);
    for (int i = 0; i < count; i++)
    {
        float least = i > 0 ? crossings[i - 1].box_y + step : top;
        crossings[i].box_y = fmaxf(crossings[i].y - height / 2.0f, least);
    }
    for (int i = count - 1; i >= 0; i--)
    {
        float most = i + 1 < count ? crossings[i + 1].box_y - step : bottom - height;
        crossings[i].box_y = fminf(crossings[i].box_y, most);
    }
}

// The value of each series where the bar crosses its line. With more of them than there is room
// for, the first ones on the chart; the tooltip has the rest.
static void draw_values(Project* project, const Ui* ui, const ChartTag* series, int series_count,
                        int64_t newest_ms, PlotMouse* mouse)
{
    double at = (double)ui->chart_cursor_ms / 1000.0;
    ImPlotRect view = ImPlot::GetPlotLimits();
    if (ui->chart_cursor_ms == 0 || at < view.X.Min || at > view.X.Max)
    {
        return;
    }
    ImVec2 from = ImPlot::GetPlotPos();
    ImVec2 to(from.x + ImPlot::GetPlotSize().x, from.y + ImPlot::GetPlotSize().y);
    float height = ImGui::GetTextLineHeight() + 2.0f * ui_px(1.0f);
    int most = (int)((to.y - from.y) * BOX_MAX_SHARE / (height + ui_px(BOX_SPACING)));
    most = most < 1 ? 1 : most;

    int count = 0;
    float widest = 0.0f;
    for (int s = 0; s < series_count && count < most; s++)
    {
        int tag_index = series[s].tag_index;
        const KeptCurve& curve = kept_curves[tag_index];
        Crossing& crossing = crossings[count];
        double value = 0.0;
        if ((series_count > 1 && series_is_hidden(project, ui, tag_index)) ||
            ui->curve_tag_id[tag_index] != project->tags[tag_index].id ||
            !curve_height(curve, at, &value) ||
            !value_text(project, tag_index, ui->chart_cursor_ms, newest_ms, crossing.text,
                        sizeof(crossing.text)))
        {
            continue;
        }
        crossing.color = ImGui::GetColorU32(rgb_to_vec4(series[s].color));
        crossing.y = ImPlot::PlotToPixels(at, value).y;
        crossing.width = box_width(crossing.text);
        widest = fmaxf(widest, crossing.width);
        count++;
    }
    if (count == 0)
    {
        return;
    }
    place_boxes(count, from.y, to.y, height);

    float bar = ImPlot::PlotToPixels(at, view.Y.Min).x;
    float apart = ui_px(BOX_DISTANCE);
    bool left = bar + apart + widest > to.x && bar - from.x > to.x - bar;
    ImDrawList* draw = ImPlot::GetPlotDrawList();
    ImPlot::PushPlotClipRect();
    for (int i = 0; i < count; i++)
    {
        const Crossing& crossing = crossings[i];
        float x = left ? bar - apart - crossing.width : bar + apart;
        float edge = left ? bar - apart : bar + apart;
        ImVec2 dot(bar, crossing.y);
        draw->AddLine(dot, ImVec2(edge, crossing.box_y + height / 2.0f), crossing.color);
        draw->AddCircleFilled(dot, ui_px(DOT_RADIUS), crossing.color);
        draw_box(draw, ImVec2(x, crossing.box_y), crossing.width, crossing.color, crossing.text);
    }
    ImPlot::PopPlotClipRect();
    if (ImPlot::IsPlotHovered())
    {
        mouse->boxes_from = left ? bar - apart - widest : bar;
        mouse->boxes_to = left ? bar : bar + apart + widest;
    }
}

// Whether the kept curve would look the same as a new one: moved by less than a pixel or so,
// and, if nobody is recording, over the same rows.
static bool curve_is_fresh(const Project* project, const KeptCurve& curve, int64_t from_ms,
                           int64_t to_ms)
{
    int64_t pixel_ms = (to_ms - from_ms) / CURVE_PIXELS;
    int64_t from_moved = from_ms - curve.from_ms;
    int64_t to_moved = to_ms - curve.to_ms;
    if (from_moved < 0 || from_moved > pixel_ms || to_moved < 0 || to_moved > pixel_ms)
    {
        return false;
    }
    return project->running || curve.value_rows == project->value_rows;
}

// The curve to draw. When this frame has no time left to read it, the one from before does: it
// is still right where it reaches, and the next frame takes its turn.
static const KeptCurve* get_curve(Project* project, Ui* ui, int tag_index, int64_t from_ms,
                                  int64_t to_ms)
{
    KeptCurve& curve = kept_curves[tag_index];
    const Tag* tag = &project->tags[tag_index];
    bool is_its_own = ui->curve_tag_id[tag_index] == tag->id && curve.type == tag->type;
    if (is_its_own && curve_is_fresh(project, curve, from_ms, to_ms))
    {
        return &curve;
    }
    if (curve_budget_ms <= 0.0)
    {
        ui->more_to_draw = 1;
        return is_its_own ? &curve : nullptr;
    }

    double started_ms = precise_ms();
    curve.count = project_curve(project, tag_index, from_ms, to_ms, curve.times, curve.values,
                                MAX_PLOT_POINTS);
    curve.from_ms = from_ms;
    curve.to_ms = to_ms;
    curve.type = tag->type;
    curve.value_rows = project->value_rows;
    ui->curve_tag_id[tag_index] = tag->id;
    curve_budget_ms -= precise_ms() - started_ms;
    return &curve;
}

static void draw_series(Project* project, Ui* ui, const ChartTag* ct, int64_t newest_ms)
{
    // Nothing past the last tick: a held value drawn beyond it would claim data nobody read.
    int64_t from_ms = (int64_t)(ui->chart_from * 1000.0);
    int64_t to_ms = (int64_t)(ui->chart_to * 1000.0);
    to_ms = to_ms > newest_ms ? newest_ms : to_ms;
    const KeptCurve* curve = get_curve(project, ui, ct->tag_index, from_ms, to_ms);
    if (curve == nullptr || curve->count <= 0)
    {
        return;
    }

    ImPlotSpec spec;
    spec.LineColor = rgb_to_vec4(ct->color);
    spec.LineWeight = ui_px(2.0f);
    char id[32];
    snprintf(id, sizeof(id), "##series%d", ct->tag_index);

    // A bool is one or the other, so it steps. Numbers join up from poll to poll. A bad row
    // came back NaN, which draws as a gap (section 7.5).
    if (project->tags[ct->tag_index].type == TAG_BOOL)
    {
        ImPlot::PlotStairs(id, curve->times, curve->values, curve->count, spec);
    }
    else
    {
        ImPlot::PlotLine(id, curve->times, curve->values, curve->count, spec);
    }
}

static void setup_time_axis(Ui* ui, ImPlotAxisFlags flags)
{
    ImPlot::SetupAxis(ImAxis_X1, nullptr, flags);
    ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);
    ImPlot::SetupAxisLinks(ImAxis_X1, &ui->chart_from, &ui->chart_to);
    ImPlot::SetupAxisZoomConstraints(ImAxis_X1, MIN_VIEW_SECONDS, MAX_VIEW_SECONDS);
}

// One plot of one series or of all of them. Its time labels are the shared axis below.
static void draw_plot(Project* project, Ui* ui, const Chart* c, int first, int count, float height,
                      int64_t newest_ms, PlotMouse* mouse)
{
    ImPlotFlags flags = ImPlotFlags_CanvasOnly;
    if (ImGui::GetIO().KeyShift)
    {
        flags |= ImPlotFlags_NoInputs; // shift and the wheel scroll the lanes
    }
    if (!ImPlot::BeginPlot("##plot", ImVec2(-1.0f, height), flags))
    {
        return;
    }
    setup_time_axis(ui, ImPlotAxisFlags_NoTickLabels);

    const ChartTag* series = &project->chart_tags[c->first_series + first];
    if (count == 1 && project->tags[series->tag_index].type == TAG_BOOL)
    {
        const double ticks[] = { 0.0, 1.0 };
        const char* const names[] = { "0", "1" };
        ImPlot::SetupAxis(ImAxis_Y1, nullptr, ImPlotAxisFlags_Lock);
        ImPlot::SetupAxisLimits(ImAxis_Y1, -0.2, 1.2, ImPlotCond_Always);
        ImPlot::SetupAxisTicks(ImAxis_Y1, ticks, 2, names);
    }
    else if (c->y_auto)
    {
        ImPlot::SetupAxis(ImAxis_Y1, nullptr, ImPlotAxisFlags_AutoFit);
    }
    else
    {
        ImPlot::SetupAxisLimits(ImAxis_Y1, c->y_min, c->y_max, ImPlotCond_Always);
    }

    ImPlot::SetupAxisFormat(ImAxis_Y1, "%.7g"); // 1000000, not 1e+06

    for (int s = 0; s < count; s++)
    {
        if (count == 1 || !series_is_hidden(project, ui, series[s].tag_index))
        {
            draw_series(project, ui, &series[s], newest_ms);
        }
    }
    draw_marks(ui);
    draw_values(project, ui, series, count, newest_ms, mouse);

    mouse->plot_x = ImPlot::GetPlotPos().x;
    mouse->plot_width = ImPlot::GetPlotSize().x;
    if (ImPlot::IsPlotHovered())
    {
        mouse->hovered = true;
        mouse->time = ImPlot::GetPlotMousePos().x;
    }
    ImPlot::EndPlot();
}

// The one time axis for every plot, with the bar's time on it. It stays put while the lanes
// scroll.
static void draw_time_axis(Ui* ui, const PlotMouse* mouse)
{
    float pad = ImPlot::GetStyle().PlotPadding.x;
    float top = ImGui::GetCursorScreenPos().y;
    ImGui::SetCursorScreenPos(ImVec2(mouse->plot_x - pad, ImGui::GetCursorScreenPos().y));
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(pad, 0.0f));
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotMinSize, ImVec2(1.0f, 1.0f));
    if (ImPlot::BeginPlot("##time", ImVec2(mouse->plot_width + 2.0f * pad, -1.0f),
                          ImPlotFlags_CanvasOnly))
    {
        setup_time_axis(ui, ImPlotAxisFlags_None);
        ImPlot::SetupAxis(ImAxis_Y1, nullptr,
                          ImPlotAxisFlags_NoDecorations | ImPlotAxisFlags_Lock);
        ImPlot::EndPlot();
    }
    ImPlot::PopStyleVar(2);

    double at = (double)ui->chart_cursor_ms / 1000.0;
    if (ui->chart_cursor_ms != 0 && at >= ui->chart_from && at <= ui->chart_to)
    {
        char text[32];
        clock_text(ui->chart_cursor_ms, text, sizeof(text));
        float width = box_width(text);
        double part = (at - ui->chart_from) / (ui->chart_to - ui->chart_from);
        float x = mouse->plot_x + (float)part * mouse->plot_width - width / 2.0f;
        x = fmaxf(mouse->plot_x, fminf(x, mouse->plot_x + mouse->plot_width - width));
        ImU32 color = ImGui::GetColorU32(ui->chart_pin_ms ? ImGuiCol_Text : ImGuiCol_TextDisabled);
        draw_box(ImGui::GetWindowDrawList(), ImVec2(x, top), width, color, text);
    }
}

// Heights that fill the page; with too many lanes for that, the smallest useful ones, and the
// page scrolls. A number gets more room than an on/off tag.
static void draw_lanes(Project* project, Ui* ui, const Chart* c, int64_t newest_ms,
                       PlotMouse* mouse)
{
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, ui_px(LANE_SPACING)));
    float spacing = ui_px(LANE_SPACING);
    float header = ImGui::GetTextLineHeight() + 2.0f * spacing;
    float shares = 0.0f;
    for (int s = 0; s < c->series_count; s++)
    {
        int tag_index = project->chart_tags[c->first_series + s].tag_index;
        shares += project->tags[tag_index].type == TAG_BOOL ? 1.0f : NUMBER_LANE_SHARE;
    }
    float room = ImGui::GetContentRegionAvail().y - header * (float)c->series_count;
    float share = room / shares;
    share = share < ui_px(MIN_LANE_HEIGHT) ? ui_px(MIN_LANE_HEIGHT) : share;

    // An on/off tag gains nothing from being tall.
    float bool_height = share > ui_px(MAX_BOOL_HEIGHT) ? ui_px(MAX_BOOL_HEIGHT) : share;

    if (!ImPlot::BeginAlignedPlots("lanes"))
    {
        ImGui::PopStyleVar();
        return;
    }
    for (int s = 0; s < c->series_count; s++)
    {
        const ChartTag* ct = &project->chart_tags[c->first_series + s];
        bool is_bool = project->tags[ct->tag_index].type == TAG_BOOL;
        float height = is_bool ? bool_height : share * NUMBER_LANE_SHARE;

        ImGui::PushID(ct->tag_index);
        if (ImGui::IsRectVisible(ImVec2(1.0f, header + height)))
        {
            draw_lane_header(project, ct, newest_ms);
            draw_plot(project, ui, c, s, 1, height, newest_ms, mouse);
        }
        else // scrolled away: nothing to read from the file
        {
            ImGui::Dummy(ImVec2(1.0f, ImGui::GetTextLineHeight()));
            ImGui::Dummy(ImVec2(1.0f, height));
        }
        ImGui::PopID();
    }
    ImPlot::EndAlignedPlots();
    ImGui::PopStyleVar();

    float wheel = ImGui::GetIO().MouseWheel;
    if (ImGui::GetIO().KeyShift && wheel != 0.0f && ImGui::IsWindowHovered())
    {
        ImGui::SetScrollY(ImGui::GetScrollY() - wheel * ui_px(SCROLL_STEP));
    }
}

// A click that was not a drag leaves the bar where it is, and the next one lets go of it, as does
// Escape. The second half of a double click takes back what the first did.
static void use_pin(Ui* ui, const PlotMouse* mouse)
{
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        ui->chart_pressed = mouse->hovered;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        float moved = io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left];
        bool is_click = ui->chart_pressed && mouse->hovered &&
                        moved < io.MouseDragThreshold * io.MouseDragThreshold;
        ui->chart_pressed = 0;
        if (is_click && io.MouseClickedLastCount[ImGuiMouseButton_Left] >= 2)
        {
            ui->chart_pin_ms = ui->chart_pin_before_ms;
        }
        else if (is_click)
        {
            ui->chart_pin_before_ms = ui->chart_pin_ms;
            ui->chart_pin_ms = ui->chart_pin_ms ? 0 : (int64_t)(mouse->time * 1000.0);
        }
    }
    bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !popup && !ui->chart_popup_was_open &&
        !ui->chart_selecting)
    {
        ui->chart_pin_ms = 0;
    }
    ui->chart_popup_was_open = popup;
}

// What the mouse did on the plots: point at a moment, move, select a stretch, open the menu.
static void use_mouse(Project* project, Ui* ui, const Chart* c, const PlotMouse* mouse,
                      int64_t newest_ms)
{
    use_pin(ui, mouse);
    ui->chart_cursor_ms = ui->chart_pin_ms ? ui->chart_pin_ms
                          : mouse->hovered ? (int64_t)(mouse->time * 1000.0)
                                           : 0;
    if (mouse->hovered)
    {
        draw_cursor_tooltip(project, ui, c, mouse, newest_ms);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            open_popup(ui, "chartmenu", ImGui::GetMousePos());
        }
        if (ui->chart_select && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            ui->chart_selecting = 1;
            ui->chart_select_from = mouse->time;
            ui->chart_select_to = mouse->time;
        }

        // Taking hold of a live chart stops it sliding away.
        if (project->running &&
            (ui->chart_selecting || ImGui::IsMouseDragging(ImGuiMouseButton_Left)))
        {
            ui->chart_paused = 1;
        }
    }
    if (!ui->chart_selecting)
    {
        return;
    }

    if (mouse->plot_width > 0.0f)
    {
        double part = (ImGui::GetMousePos().x - mouse->plot_x) / mouse->plot_width;
        part = part < 0.0 ? 0.0 : part > 1.0 ? 1.0 : part;
        ui->chart_select_to = ui->chart_from + part * (ui->chart_to - ui->chart_from);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        ui->chart_selecting = 0;
    }
    else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        ui->chart_selecting = 0;
        double from = fmin(ui->chart_select_from, ui->chart_select_to);
        double to = fmax(ui->chart_select_from, ui->chart_select_to);
        bool dragged = ImGui::GetIO().MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] >=
                       ImGui::GetIO().MouseDragThreshold * ImGui::GetIO().MouseDragThreshold;
        if (dragged && to - from >= MIN_VIEW_SECONDS)
        {
            remember_view(ui);
            ui->chart_from = from;
            ui->chart_to = to;
        }
    }
}

// Text on an otherwise empty page, clear of the corner. Its child's layout ends with it.
static void begin_note()
{
    ImGui::Dummy(ImVec2(0.0f, ui_px(NOTE_MARGIN)));
    ImGui::Indent(ui_px(NOTE_MARGIN));
}

static void draw_chart(Project* project, Ui* ui, int chart_index)
{
    const Chart* c = &project->charts[chart_index];
    if (c->series_count == 0)
    {
        begin_note();
        ImGui::TextUnformatted("No tags on this chart yet.");
        ImGui::BeginDisabled(project->running != 0);
        if (ImGui::Button(ICON_CHOOSE "  Choose tags"))
        {
            open_popup(ui, "charttags",
                       ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y));
        }
        ImGui::EndDisabled();
        return;
    }

    int64_t newest_ms = project->recorded_to_ms ? project->recorded_to_ms : plc_wall_ms();
    follow_time(project, ui, c, newest_ms);
    ImPlot::GetInputMap().Pan = ui->chart_select ? ImGuiMouseButton_Middle : ImGuiMouseButton_Left;

    if (ui->chart_together)
    {
        // Many long names scroll rather than squeeze the plot out of the window.
        float most = ImGui::GetContentRegionAvail().y * LEGEND_MAX_SHARE;
        ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, most));
        ImGui::BeginChild("legend", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        ImGui::Indent(ui_px(LANE_PADDING));
        draw_legend(project, ui, c);
        ImGui::EndChild();
    }

    curve_budget_ms = CURVE_BUDGET_MS;
    PlotMouse mouse = {};
    float axis_height = 2.0f * ImGui::GetTextLineHeight() + ui_px(TIME_AXIS_EXTRA);
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(ui_px(LANE_PADDING), ui_px(2.0f)));
    ImGui::BeginChild("lanes", ImVec2(0.0f, -axis_height));
    if (ui->chart_together)
    {
        draw_plot(project, ui, c, 0, c->series_count, -1.0f, newest_ms, &mouse);
    }
    else
    {
        draw_lanes(project, ui, c, newest_ms, &mouse);
    }
    ImGui::EndChild();
    if (mouse.plot_width > 0.0f)
    {
        draw_time_axis(ui, &mouse);
    }
    ImPlot::PopStyleVar();
    use_mouse(project, ui, c, &mouse, newest_ms);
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
    action = {};
    action.del_chart = action.apply_chart = -1;
    action.add_series = action.del_series = action.color_series = -1;

    int chart_index = current_chart(project, ui);
    if (ui->chart_popup != nullptr)
    {
        ImGui::OpenPopup(ui->chart_popup);
        ImGui::SetNextWindowPos(ImVec2(ui->chart_popup_x, ui->chart_popup_y));
        ui->chart_popup = nullptr;
    }
    draw_new_popup(ui, &action);
    if (chart_index >= 0)
    {
        draw_menu_popup(project, ui);
        draw_tags_popup(project, chart_index, &action);
        draw_settings_popup(project, ui, chart_index, &action);
    }

    if (chart_index >= 0)
    {
        draw_chart(project, ui, chart_index);
    }
    else
    {
        begin_note();
        ImGui::TextUnformatted("No chart yet.");
        ImGui::BeginDisabled(project->running != 0);
        if (ImGui::Button(ICON_NEW "  New chart"))
        {
            open_popup(ui, "newchart",
                       ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y));
        }
        ImGui::EndDisabled();
    }

    apply(project, ui, chart_index, &action);
}
