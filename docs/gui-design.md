# PLC Toolbox — GUI Design

`plcgui.exe`, the Dear ImGui app.

Section numbers are shared across the design docs, so a reference like §5.4 always means one place: §1–4, §9, §13 `overview.md` · §5, §8, §11, §12 `library-design.md` · §6 `cli-design.md` · §7 `gui-design.md` · §10 `decisions.md`. `[proto §n]` is `protocol-ethernet-ip.md`.

---

## 7. Design — GUI

Milestone 3. Dear ImGui, main branch, vendored as a git submodule. **No docking branch.**
The GUI is the second thin shell over the library and the first one a person actually uses:
configuration, live values, run control, and the charts that make the logged history worth
having.

The rule from §6 carries over unchanged. **Gaps found here get fixed in the library**, not
worked around in the GUI. A page that cannot be written as a short walk over the library API
means the library is missing a call — which is exactly what produced the edit, live-value,
series, and chart-CRUD additions in §7.10.

### 7.1 One window, one thread, one loop

One top-level window, Win32 + Direct3D 11, the backends that already compile in `gui/`.
No child windows, no docking, no viewports, no multi-window. Tabs across the top, a tree and
a table under them, a status bar at the bottom.

**Charts are drawn by ImPlot**, vendored as a second submodule at `gui/third-party/implot`.
It is a header and three `.cpp` files with no build system of its own — the same deal as Dear
ImGui — so it compiles straight into `plcgui.exe` and breaks no rule in §2. It buys axes,
tick labels, time formatting, legends, pan and zoom, and auto-fit, which is the whole of the
chart page's plumbing and none of its meaning. Writing that by hand would be four hundred
lines of tick spacing and hit testing that ImPlot has already debugged.

### 7.2 The frame loop is the engine loop

The engine ticks at its own rate and the frame is a passenger. Ticks are not tied to frames:
many ticks pass between two frames, and a frame simply draws whatever is true when it runs.

```c
#define FRAME_MS 16

int64_t next_frame_ms = 0;
while (!quit) {
    pump_messages(&quit);                   // PeekMessage, never GetMessage

    if (project.running)
        engine_tick(&project);              // sleeps 1 ms itself when nothing is due

    int64_t now = plc_monotonic_ms();
    if (now >= next_frame_ms) {
        draw_frame(&project, &g_ui);
        swap_chain->Present(0, 0);          // no vsync -- Present must not block a tick
        next_frame_ms = now + FRAME_MS;
    } else if (!project.running) {
        MsgWaitForMultipleObjects(0, 0, FALSE,
                                  (DWORD)(next_frame_ms - now), QS_ALLINPUT);
    }
}
```

Three things make that loop the right one:

- **A 10 ms group polls at 10 ms.** Ticking once per frame would cap every group at the
  frame interval, so the same project would record at one rate under the CLI and another
  under the GUI. That is not a GUI detail; it is the product lying about its poll rate.
- **The tick is the CLI's tick.** Same `engine_start` / `engine_tick` / `engine_stop`, same
  1 ms idle sleep inside it, same per-tick transaction. Milestone 2 tested it; milestone 3
  does not get its own variant.
- **Present must not vsync.** `Present(1, 0)` blocks up to a frame, which would stall the
  tick behind the display. We throttle drawing ourselves against the monotonic clock and let
  Present return immediately.

**Drawing only when something can have changed.** Any input draws three frames (Dear ImGui
settles a click over a few). Recording draws every 50 ms. Otherwise the loop sleeps in
`MsgWaitForMultipleObjectsEx` with no timeout and uses no CPU at all. Dragging or resizing the
window runs Windows' own message loop, so a timer keeps ticking the engine and drawing.

`engine_start(&project)` — the GUI sets no auto-stop (§5.7). The record button stops it.

### 7.3 Layout and navigation

One ImGui window sized to the viewport, `NoTitleBar | NoResize | NoMove | NoCollapse |
MenuBar`, so the OS window frame is the only frame on screen.

```
+--------------------------------------------------------------+
| File                                                          |  menu bar
+--------------------------------------------------------------+
| [ Record ]  project.plcproj                                   |  run control
+--------------------------------------------------------------+
| Tags | Charts | Health                                        |  tabs
+--------------------------------------------------------------+
|  tree        |  table / editor / plot                         |  page body
+--------------------------------------------------------------+
| running - 2/2 connected - 41,982 rows - <last error>          |  status bar
+--------------------------------------------------------------+
```

