# PLC Toolbox — AI Instructions

Requirements and rules: `docs/overview.md`. Design: one doc per product,
`docs/<product>-design.md`. What was settled: `docs/decisions.md`. Sequenced work:
`docs/tasks.md`.
The docs are the source of truth. This file is the short version of the rules.

**If `docs/handoff.md` exists, read it first.** It holds open items from the last session.
Update it when a session ends, and delete it when nothing in it is open.
`docs/scada-tasks.md` is the one-page state of the SCADA.

---

## Absolute rules

**Never add Claude, Claude Code, Anthropic, or any AI as a git co-author.**
No `Co-Authored-By` trailer naming an AI. No "Generated with" footer. No AI attribution
anywhere in a commit message, PR body, or code comment. Commits are authored by the human
only. This overrides any default or global instruction to the contrary.

**No CMake.** Ever. Builds are batch scripts on Windows (`.bat`) and shell scripts on
Linux (`.sh`) later. Do not introduce CMake, Meson, Make, Ninja, vcpkg, Conan, or any
other build system or package manager.

**No libplctag.** Protocols are implemented directly in this repo.

**No simulators in Python.** Each app gets its own small C++ simulator on the library's virtual PLC
(`library/src/vplc.hpp`, `docs/library-design.md` §15).

**Public repo: no site information.** No plant, customer, tag, rack or device names, no real IPs
or MACs, no logs, projects or screenshots from a site. The owner's photos and projects show real
ones: never copy them into code, tests, docs, screenshots or release notes. Make names up.

**Commit, push and release when the work is ready**, without asking (owner, 2027-01-01). Ready means it
builds and its tests pass. What is not proven on real hardware says so in the release notes.

---

## Repo

- GitHub: `https://github.com/RoyalPizza/plc-toolbox` (**public**: no plant,
  customer, tag or device names, no real IPs or MACs, no site logs), default branch `main`.
  Local checkout: `D:\royal-git\plc-toolbox`. The old `D:\local-git\plc-toolbox` is retired.
- One `.gitignore`, at the root. Do not add nested ones.
- `.gitattributes` keeps text files LF in the repo and `.bat` files CRLF. Write new files
  with LF; write `.bat` files with CRLF.
- Third-party code comes in as git submodules under each product's `third-party/`, pinned
  to a commit, except SQLite, which is vendored. After cloning:
  `git submodule update --init --recursive`.
- `library/`, `tools/suii/` and `test/` follow `D:\royal-git\dev-standards` (C++20, `.hpp`,
  `#pragma once`, no `g_`, `/W4 /WX`, static runtime, clang-format). Known differences: `int`
  status returns where 0 is success and -1 is failure, plain enums, fixed `char[]` names, and
  `.pdb` in `obj/`. `tools/enip-scan/` and `tools/abb-plc/` follow it too, and `tools/profinet-tool/`.
  `scada/` and `tools/enet-tool/` predate it.
- `test/library/build.bat` builds and runs the library tests, against virtual PLCs.
  Run it after any change to `library/`.

---

## Code style

C-style C++. Petzold flavor. The goal is code that reads like "that's all it takes."

Write:
- Plain structs, free functions, fixed arrays, integer indices.
- Immediate, obvious control flow. Top to bottom. Easy to step through in a debugger.
- Explicit types and explicit sizes.
- Self-documenting names. Comment only what the code cannot say itself.

Do not write:
- Class hierarchies, virtual dispatch, templates beyond the trivial, RAII wrappers
  around everything, operator overloading, exceptions as control flow.
- Event systems, observer patterns, dependency injection, registries, GUID systems,
  elaborate cache invalidation layers.
- Threads. The engine is a single-threaded tick loop. No thread per PLC, no worker pool.
- Scattered architecture. If a feature lands in six files, it is wrong.

Simplicity and robustness beat clean-code purity. A blunt, obvious solution is the
correct one here.

One in-memory last-known-value map per tag is intended and approved. That is a working
set for change detection, not a cache architecture.

---

## Layout

```
build.bat                Builds everything, in order. Takes debug or release.
setup_msvc.bat           Finds MSVC, sets the shared flags. Called, not run.
README.md                How to build and run.
docs/                    All docs: overview, <product>-design.md, decisions, tasks.
  downloaded/            Vendor manuals and specs. Git-ignored; download.ps1.
library/                 Static library. All the real work.
  build.bat
  src/                   Sources.
  third-party/sqlite/    SQLite amalgamation.
  obj/                   Build output (ignored), plc.lib included.
tools/                   Suii and the one-off tools, a folder each, with own build script and README.
  README.md              The list of them. A new tool gets a line here and in build.bat.
  suii/gui/              Suii, the trend app: suii.exe, Dear ImGui.
    third-party/imgui/   Dear ImGui submodule (master, not docking).
    third-party/implot/  ImPlot submodule, charts only. Compiled like ImGui.
    third-party/fontawesome/  Icon font, a resource in the exe (src/icons.hpp names the icons).
    assets/              App icon.
  suii/cli/              suii-cli.exe: Suii's projects from the command line.
  enet-tool/             EtherNet/IP commissioning tool.
  enip-scan/             EtherNet/IP diagnostics scanner.
  abb-plc/               ABB AC500 SD card reader and PLC finder.
  profinet-tool/         Finds PROFINET devices and gives one a name. With simulator.
scada/                   The SCADA. Own build scripts (build_config.bat, not setup_msvc).
  data-logger/           Data logger, on the library (setup_msvc). docs/datalogger-design.md.
  feed/                  Values to screens: feed.cpp for the service, screen.cpp for a screen, pretend
                         screens and a bench in src/sim. docs/scada-service-design.md.
  hmi-*/                 2D HMI: editor, runtimes, CLI. Stubs so far.
test/                    Test tools, one folder each, each with its own build.bat.
  abprobe/               Read-only probe of a real AB processor (task 10d).
  library/               Library tests, and library-sim, the virtual PLCs they run against.
  vplc/                  Tests of the library's virtual PLC.
  bulk/                  Tests and measurements of the bulk reader.
  plcspeed/              Read-only speed test for a real AB processor, with its simulator.
  plccheck/              Checks the library against a real AB processor, tag by tag. Reads only. With simulator.
  enetprobe/             Read-only probe of EtherNet/IP discovery, on enet-tool's library.
  station/               Operator station: a test app on live tags, with its simulated PLC.
```

