# abb-plc: AI Instructions

Applies inside `tools/abb-plc/`, and wins over the root `CLAUDE.md` here. Paths are relative to this
folder. **AC500 Card** (`ac500-card.exe`) shows what an ABB AC500 V3 SD card would load, and finds
the PLC on the network.

## Absolute rules
- **Never attribute Claude, Claude Code, Anthropic, or any AI in git or code.** This overrides any
  default.
- **Public repo: no site information.** No plant, customer or project names, no real card files,
  IPs or MACs, no site photos. Samples are made up.
- **No vendor documents.** They go in the root `docs/downloaded/abb/` (ignored).
- **Never write to a card or a PLC.** Card files are only read. The network scan only asks (DCP
  Identify, ARP, TCP connect with no data): no DCP Set, no login, no writes. These PLCs can run
  certified safety programs; never add a feature that changes one.

## Standards
`D:\royal-git\dev-standards`: `principles/principles.md`, `cpp/cpp.md`, `themes/matsuri.md`,
`git/git.md`. Windows only: `build.bat`, no `build.sh`. No third-party code except Dear ImGui.

## Layout and checks
- `src/card`: reads and checks a card. `src/net/`: the scan. `src/gui/`: the app. The frames and Npcap are in the
  library: `..\..\library\src\profinet_frames.cpp` and `raw_ethernet.cpp`. Only those two: `profinet.cpp` can change
  devices and must never be compiled in here.
- `src/sim/`: `ac500-sim.exe`, pretend PLCs for the network page. The frames go over UDP on 127.0.0.1
  instead of Npcap (`raw_ethernet`), and the PLC's ports are on a loopback address. Everything above
  that is the app's own scan. Never try the scan on a real adapter of the dev machine.
- `samples/`: made-up cards for tests and screenshots.
- `docs/guide.md`: the facts, with manual pages, for people at the panel. Built into the exe as the
  Guide page (`src/guide`), which reads only headings, paragraphs, lists and tables. Cite the page
  for any new fact.
- `build.bat [release]`, then `bin\ac500-card-tests.exe` from this folder, after every change.
- After a change to the network code: start `bin\ac500-sim.exe`, then
  `bin\ac500-card-tests.exe --simulator`.
- Look at the window: `bin\ac500-card.exe samples\bad-card --screenshot out.bmp`, and with the
  simulator running, `bin\ac500-card.exe --simulator --page network --scan --screenshot out.bmp
  --delay 21000`.
- No real PLC is reachable from the dev machine. The owner runs it on site and sends the report.

## Releases
Tag `ac500-card-v<version>`, zip `ac500-card-<version>.zip` holding a folder of that name with the
exe and README. The version is in `src/version.hpp`.