**File menu:** New, Open, Close, Exit. New and Open go through the platform's native dialog
(§7.8). All four are disabled while recording — a project cannot be swapped out from under a
running engine, and the alternative is stopping it behind the user's back.

**Selection is held by name, never by index.** Array indices are a load-time artifact that
shifts on every add and delete (§5.9), and the GUI holds its selection across exactly those
events. `Ui` stores the selected PLC, group, and tag as names and re-finds them each frame
with `project_find_*`; a name that no longer resolves clears the selection. This is the same
rule the CLI settled on (§6.1), for the same reason, and it is the single most important
thing to get right in the GUI's state.

```c
struct Ui {
    char sel_plc[MAX_NAME], sel_group[MAX_NAME], sel_tag[MAX_NAME];
    char sel_chart[MAX_NAME];
    int  tab;                       // which page is up
    int  chart_paused;              // pause hands the axes to the user
    int  chart_refit;               // go back to the newest data at the next draw
    int  chart_view_id;             // the chart the view was last fitted to
    char status[256];               // last error, or the last thing that happened
    // in-progress edit fields for whatever is selected
};

static Ui app_ui;
```

One global, plain struct, no allocation. The GUI's entire state is that plus the `Project`.

### 7.4 Tags page — configuration and live values in one table

Left, the tree: PLC → indented groups → indented tags, always expanded. Right, whatever is
selected: a PLC's name / protocol / address, a group's name / period, or the tag table for
the selected group. The tree is **navigation only** (settled while building 9b-3). Deleting
a thing is a button on that thing's own detail pane, and adding one is a form on the level
above it — the project pane adds a PLC, the PLC pane adds a group, the group pane adds a
tag. Right-aligned icon buttons on the rows of a 260 px tree is layout arithmetic for its
own sake, and the delete for a thing belongs where the thing is described.

The tag table is the page's point. One row per tag, columns:

| Name | Type | Value | Quality | Write | Delete |

`Name` and `Type` are the stored configuration, shown but not edited here. `Value` and
`Quality` come from the history. `Write` is a value box and a button, live only while
recording. `Delete` is the sixth column because the tree does not carry the buttons; it is
where anybody would look for it anyway.

**There is no in-place editing.** The library's configuration API is add and delete, and the
GUI does not extend it — same set the CLI has (§5.6, §6.2). Changing a tag means deleting it
and adding the one you meant, which is the honest reading of what happened: a tag under a new
name is a new tag, and the trend that was recorded belonged to the old one. No
`project_update_*`, no rowid-preserving rename, no third state between "this tag" and "a
different tag".

The consequence to keep in view is the one above tag level. A PLC whose IP address changed,
or a group whose poll rate wants adjusting, is the same delete-and-re-add — and that cascades
(§5.9), taking every group, tag, and value row beneath it. Retyping a device's tag list to
correct a typo in its address is a real cost, and it is the one case worth revisiting if it
bites. Listed in §10; not solved now, because the machinery to solve it is exactly the
editing API we just decided against.

**Configuration is frozen while running** (§3.6). Every add and delete button sits inside
`ImGui::BeginDisabled(project.running)`. The tree stays navigable and the values keep
updating; nothing about the shape of the project can move while connections are open.

The guard goes on each widget, **not around the pane**. The tag table's `Write` column is
live exactly when the rest of the page is not, and `BeginDisabled` nests one way only — an
inner `BeginDisabled(false)` cannot re-enable anything inside an outer disabled scope.

**Live values.** One call per frame fills every tag:

```c
Value         live[MAX_TAGS];
unsigned char have[MAX_TAGS];

int n = project_last_values(&project, live, have, MAX_TAGS);  // one query, newest row per tag
```

`have[i]` is what separates **a tag that has never been logged** from a tag whose last row was
bad. Without it a freshly configured project draws a page of red "bad" values for tags that
are simply new, which is a lie about a device nobody has polled yet. It costs one byte per
tag and it is the difference between a dash and an alarm on screen. It may be null for a
caller that does not care.

