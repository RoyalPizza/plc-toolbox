# PLC Toolbox

Tools for people who work on PLCs. The main one, **Suii** (推移, "change over time"), records PLC tags and trends them on a
chart: a technician's tool for testing tags and watching a handful of signals, not a SCADA
package.

![Charts page: each tag in a lane of its own, on one time axis](docs/screenshots/charts.png)

![Tags page: live values, with a box to write each one](docs/screenshots/tags.png)

## Features

- Talks to Allen-Bradley CompactLogix and ControlLogix over EtherNet/IP. Nothing from Rockwell
  needs to be installed. A simulated PLC is built in for trying it out.
- Polls each group of tags at its own rate, down to 10 ms, from several PLCs at once. One that is
  down does not slow the others, and it reconnects by itself.
- Records only changes, into one SQLite file per project. Time that was not recorded shows as a
  gap.
- Charts each tag in a lane of its own, with its own scale, as many as you like. They pan and zoom
  together, live or over any part of the history. Drag over a stretch of time to zoom into it.
- A bar through all charts shows the value where it crosses each line. Click to pin it.
- Loads the PLC's list of tags, and finds one by any part of its name while you type.
- Writes tags, and says so when the PLC refuses.
- Checks that every PLC answers and every tag exists.
- `suii-cli.exe` does the same from the command line, and lists a PLC's tags with `suii-cli browse`.

The repo also holds:

| | |
| --- | --- |
| [`tools/`](tools/README.md) | Suii, and small one-off tools: EtherNet/IP diagnostics and commissioning, ABB AC500 SD cards, PROFINET device names. |
| `scada/` | A SCADA HMI: library, editor, runtimes, CLI. |

## Status

Suii 0.6, a test version. The Allen-Bradley driver has connected to one real Logix processor
and read its tags; long recordings and writes have only been tried on a fake one. Writing a tag
changes the running PLC, with no confirmation.

Not there yet: whole structures and strings, Siemens S7, Linux.

## Requirements

- Windows 10 or later. The programs are single exe files that need nothing installed.
- To build: Visual Studio or its Build Tools with "Desktop development with C++", and git. The
  build scripts find the compiler themselves.

## Building

```
git clone --recurse-submodules https://github.com/RoyalPizza/plc-toolbox.git
cd plc-toolbox
build.bat release
```

`build.bat` alone builds debug. Each folder also has its own `build.bat`; those of Suii in `tools\suii` need
`library` built first, in the same configuration.

## Running

Suii is `tools\suii\gui\bin\suii.exe`:

1. **File > New** and choose where to save the project.
2. On **Tags**, press **Add PLC**. For Allen-Bradley the address is its IP, which means slot 0; add
   `/1/<slot>` for another slot, as in `192.168.1.10/1/3`. Then give it a group with a poll rate, and
   the group its tags: `Speed`, `Line.Speed`, `Temps[3]`, or a program's tag as Studio 5000 shows it,
   `\Main.Count` (`Program:Main.Count` works too). Double-click a row to change it.
3. On **Charts**, press **New chart**, then **Choose tags**. Right-click the chart for its settings.
4. Press **Record**. Tags and charts can only be changed while stopped.

Messages are also written to `suii.log` beside the exe.

`tools\suii\cli\bin\suii-cli.exe` with no arguments lists its commands:

```
suii-cli create line.plcproj
suii-cli add-plc line.plcproj Press abcip 192.168.1.10
suii-cli browse line.plcproj Press
```

## Tests

Each folder in `test` has a `build.bat`; build `library` first, in the same configuration.

| | |
| --- | --- |
| `test\library` | The library's tests, the Allen-Bradley driver included, against virtual PLCs on loopback addresses. |
| `test\vplc` | Tests of the virtual PLC itself. |
| `test\bulk` | Tests and measurements of the bulk reader, for programs that poll tens of thousands of tags. |
| [`test\station`](test/station/README.md) | A small operator station that shows how an app uses the library, with a simulated PLC. |
| [`test\plcspeed`](test/plcspeed/README.md) | How fast a real processor hands over tags. Only reads. |
| [`test\plccheck`](test/plccheck/README.md) | Checks the library against a real processor: every kind of tag, read two ways and compared. Only reads. |
| `test\abprobe` | A read-only check of a real processor. |

## Docs

| | |
| --- | --- |
| `docs/overview.md` | What this is, the rules, requirements, layout. |
| `docs/<product>-design.md` | One design doc per product. |
| `docs/protocol-ethernet-ip.md` | How EtherNet/IP and CIP work on a Logix processor. |
| `docs/protocol-profinet.md` | How PROFINET devices are found, named and asked. |
| `docs/decisions.md`, `docs/tasks.md` | What was settled, and what is left. |
| `docs/downloaded.md` | The vendor manuals the docs refer to. They are not in git; `docs\download.ps1` fetches them. |

## Credits

| | |
| --- | --- |
| SQLite | Amalgamation, vendored at `library/third-party/sqlite/`. Compiled straight into the static library. |
| Dear ImGui | Git submodule at `tools/suii/gui/third-party/imgui`, `master` branch — **not** the docking branch. Compiled straight into the GUI executable. |
| ImPlot | Git submodule at `tools/suii/gui/third-party/implot`. Charts only. Compiled the same way. |
| Font Awesome 6 Free | The Solid font, vendored at `tools/suii/gui/third-party/fontawesome/` with its license. Built into the GUI executable. |
| Dear ImGui (enet-tool) | Git submodule at `tools/enet-tool/third-party/imgui`, `master` branch. |
| Dear ImGui (enip-scan) | Git submodule at `tools/enip-scan/third-party/imgui`, v1.93.1. |
| Dear ImGui (abb-plc) | Git submodule at `tools/abb-plc/third-party/imgui`, v1.93.1. |
| Dear ImGui (profinet-tool) | Git submodule at `tools/profinet-tool/third-party/imgui`, v1.93.1. |
| Dear ImGui (scada) | Git submodule at `scada/hmi-editor/third-party/imgui`, **docking** branch. |
| tomlc17 | Git submodule at `scada/hmi-library/third-party/tomlc17`. Project files for the SCADA HMI. |

SQLite is public domain; Dear ImGui, ImPlot and tomlc17 are MIT licensed; the Font Awesome font is
SIL OFL 1.1.
