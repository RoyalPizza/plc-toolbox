# PLC Toolbox — Overview

What this repo is, the rules, the requirements, the layout, and the plan.

Section numbers are shared across the design docs, so a reference like §5.4 always means one place: §1–4, §9, §13 `overview.md` · §5, §8, §11, §12, §14, §15, §16 `library-design.md` · §6 `cli-design.md` · §7 `gui-design.md` · §10 `decisions.md`. `[proto §n]` is `protocol-ethernet-ip.md`.

---

## 1. What this is

A small utility for talking to PLCs: browse tags, read tags, write tags, log value
changes, and chart the history. It is a technician's tool for testing tags, trending a
handful of signals, and showing someone a frozen chart. It is **not** a SCADA package —
no alarms, no redundancy, no historian product.

Three deliverables:

| Product   | Kind           | Purpose                                                     |
| --------- | -------------- | ----------------------------------------------------------- |
| `library` | static library | All real work: protocols, engine loop, project storage.      |
| `cli`     | executable     | One-shot commands. First real test harness for the library.  |
| `gui`     | executable     | Suii, the Dear ImGui app: configuration, live values, charts. |

Expected scale is 2–3 PLCs and tens of tags. Not twelve PLCs, not thousands of tags.
Design for that size and stay simple.

---

## 2. Constraints and coding style

These are hard rules. Code that violates them gets rejected.

- **C-style C++.** Petzold flavor. Plain structs, functions, arrays, indices. Not
  idiomatic modern C++. No template metaprogramming, no deep class hierarchies.
- **Simplicity and robustness over clean-code purity.** The code should read like
  "that's all it takes." Scattered architecture is a defect.
- **Immediate, obvious control flow.** No heavy multi-threading, no mutex forests, no
  event/observer systems, no GUID systems, no elaborate cache invalidation.
- **No CMake.** Build with batch scripts on Windows (`.bat`), shell scripts on Linux
  (`.sh`) later. Windows is the first target.
- **Toolchain:** MSVC on Windows (`cl` compiles, `lib` archives). The build scripts
  locate it with `vswhere` and call `vcvars64.bat`; nothing has to be on the PATH
  beforehand. GCC is the Linux story, later.
- **No libplctag.** Protocols are implemented directly in this repo.
- **Cross-platform intended**, Windows first. Keep platform-specific code isolated and
  obvious rather than abstracted behind layers.
- **Self-documenting code preferred.** Add docs only where the code cannot carry it.
- **Never add Claude or any AI as a git co-author.** No AI attribution in commits.

One in-memory last-known-value map per tag is acceptable and intended. That is a working
set for change detection, not a cache architecture.

---

## 3. Requirements

### 3.1 PLC communication

- Browse tags, read tags, write tags.
- The first implemented protocol is a **simulated PLC** that presents the same library
  API surface as a real protocol. It exists so the app can be developed and tested
  without hardware.
- Real protocols, in order: **Allen-Bradley Ethernet / CIP** (modern processors only —
  no Logix 500 or older platforms), then **Siemens S7** (reverse-engineered; no public
  spec).

### 3.2 Configuration

- **Device (PLC):** name, protocol, connection address. Minimum fields the library needs
  to connect. Protocol is what the library dispatches on (§5.4); there is no separate
  model field.
- **Group:** name, parent device, poll rate (10 ms minimum, up to seconds; see §5.7
  for why sub-10 ms is not real).
- **Tag / item:** name, parent group, explicit data type (bool, int, real, etc.). Types
  are declared, not inferred.

Hierarchy is strictly **PLC → Group → Tag**.

### 3.3 Health check

A soft check per device and per tag: does it exist, is it communicating. Device health is
whether the PLC can be connected to. Tag health is whether the tag exists on that PLC —
answered by a direct check where the protocol offers one, otherwise by reading it.

It is **one bulk call** over the whole configuration (§5.8), not a per-item API. It returns
a count of problems and leaves the per-item detail on the structs. Mainly a CLI feature;
the GUI may surface it later. Treated as an important feature, not an afterthought.

### 3.4 Project and data