The displayed value is **the most recent stored row**, which is §3.4's definition of a live
value taken literally: the page shows what was recorded, not a second private copy of it.
The engine's in-memory `Tag.last` holds the same thing — it is the change-detection working
set — but reading the database keeps one source of truth and it is what a chart replays.
Refresh is the frame rate, the same as everything else on screen.

This is a **deliberate cost, and a noted one**: a query per frame, sixty times a second, for
the whole tag table. `project_last_values` is one statement over the `(tag_id, t)` index
rather than 512 separate ones, which is what keeps it sane. If it ever shows up in a profile,
the fix is already known and small — read `Tag.last` while running and fall back to the query
while stopped. It is not done now because measuring beats guessing.

While stopped the same call shows the last recorded value, whatever age it is. Nothing is
polled while stopped — pressing Record for a second is how you look at a device, and it
records the truth while you do.

**Writing.** The `Write` button calls `engine_write_tag(&project, tag_index, v)` — the queued
path, drained at the top of the next tick (§5.7). Enabled only while recording, because
nothing drains the queue otherwise. This is the same call the CLI's `write` uses; there is
one write path in the library and milestone 2 already exercised it.

### 7.5 Charts page — the saved chart configuration, replayed

One toolbar, then the names of the series, then the plot in all the room that is left (owner,
2026-12-24: the list on the left and the editor above the plot took too much of it).

The toolbar holds the chart picker, **New chart**, **Choose tags** (a popup with every tag,
ticked if it is on the chart), **Settings** (a popup: name, seconds shown, scale, delete), and
Pause / Go to newest. `interval_ms` is not offered: it only matters when a window holds too many
rows to draw. Clicking a series name hides its line until it is clicked again; that is not saved.

**Series color is a preset palette.** Eight distinguishable colors in `plc.hpp`; adding a tag
takes the next unused one, and clicking the swatch cycles through the table.
`chart_tags.color` still stores `0xRRGGBB`, so this is a UI decision and not a schema one — a
full picker can be dropped onto the same swatch later without touching a stored project. That
closes the "color picker versus preset palette" item in §10.

**Chart CRUD is stopped-only.** 9b-3 decided it with the page in front of us. The case for
allowing it while recording was that a chart touches nothing the engine owns — no
connection, no schedule, no tag array. What settled it against is that the live
knob-turning the case was really about is already there and free: ImPlot's own pan and zoom,
and the pause button, let you look anywhere in the window while the engine runs, without
storing anything. Persisting a *new* window mid-run buys little over that, and allowing it
would mean splitting the one reload path that guarantees the running engine's array indices
cannot move — a real change to the safest code in the library, bought for a small
convenience. Chart CRUD therefore follows the same rule as every other configuration
change. Charts *display* while recording either way — that is the point of them, and it is
a read.

A chart, unlike a device, **is** edited in place. Window, interval, and Y limits are knobs
you turn while looking at the result; deleting and rebuilding a chart to widen its window
would be absurd, and nothing cascades when a chart changes. That is why
`project_update_chart` exists in the list below while `project_update_tag` deliberately does
not (§7.4).

**Resampling.** This settles the open item in §10. Rows are change-only and irregular
(§5.10), so the chart is built by a **last-known-value hold**: `project_series` walks the
window in `interval_ms` steps and emits, for each step, the value in force at that instant —
the most recent row at or before it. The series is therefore `window_ms / interval_ms` points
however many rows the window holds, which is what keeps a wide window over a chatty analog
from trying to draw a million points.

```c
double t[MAX_PLOT_POINTS], v[MAX_PLOT_POINTS];

ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);
for (int s = 0; s < chart->series_count; s++) {
    int n = project_series(&project, tag_index, from_ms, to_ms,
                           chart->interval_ms, t, v, MAX_PLOT_POINTS);
    ImPlotSpec spec;                    // SetNextLineStyle was obsoleted in ImPlot 1.0
    spec.LineColor = color;
    ImPlot::PlotStairs(series_label, t, v, n, spec);
}
```

**Numbers are drawn as lines, bools as steps** (owner, 2026-12-24: the staircase looked harsh).
`project_curve` returns the recorded rows themselves and `PlotLine` joins them. A value that held
gets a second point one poll before the row that ended it, so it stays flat for as long as it was
seen to hold and slopes only across the one poll in which it moved. No smoothing beyond that: a
spline would draw peaks the PLC never had. A window with more rows than `MAX_PLOT_POINTS` falls
back to `project_series`, which is the only place `interval_ms` matters. Bools use the same rows
with `PlotStairs`, so a pulse one poll long is drawn.

