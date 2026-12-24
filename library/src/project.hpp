#pragma once

// One SQLite file per project, holding both configuration and logged values.
// The project name is the filename. See docs/library-design.md sections 5.6 and 5.9.

#include "plc.hpp"

// Lifecycle.
int project_create(Project* project, const char* path); // overwrites an existing file
int project_open(Project* project, const char* path);
void project_close(Project* project); // stops the engine if it is running

// Configuration. Stopped only. Each call commits its change and reloads the
// in-memory arrays in the same transaction, so array indices do not survive it
// -- callers re-find what they need by name or by id. Adds return the new array
// index, deletes return 0, both negative on failure.
int project_add_plc(Project* project, const char* name, int protocol, const char* address);
int project_add_group(Project* project, int plc_index, const char* name, int period_ms);
int project_add_tag(Project* project, int group_index, const char* name, int type);
// Changing one keeps its id, so its history and its place on the charts stay.
int project_update_plc(Project* project, int plc_index, const char* name, int protocol,
                       const char* address);
int project_update_group(Project* project, int group_index, const char* name, int period_ms);
int project_update_tag(Project* project, int tag_index, const char* name, int type);
int project_delete_plc(Project* project, int plc_index);
int project_delete_group(Project* project, int group_index);
int project_delete_tag(Project* project, int tag_index);
int project_reload(Project* project);

// Name to index. Indices are a load-time convenience that shifts on every add
// and delete, so nothing outside the library should ever hold one -- callers
// re-find what they need by name. All three return negative if there is no such
// item, leaving the reason in plc_last_error().
int project_find_plc(Project* project, const char* name);
int project_find_group(Project* project, int plc_index, const char* name);
int project_find_tag(Project* project, int group_index, const char* name);
int project_find_chart(Project* project, const char* name);

// Charts (section 7.5). Stopped only, like every other configuration change --
// whether a chart may be edited while recording is still open. A chart, unlike a
// device, is edited in place: turning its knobs cascades nothing.
int project_add_chart(Project* project, const char* name, int window_ms, int interval_ms);
int project_update_chart(Project* project, int chart_index, const char* name, int window_ms,
                         int interval_ms, int y_auto, double y_min, double y_max);
int project_delete_chart(Project* project, int chart_index);
int project_add_chart_tag(Project* project, int chart_index, int tag_index, unsigned int color);
int project_set_chart_color(Project* project, int chart_index, int tag_index, unsigned int color);
int project_delete_chart_tag(Project* project, int chart_index, int tag_index);

// History. The live value of a tag is simply its most recent stored row.
int project_last_value(Project* project, int tag_index, Value* out);
int project_history(Project* project, int tag_index, int64_t from_ms, int64_t to_ms,
                    int64_t* times, Value* values, int max);

// The whole tag table in one query, for a GUI that redraws it every frame.
// out[i] and have[i] describe project->tags[i]: have[i] is 0 for a tag that has never
// been logged, which is not the same thing as a bad value and does not look the
// same on screen. have may be null. Returns how many tags had a row.
int project_last_values(Project* project, Value* out, unsigned char* have, int max);

// Values at even steps. The tests use it; the chart draws project_curve.
//
// One chart series: the window walked in interval_ms steps (wider if max is too few), holding the
// last known value across the gaps between change-only rows (section 7.5). times[] comes back in
// unix seconds and values[] as doubles, which is what ImPlot takes; a sample with no value in
// force, or one whose row was bad, is NaN, and a plot draws that as a gap. Returns how many points
// landed.
int project_series(Project* project, int tag_index, int64_t from_ms, int64_t to_ms,
                   int interval_ms, double* times, double* values, int max);

// The same for a value that moves smoothly: the recorded rows themselves, to be joined by straight
// lines. Rows are only written on a change, so a value that held gets a second point one poll
// before the row that ended it: flat for as long as it was seen to hold, then a slope across the
// one poll in which it moved. With more rows than max the time is cut into steps, and each gives
// its first change and its last value; that costs the same however long the recording is.
int project_curve(Project* project, int tag_index, int64_t from_ms, int64_t to_ms, double* times,
                  double* values, int max);

// The recorded value in force at one instant, for a cursor on a chart. Returns 1, or 0 if nothing
// had been recorded yet.
int project_value_at(Project* project, int tag_index, int64_t t_ms, Value* out);

// Value writing. The engine is the only caller: it opens a transaction on the
// first changed value of a tick and commits it at the end of that tick.
int project_begin(Project* project);
int project_commit(Project* project);
int project_rollback(Project* project);
int project_insert_value(Project* project, int tag_index, int64_t t_ms, Value v);
