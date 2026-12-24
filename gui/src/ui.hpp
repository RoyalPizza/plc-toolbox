#pragma once

// The GUI's entire state, and the three pages. One Ui plus the Project is
// everything the app knows -- no allocation, no per-page state, no cache.
// See docs/gui-design.md section 7.3.

#include "plc.hpp"

enum
{
    TAB_TAGS,
    TAB_CHARTS,
    TAB_HEALTH
};

#define CHART_BACK_MAX 16

struct TimeSpan
{
    double from, to; // unix seconds
};

struct Ui
{
    // Selection is held by name, never by index. Array indices are a load-time
    // artifact that shifts on every add and delete (section 5.9), and the
    // selection has to survive exactly those events, so every frame re-finds
    // these with project_find_* and a name that no longer resolves clears
    // itself. This is the same rule the CLI settled on.
    char sel_plc[MAX_NAME], sel_group[MAX_NAME];
    char sel_chart[MAX_NAME];

    int tab; // which page is up

    int chart_paused;            // play/pause freezes the window end
    int chart_refit;             // put the view back on the newest data at the next draw
    int chart_view_id;           // the chart the view was last fitted to
    int chart_together;          // every series on one plot, instead of a lane each
    double chart_from, chart_to; // the time on screen, unix seconds
    int64_t chart_cursor_ms;     // the moment under the mouse, 0 for none
    int chart_select;            // dragging selects a stretch to zoom into, not moves
    int chart_selecting;         // the button is down, and from and to are what it covers
    double chart_select_from, chart_select_to;
    TimeSpan chart_back[CHART_BACK_MAX]; // views to go back to
    int chart_back_count;
    const char* chart_popup; // to open at the next draw, at this place
    float chart_popup_x, chart_popup_y;

    int64_t health_checked_ms; // 0 until Check has been pressed
    int health_problems;

    char status[MAX_NAME + 512]; // the last error, or the last thing that happened

    // In-progress edit fields, flat and fixed like everything else. Adds are
    // typed here and committed by a button; nothing here is stored until it is.
    char new_plc_name[MAX_NAME];
    int new_plc_protocol;
    char new_plc_address[MAX_ADDRESS];
    char new_group_name[MAX_NAME];
    int new_group_period_ms;
    char new_tag_name[MAX_NAME];
    int new_tag_type;

    // One write box per row of the tag table. Sharing a single box across a
    // table of tags would be a good way to write the right value to the wrong
    // one, and a fixed array is cheaper than being clever about it.
    char write_text[MAX_TAGS][24];

    // The chart editor edits in place (section 7.5), so its fields are staged
    // here and written by Apply. chart_edit_id says which chart they were
    // loaded from, so selecting another one reloads them.
    char new_chart_name[MAX_NAME];
    int chart_edit_id;
    char chart_name[MAX_NAME];
    int chart_window_ms, chart_interval_ms, chart_y_auto;
    double chart_y_min, chart_y_max;
    int hidden_tag_id[MAX_TAGS]; // by tag index: the tag's id while its line is hidden
};

// Zero, then the defaults that are not zero. Called at startup and whenever a
// project is created, opened, or closed, so nothing from the last project is
// left sitting in a box.
void ui_reset(Ui* ui);

// The status bar is the only place a failure goes -- no message boxes, no
// modal dialogs of our own (section 7.7). Every library call that returns
// negative left its explanation in one buffer, and ui_error copies it there.
void ui_status(Ui* ui, const char* fmt, ...);
void ui_error(Ui* ui);

// Pixels at this monitor's scale, for widths Dear ImGui does not scale itself.
float ui_px(float pixels);

// One function per page, called from draw_frame with no state of its own
// beyond ui. If a page starts wanting a helper header, something has gone
// wrong (section 7.9).
void ui_tags(Project* project, Ui* ui);
void ui_charts(Project* project, Ui* ui);
void ui_health(Project* project, Ui* ui);

// The Charts page's part of the toolbar. Call before ui_charts, in the same frame.
void ui_charts_toolbar(Project* project, Ui* ui);

// The project's file name without folder or extension.
const char* ui_project_name(const Project* project);