**Hovering** draws a line under the mouse and lists what every series was at that moment, from
`project_value_at`: recorded values, not ones read off the drawn line.

`project_series` hands back `double` times in Unix **seconds** so ImPlot's time
axis takes them directly, and `double` values pulled from whichever column the row filled. A
`good = 0` row becomes **NaN**, which ImPlot draws as a gap: a device that dropped leaves a
visible hole rather than a flat line across the outage, which is why §5.10 bothers to write
that one bad row per transition.

**Y axis** is `ImPlotAxisFlags_AutoFit` when `y_auto` is set, `SetupAxisLimits` with the
stored min/max otherwise.

**Live, paused, stopped.** Live, the window slides: the X axis is driven every frame to end at
the newest tick. Paused or stopped, the axes belong to the user, and the series is queried for
whatever range is on screen (`ImPlot::GetPlotLimits`), so dragging and scrolling reach the whole
history. **Go to newest** brings it back. Nothing is drawn past the last tick.

The plot re-queries every frame, the same as the tag page and for the same reason, and
carries the same note: if it costs too much, the fix is a refresh timer on the query while
the plot keeps drawing the arrays it already has. Not done until it is measured.

### 7.6 Health page

A **Check** button, a problem count, and a table: one row per PLC with its `health` and
`health_text`, its tags indented under it with theirs. It is `plc_health_check` and the
structs it fills (§5.8) put on screen — the whole §3.3 requirement in one call, so the page
is a button and a table.

The button is disabled while recording, because the one-shot calls refuse to run then (§5.8)
— a second connection to a device the engine already holds answers a question nobody asked.
Health is not persisted; the page shows the last check and when it ran.

The engine sets those same `Plc.health` and `Tag.health` fields as it polls, so the table can
be full of green before Check has ever been pressed. The caption says which it is — "not
checked yet" against "not checked — the table is what the last run saw" — because a page
that looks checked and is not is worse than an empty one.

### 7.7 Status bar and errors

The bottom strip, and it is where **every** failure goes. `running` or `stopped`, connected
count out of configured, `Project.value_rows` rows, and the last message.

There are **no message boxes and no modal dialogs of our own** — the only dialog in the
product is the OS file dialog. Any library call returning negative copies `plc_last_error()`
into `app_ui.status`, and the status bar shows it until something replaces it. That is the whole
error design: one buffer in the library (§5.2), one line in the UI.

The engine's events (§5.7) land there too: a PLC lost or back, a write done or refused with the
PLC's reason. Everything is also written to `plcgui.log` beside the exe.

### 7.8 New, open, close

New and Open go through the platform's native dialog — `GetSaveFileNameW` and
`GetOpenFileNameW` from `commdlg.h`, linking `comdlg32.lib`. The filename **is** the project
name (§3.4). There is no custom name-entry dialog and no overwrite prompt of our own: the
save dialog does its own, which is exactly why `project_create` overwriting without asking
(§5.6) is safe here and dangerous in the CLI.

The filter defaults to `*.plcproj` (§6.1), and the extension is appended when the typed name
has none. Close calls `project_close`, which stops the engine if it is running. The Linux
equivalent comes with the Linux build; the call sites are two functions,
`dialog_open_project` and `dialog_save_project`, so the `#ifdef` has one place to live.

### 7.9 Shape of the code

Under `gui/src/`. The CLI is one file because it is one dispatch table; the GUI is
three pages plus a shell, and one file per page is the split that stops it sprawling.

| File | Contents |
| --- | --- |
| `main.cpp` | Win32 window, D3D11 device, the loop of §7.2, menu bar, run control, tab bar, status bar, the two file dialogs. |
| `theme.hpp` / `.cpp` | The Matsuri colours from dev-standards, shared look with enip-scan. |
| `screenshot.hpp` / `.cpp` | `--screenshot`: saves the window as a BMP, for tests and the README. |
| `ui.hpp` | The `Ui` struct, the three page functions, and the two status-line helpers every page reports through. Nothing else. |
| `ui_tags.cpp` | Tree, config editors, tag table, write. |
| `ui_charts.cpp` | Chart list, chart editor, ImPlot plotting. |
| `ui_health.cpp` | Check button and the results table. |

