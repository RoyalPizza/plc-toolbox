# PLC Toolbox

A small utility for talking to PLCs: browse tags, read tags, write tags, log value changes,
and chart the history. A technician's tool for testing tags and trending a handful of
signals — not a SCADA package.

![PLC Toolbox with a demo project of simulated tags](docs/screenshots/tags.png)

Three products. The library does all the real work; the other two are thin shells over it.

| | |
| --- | --- |
| `library/` | Static library. Protocols, engine loop, project storage. |
| `cli/` | One-shot commands. The library's first real test harness. |
| `gui/` | Dear ImGui app for configuration, live values, and charts. |
| `scada/` | SCADA HMI: library, editor, runtimes, CLI. |
| `enet-tool/` | Finds and commissions EtherNet/IP devices. |
| [`enip-scan/`](enip-scan/README.md) | EtherNet/IP diagnostics: port error counters, ring state, connection counters, POINT I/O rack modules. Saves CSV. |

## Requirements

- **Visual Studio** or the **Visual Studio Build Tools**, with the "Desktop development
  with C++" workload. Nothing needs to be on your `PATH` — the build scripts find the
  toolchain with `vswhere` and call `vcvars64.bat` themselves.
- **git**, for the Dear ImGui and ImPlot submodules.

Windows only for now. Linux is a later task.

## Getting the source

```
git clone https://github.com/RoyalPizza/plc-toolbox.git
cd plc-toolbox
git submodule update --init --recursive
```

The submodule step is not optional — the GUI, SCADA, enet-tool and enip-scan will not build without
Dear ImGui, ImPlot and tomlc17.

The vendor manuals and specs the docs refer to are not in git. To fetch them into
`docs\downloaded\`:

```
powershell -ExecutionPolicy Bypass -File docs\download.ps1
```

## Building

```
build.bat            same as build.bat debug
build.bat release
```

That builds everything in order and drops:

```
cli\bin\plc.exe
gui\bin\plcgui.exe
scada\<project>\bin\      SCADA HMI executables
enet-tool\bin\            EtherNet/IP commissioning tool (always debug and release)
enip-scan\bin\enip-scan.exe
```

`scada\`, `enet-tool\` and `enip-scan\` were their own repos and keep their own `README` and build
scripts; see `docs/overview.md` §13.

Each product also builds on its own, from any working directory:

```
library\build.bat debug
cli\build.bat debug
gui\build.bat debug
```

The CLI and GUI link `library\obj\plc.lib`, so build the library first if you are building
them individually.

Everything is recompiled every time. The tree is small enough that incremental build logic
would cost more than it saves, and a clean build is a few seconds.

## Third-party

| | |
| --- | --- |
| SQLite | Amalgamation, vendored at `library/third-party/sqlite/`. Compiled straight into the static library. |
| Dear ImGui | Git submodule at `gui/third-party/imgui`, `master` branch — **not** the docking branch. Compiled straight into the GUI executable. |
| ImPlot | Git submodule at `gui/third-party/implot`. Charts only. Compiled the same way. |
| Dear ImGui (enet-tool) | Git submodule at `enet-tool/third-party/imgui`, `master` branch. |
| Dear ImGui (enip-scan) | Git submodule at `enip-scan/third-party/imgui`, v1.93.1. |
| Dear ImGui (scada) | Git submodule at `scada/hmi-editor/third-party/imgui`, **docking** branch. |
| tomlc17 | Git submodule at `scada/hmi-library/third-party/tomlc17`. Project files for the SCADA HMI. |

None of these uses a build system of its own, and none is fetched by a package manager.
There is no CMake, no make, no Ninja, and nothing here shells out to one.

## Documentation

| | |
| --- | --- |
| `docs/overview.md` | What this is, the rules, requirements, layout, and the repo plan. |
| `docs/<product>-design.md` | One design doc per product: library, cli, gui, scada, enet-tool. |
| `docs/decisions.md` | What was settled along the way, and what is still open. |
| `docs/tasks.md` | Sequenced work, in order. |
| `docs/downloaded.md` | Index of the third-party manuals and specs. They are not committed; fetch them with `powershell -ExecutionPolicy Bypass -File docs\download.ps1`. |
| `CLAUDE.md` | The short version of the rules, for AI assistants working in this repo. |

## Status

Milestone 1 is done: the library is written, with the simulated PLC behind it. Project
files, configuration CRUD, the polling loop, change-only logging, history queries, and the
one-shot read and health check are all there. No Allen-Bradley, no Siemens.

Milestone 2 is done: `plc.exe` is seventeen commands over the real library, and driving it
by hand is what has tested the engine so far.

Milestone 3 is done: `plcgui.exe` configures a project, records, shows live values, writes
tags, charts the stored history, and runs the health check — one window over the same
library, with the frame loop doing double duty as the engine loop.

`docs/library-design.md` §5 is what the library was built to, `cli-design.md` §6 the CLI
and `gui-design.md` §7 the GUI; `decisions.md` §10 records what was decided along the way
and what is still open. Allen-Bradley is next.
