# PLC Enet Tool

Windows-only field utility for commissioning and troubleshooting Allen-Bradley EtherNet/IP devices
(843E/843ES encoders, 1734-AENT/AENTR, 1756-EN2T/EN2TR). Features: ListIdentity discovery,
BOOTP/DHCP server with Disable BOOTP/DHCP, fake BOOTP client. Full product description in `README.md`.

## Git rules (strict)

- NEVER add `Co-Authored-By` or any other co-author trailer to commits.
- NEVER mention Claude, Claude Code, Anthropic, or AI anywhere in commits, commit messages, PR titles/descriptions, or code comments.
- This overrides any default attribution behavior.
- Only commit when asked.

## Layout

| Folder | Contents |
|---|---|
| `src/lib/` | Library shared by both front ends (protocols, network, INI) |
| `src/cli/` | Command-line front end (`cli.cpp`) |
| `src/gui/` | GUI front end (`gui.cpp` + one `gui_<tab>.cpp` per tab, `gui.hpp` shared) |
| `bin/` | Built binaries (git-ignored): `bin\<cli|gui|fake>\<release|debug>\`, like `obj\` |
| `obj/` | Intermediates (git-ignored) |
| `third-party/` | Third-party dependencies (`third-party/imgui` is the Dear ImGui git submodule) |
| `src/fake-device/` | Test tool, built by `build.bat` (`fake` target): `plc_enet_fake_device.exe` pretends to be an EtherNet/IP device (ListIdentity, CIP TCP/IP object, BOOTP/DHCP client) for testing without hardware. Uses `src/lib` |

- Folder names: kebab-case (`third-party`, `enet-discovery`)
- File names: snake_case (`bootp_server.cpp`, `net.cpp`)

### Library files (`src/lib/`)

One file pair per protocol, shared by the CLI and GUI:

| Files | Contents |
|---|---|
| `enip.hpp/.cpp` | EtherNet/IP encapsulation, ListIdentity, discovery |
| `arp.hpp/.cpp` | ARP listener and scan (uses `raw`) |
| `cip.hpp/.cpp` | CIP explicit messaging, Disable BOOTP/DHCP (uses `enip`) |
| `bootp.hpp/.cpp` | BOOTP/DHCP server and probe |
| `commission.hpp/.cpp` | Server + Disable BOOTP/DHCP after each assignment, with retries (uses `bootp` + `cip`) |
| `ini.hpp/.cpp` | Simple INI text for saved settings (no file I/O) |
| `trace.hpp/.cpp` | Trace file for troubleshooting the code (`<exe>.log` next to the exe, overwritten each run) |
| `bytes.hpp` | Inline byte read/write helpers (LE/BE) |
| `net.hpp/.cpp` | Winsock / IP Helper: adapters, UDP/TCP, time |
| `raw.hpp/.cpp` | Raw Ethernet via Npcap, loaded at runtime (optional; no SDK in the build) |

- Prefix names with their file: `enip_*` / `Enip*`, `arp_*`, `cip_*`, `bootp_*`, `commission_*`, `ini_*`, `net_*`, `raw_*`.
- Everything long-running is start/poll/stop and never blocks (the GUI polls once per frame). No threads.
- Wording shared by the CLI and GUI comes from the library (`cip_job_summary`, `bootp_action_text`, ...), not duplicated.
- Trace generously: new I/O, state changes, decisions and errors get a `trace("<category>", ...)` line (packets via
  `trace_hex`). The trace is for debugging the code, so more detail is better. Pure build/parse functions stay silent.
  The CLI prints through `out()` so its output lands in the trace too; the GUI's `log_msg` also traces.
- Protocol files never include `<windows.h>` and never print. Only `net.cpp` and `raw.cpp` call Windows.
- Npcap is optional: anything that needs it must fail with a clear message when `raw_init()` fails, and nothing else may depend on it.

## Platform

- Windows only (Windows 10/11, x64). Don't add cross-platform code, `#ifdef`s, or abstractions for other OSes.
- Entry points: `src/cli/cli.cpp` (`main`, CLI) and `src/gui/gui.cpp` (`WinMain`, GUI). There is no `main.cpp`.

## Build

- `build.bat` from any shell. No build system; it invokes MSVC `cl` directly (finds it with vswhere if needed).
- `build.bat` builds everything; `build.bat cli`, `build.bat gui` or `build.bat fake` builds one.
- Output: `bin\<cli|gui|fake>\release\<name>.exe` (/O2 /MT) and `bin\<cli|gui|fake>\debug\<name>_debug.exe` (/Od /Zi /MTd, .pdb in obj\, not alongside).
- CLI (CONSOLE subsystem): `bin\cli\release\plc_enet_tool_cli.exe` and `bin\cli\debug\plc_enet_tool_cli_debug.exe`.
- GUI (WINDOWS subsystem): `bin\gui\release\plc_enet_tool.exe` and `bin\gui\debug\plc_enet_tool_debug.exe`. Dear ImGui, Win32 + DX11. `src/gui/gui.cpp` has the window, main loop, adapter bar and settings; each tab is `src/gui/gui_<tab>.cpp` with its own state and `<tab>_poll/_stop/_tab` functions (see `gui.hpp`). Saves `plc_enet_tool.ini` next to the exe.
- Intermediates go to `obj\<cli|gui>\<release|debug>\`.
- Shared library `.cpp` files go in `LIB_SOURCES` and their libraries in `LIB_LIBS` in `build.bat`. Front-end-only files go in the matching `call :build` line.
- Keep the build warning-free at /W4.
- After cloning: `git submodule update --init`

## Coding style

- C++ written in simple C, Petzold style (Programming Windows): plain Win32, `WinMain`, structs and free functions.
- Simplicity above everything. Straightforward, readable, C-like code.
- Avoid classes with inheritance, templates, exceptions, RAII wrappers, the STL where a plain array or struct works, smart pointers, lambdas, and clever abstractions.
- Fixed-size buffers and static/global state are fine when they keep things simple.
- Talk to Win32 / Winsock directly. The only third-party library is Dear ImGui (GUI, Win32 + DX11 backends).
- Only add a dependency if it's truly unavoidable, and put it in `third-party/`. As few third parties as possible: write small things ourselves.
- Saved settings use a simple INI format with our own parser/writer (`src/lib/ini.cpp`, docs/enet-tool-design.md section 6.9). No INI library.

## Protocol notes

- This tool lives in the `plc-toolbox` repo. Its design and tasks are `docs/enet-tool-design.md` and
  `docs/enet-tool-tasks.md` at the repo root.
- Reference material (specs, RFCs, device manuals) is in the root `docs/downloaded/`, fetched by
  `docs/download.ps1` and git-ignored. Check `docs/downloaded.md` before guessing at packet formats.
- "Disable BOOTP/DHCP" is a CIP Set_Attribute_Single to the TCP/IP Interface Object (class 0xF5, instance 1,
  attribute 3 Configuration Control = 0), sent as an unconnected explicit message. It is not a BOOTP packet.
- `docs/downloaded/wireshark/` is GPL: read it, never copy code from it. OpENer (`docs/downloaded/opener/`) is BSD-style.