Roughly 1,200–1,500 lines all in. Each page function is `void ui_tags(Project *p, Ui *ui)`,
called from `draw_frame`, with no state of its own beyond `ui`.

### 7.10 Library additions milestone 3 needs

All of them exist because a page could not be written over the library as it stands. That is
§6's rule doing its job again.

There is no editing API here. Device, group, and tag configuration stays add-and-delete, the
set the library already has (§7.4).

```c
// project.hpp -- one query for the whole tag table, newest row per tag (7.4). have[i] is 0
// for a tag that has never been logged, which is not the same thing as a bad value; it may
// be null. Returns how many tags had a row.
int project_last_values(Project *p, Value *out, unsigned char *have, int max);

// project.hpp -- the chart series: the window walked in interval_ms steps, last-known-value
// hold, Unix seconds and doubles so ImPlot takes them directly. NaN where good = 0 (7.5).
int project_series(Project *p, int tag_index, int64_t from_ms, int64_t to_ms,
                   int interval_ms, double *times, double *values, int max);

// project.hpp -- chart CRUD, the milestone-1 gap (section 5.6). A chart is edited in place,
// unlike a device: turning its knobs cascades nothing. Stopped-only for now (7.5).
int project_add_chart       (Project *p, const char *name, int window_ms, int interval_ms);
int project_update_chart    (Project *p, int chart_index, const char *name,
                             int window_ms, int interval_ms,
                             int y_auto, double y_min, double y_max);
int project_delete_chart    (Project *p, int chart_index);
int project_add_chart_tag   (Project *p, int chart_index, int tag_index, unsigned int color);
int project_set_chart_color (Project *p, int chart_index, int tag_index, unsigned int color);
int project_delete_chart_tag(Project *p, int chart_index, int tag_index);
int project_find_chart      (Project *p, const char *name);

// plc.hpp -- the preset series palette (7.5).
unsigned int plc_palette_color(int index);      // index wraps at PALETTE_COUNT
```

New types and limits in `plc.hpp`, loaded into `Project` alongside everything else:

```c
#define MAX_CHARTS       32
#define MAX_CHART_TAGS   64      // chart_tags rows across the whole project
#define MAX_PLOT_POINTS  4096    // per series, per draw
#define PALETTE_COUNT    8

struct Chart {
    int  id;
    char name[MAX_NAME];
    int  window_ms, interval_ms;
    int  y_auto;
    double y_min, y_max;
    int  first_series, series_count;    // slice of Project.chart_tags, like Group's tags
};

struct ChartTag {
    int          chart_index, tag_index;
    unsigned int color;                 // 0xRRGGBB
};
```

`interval_ms` is clamped to `MIN_PERIOD_MS` in `project_add_chart` and
`project_update_chart`, the same way and for the same reason `period_ms` is clamped in
`project_add_group` (§5.7): the stored number is the one that will be used.

`charts` and `chart_tags` are read into fixed arrays and sliced by index exactly like groups
and tags, so the chart page walks arrays and never queries configuration mid-frame. The
schema for both already exists (§5.9) and does not change.

**The CLI does not grow chart commands.** Chart CRUD is the GUI's, with the page that
consumes it (§6.8). The CLI's job — proving the library works — is done, and nothing in this
list changes a call it already uses.

### 7.11 Not in the GUI

- **Browse.** `plc_browse` exists and the CLI has it, but a browse-and-tick dialog is not in
  milestone 3. Against the simulator it would pick from a hardcoded list of twelve names; it
  is worth building when a real device is on the other end and typing a Logix path by hand is
  the alternative.
- **A read-now button.** `plc_read_all` never records, but pressing Record for a second does
  the same job and stores the truth. Two ways to see a value is one too many.
- **Docking, viewports, multiple windows, and an `imgui.ini` layout we ship.** Main branch,
  one window.
- **Undo.** Configuration edits commit immediately, as they do in the CLI. Deleting a PLC
  still takes its groups, tags, and history with it (§5.9), and still does not ask.
- **Chart export, CSV export, printing, alarms, scripting, a settings dialog, a choice of themes.** None
  of it is in §3.
- **Guarding against a second process on the same file.** Still §11's problem, not the GUI's.
