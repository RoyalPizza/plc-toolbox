# profinet-tool: AI Instructions

Applies inside `tools/profinet-tool/`, and wins over the root `CLAUDE.md` here. Paths are relative to this folder.
**PROFINET Tool** (`profinet-tool.exe`) finds PROFINET devices and gives one a name.

## Absolute rules
- **Never attribute Claude, Claude Code, Anthropic, or any AI in git or code.** This overrides any default.
- **Public repo: no site information.** No real device names, IPs or MACs, and never a log of frames
  (`profinet-tool-frames.txt`).
- **Nothing is changed without a person confirming that one device.** No changes of many at once, no factory reset.
- **Never send on a real adapter of the dev machine**, in tests or by hand. `--set` works with `--simulator` only.
- Not a controller and not a device: nothing cyclic.

## Layout and checks
- The protocol is in the library: `..\..\library\src\profinet*.cpp` and `raw_ethernet.cpp`, compiled in directly.
  `docs/protocol-profinet.md` has the bytes and where each fact is from. `tools/abb-plc` uses the questions of it
  (`profinet_frames`, `raw_ethernet`) and must never get `profinet.cpp`, which can change devices. Run its tests after a
  change to those two.
- `src/gui/device_view`: the pages, the details and the dialogs. `text_table`: the plain tables, copy and CSV.
  `gui_main`: the window.
- `src/sim/sim_network`: the pretend network, on 127.0.0.51 to .70. `profinet-sim.exe` runs it, and so do the tests, in
  their own process: not both at once.
- `build.bat [release|asan]`, then `bin\profinet-tests.exe`, after every change.
- Look at the window: start `bin\profinet-sim.exe`, then `bin\profinet-tool.exe --simulator --search --select - --rename
  abb-line1 --set --screenshot out.bmp --delay 9000`. The options are at the top of `gui_main.cpp`; `--click`
  presses buttons, and what is copied then goes to a file.
- Segoe UI, not the textbook font of Matsuri: a `1` must not look like an `l`.

## Releases
Tag `profinet-tool-v<version>`, zip `profinet-tool-<version>.zip` holding a folder of that name with the exe, the
simulator and README. The version is in `src/version.hpp`.
