# Suii

`suii.exe`, the trend app: a Dear ImGui window over the same library as the CLI. One window, one thread.
The frame loop is also the engine loop, so recording runs while the window draws.

Three pages:

- **Tags.** The PLC → group → tag tree, add and delete, live values, and writing a tag.
- **Charts.** Saved charts of logged history, drawn with ImPlot. They update live while
  recording.
- **Health.** Checks every PLC and tag: does it exist, is it communicating.

File → New / Open / Close manages the project file. Configuration is locked while recording.

## Build

```
tools\suii\gui\build.bat [debug|release]
```

Needs `library\obj\plc.lib` first, and the submodules:

```
git submodule update --init --recursive
```

Output: `tools\suii\gui\bin\suii.exe`.

## Run

```
suii.exe [project.plcproj]
```

With a path it opens that project. Without one it starts empty; use File → Open.

## Files

| File | What it is |
| --- | --- |
| `src/main.cpp` | Window, frame and engine loop, menu, run control, status bar, file dialogs. |
| `src/ui_tags.cpp` | Tags page. |
| `src/ui_charts.cpp` | Charts page. |
| `src/ui_health.cpp` | Health page. |
| `src/ui.h` | UI state shared by the pages. |
| `third-party/imgui/` | Dear ImGui submodule (master, not docking). |
| `third-party/implot/` | ImPlot submodule, charts only. |

## Docs

Design: `docs/gui-design.md` (§7).
