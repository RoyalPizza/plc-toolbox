#pragma once

// The GUI's entire state, and the three pages. One Ui plus the Project is
// everything the app knows -- no allocation, no per-page state, no cache.
// See docs/gui-design.md section 7.3.

#include "project.hpp"

enum
{
    TAB_TAGS,
    TAB_CHARTS,
    TAB_HEALTH
};

#define CHART_BACK_MAX 16

// Rows of the tag tree, each inside the one before.
enum
{
    ROW_NONE,
    ROW_PLC,
    ROW_GROUP,
    ROW_TAG
};

struct TimeSpan
{
    double from, to; // unix seconds
};

struct Ui
{
    // Held by name or database id, never by array index: those shift on every change
    // (section 5.9).
    char sel_chart[MAX_NAME];

    int tab; // which page is up

    int chart_paused;            // play/pause freezes the window end
    int chart_refit;             // put the view back on the newest data at the next draw
    int chart_view_id;           // the chart the view was last fitted to
    int chart_together;          // every series on one plot, instead of a lane each
    double chart_from, chart_to; // the time on screen, unix seconds
    int64_t chart_cursor_ms;     // where the bar is: under the mouse or pinned, 0 for none
    int64_t chart_pin_ms;        // where a click left the bar, 0 when it follows the mouse
    int64_t chart_pin_before_ms; // before the last click, for when it turns out a double one
    int chart_pressed;           // the button went down on a plot
    int chart_popup_was_open;    // in the frame before: Escape was for that
    int chart_select;            // dragging selects a stretch to zoom into, not moves
    int chart_selecting;         // the button is down, and from and to are what it covers
    double chart_select_from, chart_select_to;
    TimeSpan chart_back[CHART_BACK_MAX]; // views to go back to
    int chart_back_count;
    int curve_tag_id[MAX_TAGS]; // by tag index: whose curve the Charts page has kept there
    int more_to_draw;           // the page wants another frame soon, input or not
    const char* chart_popup;    // to open at the next draw, at this place
    float chart_popup_x, chart_popup_y;

    int64_t health_checked_ms; // 0 until Check has been pressed
    int health_problems;

    char status[MAX_NAME + 512]; // the last error, or the last thing that happened

    // In-progress edit fields, flat and fixed like everything else. Adds are
    // typed here and committed by a button; nothing here is stored until it is.
    // The row of the tag tree being typed into, held by database id. edit_id 0 is a new one,
    // under edit_parent.
    int edit_kind, edit_id, edit_parent;
    int edit_focus; // put the caret in its name at the next draw
    char edit_name[MAX_NAME];
    char edit_address[MAX_ADDRESS];
    int edit_protocol, edit_period_ms, edit_type;
    int sel_kind, sel_id;       // the selected row
    int delete_kind, delete_id; // the row the delete question is about
    int delete_ask;             // open that question at the next draw
    char tag_filter[MAX_NAME];

    // Choosing from a PLC's tags while typing a name (section 7.4).
    char suggest_text[MAX_NAME]; // what the suggestions are for
    int64_t suggest_loaded_ms;   // and which load of the list
    int suggest_open;
    int suggest_at;     // the highlighted one, -1 for none
    int suggest_scroll; // bring it into view
    int caret_to_end;   // after the name was filled in for the person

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

// Cuts the middle out of a name that is wider than the room there is: the end of a tag's name
// says which one it is. Returns whether it had to. text holds size bytes and is changed in place.
bool ui_fit_name(char* text, int size, float width);

// One function per page, called from draw_frame with no state of its own
// beyond ui. If a page starts wanting a helper header, something has gone
// wrong (section 7.9).
void ui_tags(Project* project, Ui* ui);
void ui_charts(Project* project, Ui* ui);
void ui_health(Project* project, Ui* ui);

// Each page's own part of the toolbar. Call before the page, in the same frame.
void ui_tags_toolbar(Project* project, Ui* ui);
void ui_charts_toolbar(Project* project, Ui* ui);
void ui_health_toolbar(Project* project, Ui* ui);

// The project's file name without folder or extension.
const char* ui_project_name(const Project* project);