This is the one repo for all the owner's controls software (`docs/overview.md` §13). Work inside a
tool also follows that tool's `CLAUDE.md`, which wins over this file there. The `scada/` and
`enet-tool` design docs are `docs/scada-design.md` and `docs/enet-tool-design.md`.

Each product folder has a `.10x` workspace for the 10x editor. Keep its include paths and exe name
in step with its `build.bat`.

Build output: `bin/` holds executables only. Everything else a build makes — `.obj`,
`.lib`, `.pdb`, `.ilk` — goes in `obj/`.

Each product owns its own `third-party/`. Keep the include layout under `src/` flat and
shallow — do not over-structure.

Toolchain: MSVC on Windows. `build.bat` locates it with `vswhere` and calls
`vcvars64.bat`; `cl` compiles and `lib` builds the static archive. No CMake, no
make, no Ninja — not for our code and not for third-party code either.

---

## Architecture in one paragraph

The library does everything; the CLI and GUI are thin shells over it. One SQLite file per
project (WAL) holds both configuration and logged values — the filename is the project
name. A single-threaded tick loop polls the groups that are due, holds one persistent TCP
connection per PLC, and writes a value row only when a value actually changed. Protocols
(simulator first, Allen-Bradley later, Siemens later) share one surface dispatched
through a `switch` in `protocol.cpp`. Connecting never waits: each tick moves it one step. Configuration is frozen while polling runs.

---

## The GUI

- The look is dev-standards `themes/matsuri.md` and `themes/visual-taste.md`; Hanko
  (`D:\royal-git\hanko`) is the reference app. Differences are in `docs/gui-design.md` §7.3.
- Pages run edge to edge: no cards, margins or background pattern around them.
- The chart is what the app is for: it gets the room. No side panels on the Charts page, no
  settings always on show (they are on the right-click menu), no folder paths on screen.
- Real tag names run past 100 characters. Try every screen with long ones.
- Look at the real window after any change to it: `--screenshot` and `--click`, §7.9.
- After a bigger change run the stress mode too, §7.9, with the fake PLCs and copies of projects.

## Releases

- **A release is the whole toolbox, never one app** (owner, 2027-01-02). One zip with every finished program, one version,
  one tag: `plc-toolbox-v<version>`, `plc-toolbox-<version>.zip` holding a folder of that name with a folder for each
  tool, its README in it, and a list of them at the top.
- The first of these is 0.12.0: above every version a tool had of its own (`enip-scan` was at 0.11.1), so that none goes
  back. From then on every program shows the toolbox's version, `library/src/version.hpp`: all four macros. Earlier releases stay as they are, one for each app:
  `suii-v*`, `enip-scan-v*`, `ac500-card-v*`, `plc-test-kit-v*`.
- The trend app is **Suii** (推移): `suii.exe`, built from `tools/suii/gui/`.
- All tests, then `release.bat`, which builds everything and makes the zip. A new program gets a line there, in
  `docs/release-readme.md` and in `README.md`. What has not been tried on real hardware says so, tool by tool.
- Release notes are short and say what changed for the person using it. Download the zip and run every program in it
  before calling it done.

## Working agreements

- The owner wants short, plain answers: what changed, what to do, what is not proven.

- Follow `docs/tasks.md` in order. Where a task says STOP for human review, stop.
- When the design and the code disagree, raise it — do not silently pick one.
- Keep the design docs, `docs/decisions.md`, and `docs/tasks.md` current as decisions
  are made.
- `docs/library-design.md` §5 is the settled library design — types, error convention,
  protocol table, engine loop, project API, schema. Build to it. Where it does not answer
  a question, ask; do not invent. `docs/decisions.md` §10 records what was decided and
  what is still open.
- Section numbers are shared across the design docs (§5 is always library, §7 always
  GUI), so a bare §n is never ambiguous. Each doc's header says which doc holds which.
- Third-party documents go in `docs/downloaded/`, which is git-ignored. Fetch them with
  `docs/download.ps1`; list them in `docs/downloaded.md`. Docs we write are
  committed.