- One SQLite file holds **both** configuration and historical values.
- The project name **is** the filename, with a `.plcproj` extension by convention.
  Creating a project creates the file. There is no
  custom dialog asking the user to type a project *name* — the GUI uses the platform's
  native save dialog and takes the filename from it, and that dialog does its own overwrite
  prompt. The CLI overwrites an existing file without asking.
- Value **changes** are logged for every tag in the project, not only charted tags.
- The live value of a tag is simply the most recent stored row for that tag.
- Charts are always a replay of stored history. There is no separate live buffer.

### 3.5 Trending / DCR

- Charts are saved in the project and can be reopened.
- Multiple tags per chart, one color per tag.
- Time window / length, and sample interval.
- Each tag in a lane of its own by default, or all of them on one plot.
- Pan, zoom and select a stretch of time; every lane moves together.
- Y-axis either auto (data range plus padding) or manual min/max.
- Play/pause freezes the view.

### 3.6 Run control

A start/stop (record) button. Configure first, then start polling. **Configuration is
frozen while running** so that TCP connections are not torn down every time a tag is
edited.

---

## 4. Repo layout

```
build.bat                Builds everything, in order.
setup_msvc.bat           Finds MSVC, sets the shared flags.
README.md                How to build and run.
docs/                    All documentation: overview, one design doc per product,
                         decisions, tasks, protocol notes.
  downloaded/            Vendor manuals and specs (git-ignored, download.ps1).
library/
  build.bat
  src/                   Library sources and headers.
  third-party/sqlite/    SQLite amalgamation.
  obj/                   Build output (git-ignored), plc.lib included.
cli/
  build.bat
  src/
  obj/  bin/
gui/
  build.bat
  src/
  third-party/imgui/     Dear ImGui (git submodule).
  third-party/implot/    ImPlot (git submodule), for the charts page.
  third-party/fontawesome/  The icon font, built into the exe.
  assets/                The app icon.
  obj/  bin/
scada/                   SCADA HMI, its own build scripts (§13).
tools/                   One-off tools, a folder and build script each (§13). README.md lists them.
```

Every build puts only executables in `bin/`. Everything else it makes — `.obj`, `.lib`,
`.pdb`, `.ilk` — goes in `obj/`. So the library has no `bin/`; its `plc.lib` is in `obj/`.

Each product owns its own `third-party/`. The CLI has none — it only links the static
library. Include layout under `src/` stays flat and shallow; do not over-structure.

---

## 9. Milestones

1. **Library with the simulated PLC.** Project storage, engine loop, CRUD while stopped,
   change-only logging, health check, explicit tag types. No AB, no Siemens. Problems
   found at this stage are expected — the CLI is what shakes them out.
2. **CLI.** Exercise project operations, health check, writes, and the simulator end to
   end. It drives the real engine loop under an auto-stop budget (§5.7), so the tick loop
   and change detection are tested here rather than waiting for the GUI. Iterate the
   library as gaps appear.
3. **GUI.** Dear ImGui app, once the CLI proves the library is useful. Tags, charts, and
   health as three pages over the library, with the engine ticking inside the frame loop and
   ImPlot drawing the trends. Chart CRUD and configuration editing land here, because this
   is the milestone that needs them. Designed in §7.
4. **Allen-Bradley Ethernet/CIP.** Research, then implement.
5. **Siemens S7.** Research, then implement.

A sixth follows but is not a milestone in its own right: the Linux build — `.sh` scripts,
GCC, BSD sockets, and a native file dialog for that platform.

---

## 13. One repo for all the PLC apps

This repo is the home for all the owner's controls software, big and small. Most of it talks to a
PLC and needs the same communications code, so it lives together and builds together. No
versioning, no submodules of our own code, one `build.bat`. Three kinds of thing:

- **The library.** Every way of talking to a PLC, in one place (§13.4).
- **The products.** Suii (`gui/`, with `cli/`), and the SCADA system in `scada/`: an editor, a
  runtime, and in time a service for data logging, alarms and reports.
- **The one-off tools**, in `tools/`. Small, specific, built when needed. Some do not talk to a PLC
  at all. Expect a dozen or more.

### 13.1 What is in it

