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
No docking, no viewports, no multi-window. A title row, a toolbar, one page, a status bar.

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

Redrawn 2026-12-24 at the owner's request, after Hanko and dev-standards `themes/matsuri.md`.

```
+--------------------------------------------------------------+
| [icon] File View            (name in Japanese)       _  []  X |  title row
+--------------------------------------------------------------+
| Record | Charts Tags Health | <the Charts page's own tools>   |  toolbar
+--------------------------------------------------------------+
|   the page, as panels floating on the patterned canvas        |  canvas
+--------------------------------------------------------------+
| Recording  1 of 1 PLC connected  N values  <last message>     |
|                                     project | PLC Toolbox 0.3 |  status bar
+--------------------------------------------------------------+
```

- **Title row** (`title_bar.cpp`, taken from Hanko): drawn by us, dragged and snapped by Windows.
- **Record** comes first and never moves: it is the one button that matters. While recording it
  is filled, says Stop, and counts the time.
- **The project's name**, not its path, is in the status bar next to the app's name and version.
  Hovering shows the path. The window title is `<project> - PLC Toolbox`.
- **Tools** are flat icons, each its own colour, filled while active, each with a tooltip.
- **The font is Segoe UI**, not Matsuri's textbook font, which makes `1`, `l` and `I` hard to tell
  apart in tag names. The canvas pattern and the Japanese name are Matsuri's.
- With no project open the canvas offers New and Open.

**File menu:** New, Open, Close, Exit. New and Open go through the platform's native dialog
(§7.8). All four are disabled while recording — a project cannot be swapped out from under a
running engine, and the alternative is stopping it behind the user's back.

**View menu:** the three pages, and a lane for each tag.

**Selection is held by name, never by index.** Array indices are a load-time artifact that
shifts on every add and delete (§5.9), and the GUI holds its selection across exactly those
events. `Ui` stores the selected PLC, group, and chart as names and re-finds them each frame
with `project_find_*`; a name that no longer resolves clears the selection. This is the same
rule the CLI settled on (§6.1), for the same reason, and it is the single most important
thing to get right in the GUI's state.

The fields are in `ui.hpp`.

One global, plain struct, no allocation. The GUI's entire state is that plus the `Project`.

### 7.4 Tags page — configuration and live values in one table

Left, the tree: PLCs and their groups, always expanded, with a tag count. While recording, each
PLC's icon says whether it is connected. Tags are not in the tree: the table beside it has them,
with room for their names. Right, whatever is selected: a PLC's name / protocol / address, or a
group's rate and its tag table. The tree is **navigation only** (settled while building 9b-3).
Deleting a thing is a button on that thing's own detail pane, and adding one is a form on the
level above it — the project pane adds a PLC, the PLC pane adds a group, the group pane adds a tag.

**Tag names are long.** A program-scope path through nested structures runs past 100 characters.
The tables wrap them, the box to type one in takes the width that is left, and a chart lane gives
the name the whole width.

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

**A lane for each tag** is the default (owner, 2026-12-24: isolated graphs, each its own row, all
panning and zooming together, in a scroll bar). A lane is the tag's full name, its value, and a
plot with its own scale. That is what makes a position in the thousands, a state from 0 to 4 and
an on/off tag readable on one chart. The heights fill the page; when there are too many for that,
lanes stop shrinking and the page scrolls. The **time axis is shared and stays at the bottom**. Lanes
scrolled out of sight are not queried. `ui->chart_together` puts everything on one plot instead,
with a legend above it; clicking a name there hides its line. Neither choice is saved in the project.

**Toolbar:** the chart picker (New chart is in its list), choose tags, lanes on or off, move or
select, zoom out, zoom in, back, pause, newest. **Right-clicking a plot** opens Chart settings
(name, seconds shown, scale, delete), Choose tags, and lanes. `interval_ms` is not offered: it
only matters when a window holds too many rows to draw.

**Moving through time.** Every plot is linked to `chart_from` and `chart_to`.

| | |
| --- | --- |
| Move tool | Dragging moves. Taking hold of a live chart pauses it; recording carries on. |
| Select tool | Dragging marks a stretch on every lane, shows its length, and zooms to it. Escape cancels. |
| Mouse wheel | Zooms. Live, the right edge stays at now. |
| Shift and the wheel | Scrolls the lanes, as does the wheel over a lane's name. |
| Back | Undoes the last select or zoom button, up to 16. |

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

**Hovering** draws a line at that moment on every lane, and each lane's value changes from the
newest to the one at the line. They come from `project_value_at`: recorded values, not ones read
off the drawn line. With one plot for everything, the tooltip lists them.

`project_series` hands back `double` times in Unix **seconds** so ImPlot's time
axis takes them directly, and `double` values pulled from whichever column the row filled. A
`good = 0` row becomes **NaN**, which ImPlot draws as a gap: a device that dropped leaves a
visible hole rather than a flat line across the outage, which is why §5.10 bothers to write
that one bad row per transition.

**Y axis** fits the values when `y_auto` is set, and is the stored min/max otherwise. An on/off lane
is always 0 to 1.

**Live, paused, stopped.** Live, the view slides to end at the newest tick and keeps the width it was
zoomed to. Paused or stopped it holds still, and the whole history can be reached. **Newest** goes
back to the end at the chart's own width. Nothing is drawn past the last tick.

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

The bottom strip, and it is where **every** failure goes: the last message, after the connected
count and `Project.value_rows`. A message too long for its space shows whole on hover.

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

**Checking the look without a person:** `plcgui.exe <project> --page charts|tags|health --chart <name>
--plc <name> --group <name> --record --mouse x,y --click x,y --screenshot out.bmp --delay <ms>`.
`--click` can repeat, and takes `x,y,to_x,to_y` for a drag and a leading `r` for the right button.

Under `gui/src/`. The CLI is one file because it is one dispatch table; the GUI is
three pages plus a shell, and one file per page is the split that stops it sprawling.

| File | Contents |
| --- | --- |
| `main.cpp` | Win32 window, D3D11 device, the loop of §7.2, menus, toolbar, canvas, status bar, the two file dialogs, the command line. |
| `title_bar.hpp` / `.cpp` | The title row and its window messages. |
| `theme.hpp` / `.cpp` | Matsuri's colours and pattern from dev-standards, and the flat toolbar button. |
| `icons.hpp` | The Font Awesome icons in use. The font is a resource in the exe. |
| `screenshot.hpp` / `.cpp` | `--screenshot`: saves the window as a BMP, for tests and the README. |
| `ui.hpp` | The `Ui` struct, the three page functions, and the two status-line helpers every page reports through. Nothing else. |
| `ui_tags.cpp` | Tree, config editors, tag table, write. |
| `ui_charts.cpp` | The Charts page and its part of the toolbar: lanes, time axis, mouse, popups. |
| `ui_health.cpp` | Check button and the results table. |

Each page function is `void ui_tags(Project *p, Ui *ui)`,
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
#define MAX_CHART_TAGS   512     // chart_tags rows across the whole project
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
