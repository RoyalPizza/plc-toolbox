#ifndef PROJECT_H
#define PROJECT_H

// One SQLite file per project, holding both configuration and logged values.
// The project name is the filename. See docs/library-design.md sections 5.6 and 5.9.

#include "plc.h"

// Lifecycle.
int  project_create(Project *p, const char *path);   // overwrites an existing file
int  project_open  (Project *p, const char *path);
void project_close (Project *p);          // stops the engine if it is running

// Configuration. Stopped only. Each call commits its change and reloads the
// in-memory arrays in the same transaction, so array indices do not survive it
// -- callers re-find what they need by name or by id. Adds return the new array
// index, deletes return 0, both negative on failure.
int  project_add_plc     (Project *p, const char *name, int protocol, const char *address);
int  project_add_group   (Project *p, int plc_index, const char *name, int period_ms);
int  project_add_tag     (Project *p, int group_index, const char *name, int type);
int  project_delete_plc  (Project *p, int plc_index);
int  project_delete_group(Project *p, int group_index);
int  project_delete_tag  (Project *p, int tag_index);
int  project_reload      (Project *p);

// Name to index. Indices are a load-time convenience that shifts on every add
// and delete, so nothing outside the library should ever hold one -- callers
// re-find what they need by name. All three return negative if there is no such
// item, leaving the reason in plc_last_error().
int  project_find_plc  (Project *p, const char *name);
int  project_find_group(Project *p, int plc_index, const char *name);
int  project_find_tag  (Project *p, int group_index, const char *name);
int  project_find_chart(Project *p, const char *name);

// Charts (section 7.5). Stopped only, like every other configuration change --
// whether a chart may be edited while recording is still open. A chart, unlike a
// device, is edited in place: turning its knobs cascades nothing.
int  project_add_chart       (Project *p, const char *name, int window_ms, int interval_ms);
int  project_update_chart    (Project *p, int chart_index, const char *name,
                              int window_ms, int interval_ms,
                              int y_auto, double y_min, double y_max);
int  project_delete_chart    (Project *p, int chart_index);
int  project_add_chart_tag   (Project *p, int chart_index, int tag_index, unsigned int color);
int  project_set_chart_color (Project *p, int chart_index, int tag_index, unsigned int color);
int  project_delete_chart_tag(Project *p, int chart_index, int tag_index);

// History. The live value of a tag is simply its most recent stored row.
int  project_value_count(Project *p);        // rows in tag_values, -1 on failure
int  project_last_value(Project *p, int tag_index, Value *out);
int  project_history   (Project *p, int tag_index, int64_t from_ms, int64_t to_ms,
                        int64_t *times, Value *values, int max);

// The whole tag table in one query, for a GUI that redraws it every frame.
// out[i] and have[i] describe p->tags[i]: have[i] is 0 for a tag that has never
// been logged, which is not the same thing as a bad value and does not look the
// same on screen. have may be null. Returns how many tags had a row.
int  project_last_values(Project *p, Value *out, unsigned char *have, int max);

// One chart series: the window walked in interval_ms steps, holding the last
// known value across the gaps between change-only rows (section 7.5). times[]
// comes back in unix seconds and values[] as doubles, which is what ImPlot
// takes; a sample with no value in force, or one whose row was bad, is NaN, and
// a plot draws that as a gap. Returns how many points landed.
int  project_series(Project *p, int tag_index, int64_t from_ms, int64_t to_ms,
                    int interval_ms, double *times, double *values, int max);

// Value writing. The engine is the only caller: it opens a transaction on the
// first changed value of a tick and commits it at the end of that tick.
int  project_begin       (Project *p);
int  project_commit      (Project *p);
int  project_insert_value(Project *p, int tag_index, int64_t t_ms, Value v);

#endif