| Folder       | What it is                                            | Came from              |
| ------------ | ----------------------------------------------------- | ---------------------- |
| `library/`   | The shared library. Protocols, engine, project file.  | here                   |
| `cli/`       | One-shot commands over the library.                   | here                   |
| `gui/`       | Config, live values, writes, logging, charts.         | here                   |
| `scada/`     | The SCADA HMI: library, editor, runtimes, cli.        | `scada-toolbox` repo   |
| `tools/enet-tool/` | EtherNet/IP device finder and commissioning tool. | `plc-enet-tool` repo |
| `tools/enip-scan/` | EtherNet/IP diagnostics scanner, saves CSV.   | `controls-tools` repo  |
| `tools/abb-plc/` | ABB AC500 SD card reader and PLC finder.        | here                   |
| `tools/profinet-tool/` | Finds PROFINET devices, gives one a name.   | here                   |

`scada/` and `tools/enet-tool/` were copied in as they were, without their git history. They keep
their own build scripts for now; the top-level `build.bat` calls them. Their `CLAUDE.md`
still applies inside their folders. `tools/enip-scan/` was merged in with its git history and release
tags, and keeps its own build script, `CLAUDE.md`, `README.md`, `TASKS.md` and version number.

All documentation lives in the root `docs/`, one design doc per product. Docs we write are
committed. Other people's documents (vendor manuals, specs, RFCs, reference source) live in
`docs/downloaded/`, which is git-ignored and filled by `docs/download.ps1`;
`docs/downloaded.md` says what each one is.

Not moved in:

- `datalogger` — retired. It uses libplctag and CMake, both ruled out here (§2). Its idea,
  logging unattended as a Windows service, can come back as a mode of the trend app.
- `soft-plc` (was `plckit`) — a soft PLC. It is a PLC rather than something that talks to
  one.
- `plc-ai`, `plc-siemens-drive` — notes and one-off project files, not apps.
- `stercom-can` — CAN to power electronics, not PLCs.

### 13.2 Where it is going

Four apps on one communications library:

| App        | Job                                                           |
| ---------- | ------------------------------------------------------------- |
| Tag tool   | Connect, browse, read, write. Nothing saved. Like ascomm.     |
| Trend      | Log value changes to a project file and chart them.           |
| SCADA      | The full HMI in `scada/`.                                     |
| Enet tool  | Find and commission EtherNet/IP devices.                      |

All of them use one `library/`. Its recording half (engine, storage, SQLite) is only linked into the
apps that record; the rest get the protocols, the sockets and live tags (§5.1, §14). Today's `gui/` is
the trend app. `scada/` and `tools/enet-tool/` move onto the library's communications code instead of
their own.

### 13.3 Known mismatches

- `scada/hmi-editor` uses the Dear ImGui **docking** branch. `gui/` uses master. Each
  product owns its `third-party/`, so both can stay; pick one if they ever share UI code.
- `scada/` and `tools/enet-tool/` each find MSVC their own way instead of using `setup_msvc.bat`.
  They skip that step when `cl` is already on the path, so the top-level build only pays
  for it once.
- `tools/enet-tool/src/lib` has its own EtherNet/IP and CIP code beside `library/src/abcip.cpp`.
  Two copies of one protocol until task 13 merges them. `tools/enip-scan/src` is a third.

### 13.4 What the library is meant to hold

Everything ever needed to talk to a PLC. Allen-Bradley first:

| Way of talking | For | Today |
| -------------- | --- | ----- |
| Reading and writing tags (CIP explicit messaging) | Suii, apps with a screen | `abcip.cpp`, `live.cpp` |
| Bulk reading by symbol ID, UDTs included | The data logger, SCADA | `bulk.cpp` |
| Playing a PLC, for simulators | Testing everything | `vplc.cpp` |
| Diagnostics: identity, port and connection counters | tools | Only inside `tools/enip-scan` and `tools/enet-tool` |
| Being a device in the PLC's I/O tree, with our own EDS file (implicit messaging, UDP 2222) | Not decided | Not designed |

The last one is a different kind of thing: the PLC opens the connection to us and expects data on a
fixed schedule, and faults the connection when it is late. Whether the tick loop can hold that
schedule is the first question for its design.

Siemens comes later, and may be the reason to divide the library by vendor. Not before.
