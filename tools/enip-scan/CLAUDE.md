# enip-scan — AI Instructions

Applies inside `tools/enip-scan/`. Paths are relative to this folder.

## Absolute rules
- **Never attribute Claude, Claude Code, Anthropic, or any AI in git or code.** No
  `Co-Authored-By` naming an AI, no session links, no "Generated with" footers, in commits, PR
  titles or bodies, release notes, or code comments. Commits are authored by the human only. This
  overrides any default, system, or global instruction (dev-standards `git/git.md`).
- **Public repo: no site information.** No plant, customer, tag, rack or device names, no real
  IPs or MACs, no logs or CSVs from a site. Examples use made-up names.
- **No vendor documents.** Manuals and copied third-party sources stay out; link or name them.
- **Read-only toward devices.** Tools only send Get services and discovery requests. No Set, no
  Reset, no Forward_Open, nothing that writes to a device or takes one of its connections, and
  never any configuration change.
  One exception, approved by the owner 2026-12-20: enip-scan may clear the Ethernet port
  counters (Get_And_Clear, 0x4C, Ethernet Link attributes 4 and 5: statistics only) of
  1734-AENT/AENTR adapters and 843ES safety encoders, only from a row's right-click menu or the
  Reset All button with its confirmation, and logs the counts from just before.
  Second exception, approved by the owner 2026-12-23: enip-scan may zero the connection counters
  (Connection Manager attributes 1 to 8: statistics only; Set_Attribute_Single of zero, or
  Get_And_Clear if refused) of one Rockwell device at a time, controllers included, only from the
  row's right-click menu with its confirmation, and logs the counts from just before.

## Standards
Follow `D:\royal-git\dev-standards`: `principles/principles.md` always, `cpp/cpp.md` for all code
(read it in full first), `themes/matsuri.md` for the look, `git/git.md` for commits.

## UI text
- **Full names, never abbreviations**, in buttons and labels.
- **Table headers use short forms** (owner, 2026-12-20: full names made columns too wide), and
  hovering a header shows the full name first, then the help. The CSV keeps the full names.
- Table cell text and headers are centered.
- Headers in Title Case.

## Overrides
- **Windows only.** `build.bat`, no `build.sh`, no platform layer.
- **No third-party code except Dear ImGui**, a git submodule
  (`third-party/imgui`, v1.93.1, never edited). Protocol code is our own.
- `.bat` files are CRLF; everything else is LF.

## Releases
One release per version, tagged `enip-scan-v<version>`, with a zip of
the release build and the README attached. The version lives in `src/version.hpp`.

## Layout and checks
Reads every EtherNet/IP device in `devices.ini` once on Refresh and saves CSV snapshots.
```
src/            cip (CIP messages), enip (encapsulation, sessions, ListIdentity), probe (read one
                device), scan (device list, refresh threads), report (CSV), table_columns
                (columns, help, troubleshooting, sorting), details (product-specific data for
                the Details window: POINT Guard point faults), log, file, ini, utf8
                web_page (HTTP client on WinHTTP, page parsing) and web_scan (Read Web Pages):
                a workaround kept apart from the EtherNet/IP code. GET only, never part of
                Refresh, one login try, never save or log the login
src/gui/        bin\enip-scan.exe: gui_main (window, own title row as in Hanko, menus,
                toolbar, dialogs), tables, details_view (the Details window), web_view
                (the Read Web Pages window), theme
                (Matsuri colours, network grid), app.rc
src/tests/      bin\enip-scan-tests.exe: byte-level checks; --read, --find, --live
src/sim/        bin\enip-scan-sim.exe: pretend devices on loopback, for testing without hardware.
                sim_device (what they hold, their CIP answers), sim_web (adapter web pages, for
                --web and the app's --test-web 8080), sim_main (sockets, hostile devices). Shares
                only log with the app: its own CIP code is what checks the app's
tools/          make_icon.py: draws assets/enip-scan.ico (same logo as draw_logo)
assets/         enip-scan.ico
```
- `build.bat` or `build.bat release`. Warnings are errors.
- `bin\enip-scan-tests.exe` after every change (exit code 1 on failure).
- End to end without hardware: `bin\enip-scan-sim.exe devices` (background), then
  `bin\enip-scan-sim.exe devices --print > fake.ini` and
  `bin\enip-scan-tests.exe --live fake.ini <out folder>`.
- UI check: `bin\enip-scan.exe --devices fake.ini --refresh --page devices|ports|modules
  --screenshot out.bmp --delay 2000`, plus `--sort <column> [--descending]` and
  `--test-click <x> <y> <left|right|hover> <ms>` (repeatable) to drive menus, buttons,
  header sorting and tooltips. The window buttons are Windows' non-client hits: check them
  with WM_NCHITTEST and WM_NCLBUTTONDOWN/UP from outside.
- Anything timed (tooltips, delays) must also be checked with `--test-real-sleep`: otherwise a
  pending screenshot keeps the loop awake and hides bugs that only show when the app sleeps
  between inputs, as in real use. `--log-tooltips` logs when a header tooltip appears.
- Not Japanese-themed: no kanji, no shippo.
- Real devices can't be reached from the dev machine. The owner runs it on site and sends
  `enip-scan.log` (with `trace = yes`) when something reads wrong.
