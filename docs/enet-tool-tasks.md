# PLC Enet Tool - Tasks

Windows only. One major feature at a time. Finish and verify a milestone before starting the next.
Design details are in `enet-tool-design.md`.

Legend: `[ ]` todo, `[~]` in progress, `[x]` done

File paths in finished milestones are as they were at the time; the code has since moved into
`src/lib`, `src/cli`, `src/gui` and `src/fake-device` (see README, Repository layout).

## Status

All milestones are built (v1 M0–M4, v2 G0–G6, the trace file and T1). What's still open:

- [ ] **Real hardware:** discovery (including a device on another subnet), `tcpip` / `disable-bootp`, BOOTP/DHCP
      assignment through Windows Firewall, no requests after Disable and a power cycle. AENT (DHCP), EN2T and 843 (BOOTP).
- [ ] **Npcap installed:** `arp-listen` / `arp-scan` live, the GUI ARP tab.
- [ ] **Backlog:** alias-IP subnet sweep, optional MAC lookup (see below).

## From the code review (2026-12-24)

Found by reading, not reproduced. The open ones were read again on 2027-01-01 and are real.

High:

- [x] Automatic "disable DHCP" goes to the assigned IP without checking the device's MAC, so a
      duplicate IP would change the wrong device (`commission.cpp`, `cip.cpp`). Checks the MAC first now;
      a device that won't give its MAC is still changed.
- [ ] Before a release: compare the MAC of `tcpip --ip` with the BOOTP MAC on a real 1734-AENTR, 1756-EN2TR and
      843ES. If a two-port device reports a port's MAC, the new check wrongly refuses the automatic disable
      (it fails safe: nothing is written).
- [ ] CIP connections are not bound to the chosen network adapter (`net.cpp`, `cip.cpp`).
- [ ] Disable goes ahead when the device's IP settings can't be read (`cip.cpp`, step 1).
- [ ] Dragging the window stalls the network code, then ARP requests go out in a burst
      (`gui.cpp`, `arp.cpp`).

Medium:

- [x] One failed send stops the BOOTP server (`bootp.cpp`).
- [x] Impossible subnet masks and IPs are accepted (`cli.cpp`, `gui_bootp.cpp`).
- [x] `enetprobe` overruns a buffer on a PC with very many adapters (`enetprobe.cpp`).
- [ ] ARP probe mode can look like an address conflict to other devices (`arp.cpp`).

Low:

- [ ] Full tables drop entries silently.
- [x] Long adapter names can lose their terminator (`net.cpp`); a failed `net_init()` is ignored
      (`gui.cpp`).
- [ ] dev-standards: C++17, no `/WX`, `g_` globals, static locals, long functions, redraws while
      idle.

---

## v1: Library + CLI

### M0: Build restructure (done)
- [x] Rename `src/platform_windows.cpp` → `src/gui.cpp` (stub stays as-is)
- [x] Add `src/cli.cpp` with a `main()` that prints usage
- [x] `build.bat`: build cli + gui by default; `build.bat cli` / `build.bat gui` for one target
- [x] `build.bat`: CONSOLE subsystem for cli, WINDOWS for gui; separate obj dirs per target
- [x] Exes: `plc_enet_tool_cli.exe`, `plc_enet_tool_cli_debug.exe`, `plc_enet_tool.exe`, `plc_enet_tool_debug.exe`
- [x] Update `CLAUDE.md` (exe names)
- [x] Verify: clean build, /W4 warning-free, all four exes run

### M1: Discovery (ListIdentity) (done except the field check)
Net layer (`net.hpp`, `net.cpp`)
- [x] `net_init` / `net_shutdown` (WSAStartup)
- [x] `net_list_adapters` (GetAdaptersAddresses: up, IPv4, name, description, ip/mask/gateway, MAC)
- [x] UDP: open (bind to NIC ip, SO_BROADCAST, non-blocking), send, recv, close
- [x] `net_time_ms`, `net_sleep_ms`, `net_last_error`

Byte helpers (`bytes.hpp`) + EtherNet/IP (`enip.hpp`, `enip.cpp`)
- [x] Byte helpers (read/write u8/u16/u32, LE and BE)
- [x] `enip_build_list_identity` (24-byte header, max delay in sender context)
- [x] `enip_parse_list_identity` (header check, CPF item 0x0C, all identity fields, bounds-checked)
- [x] Discovery `start / poll / stop`, de-dupe by (source IP, serial)
- [x] Vendor + device type name tables (small, hand-written)

CLI
- [x] `adapters` command
- [x] `discover --nic <index|ip> [--target <ip>] [--delay] [--timeout] [--hex]` (`--target` = unicast ListIdentity)
- [x] `selftest` command: parse built-in sample replies, check fields
- [x] `help`, exit codes 0/1/2

Verify
- [x] Broadcast leaves the chosen NIC: verified with per-adapter counters (20 discovers on Wi-Fi = +20 sent broadcasts, other adapters +0)
- [x] `selftest` passes (38 checks)
- [x] Run against the home network: 0 devices (none exist), no errors
- [x] Local fake responder (throwaway Python script instead of OpENer): broadcast, unicast, de-dupe, invalid packets, `--hex`, IP mismatch note, delay in sender context all verified
- [ ] Field check later: device on a *different subnet* on the same wire (see enet-tool-design.md section 8)

### M1b: ARP discovery (optional, needs Npcap) - `raw.hpp`, `raw.cpp`, `arp.hpp`, `arp.cpp`
- [x] `raw`: load `System32\Npcap\wpcap.dll` at runtime, declare the pcap functions ourselves (no SDK in the build)
- [x] `raw`: open adapter by GUID with a BPF filter, non-blocking recv, send, close
- [x] `net`: adapter GUID in `NetAdapter` (Npcap device name)
- [x] `arp`: build request (padded to 60), parse (with optional VLAN tag), classify request/reply/probe/announce
- [x] `arp`: listener (records (IP, MAC) pairs, skips our own frames) and scan (1000/s, replies to us only)
- [x] `arp`: Rockwell MAC prefixes from the IEEE registry
- [x] CLI: `arp-listen --nic [--timeout]`, `arp-scan --nic --range [--probe] [--wait]`, Npcap status in `adapters`
- [x] CLI: "(other subnet)" marker, IP conflict note
- [x] `selftest`: ARP frame bytes, parse, kinds, VLAN, rejects, vendor lookup, range parsing (63 checks total)
- [x] Without Npcap: clear error, exit 2; everything else unaffected

Verify (after Npcap is installed)
- [ ] `adapters` shows the Npcap version
- [ ] `arp-listen --nic 1` on Wi-Fi shows home devices (router, phones) as they ARP
- [ ] `arp-scan --nic 1 --range 192.168.0.0/24` finds the router and other home devices
- [ ] `arp-scan --probe` gets replies too
- [ ] Field check: power-cycle an AENT/EN2T/843 on another subnet during `arp-listen`; it shows up

### M2: CIP explicit messaging - `cip.hpp`, `cip.cpp` (done except the real-device check)
- [x] Net: TCP connect with timeout, send, recv exact with timeout (made non-blocking in G1)
- [x] `enip`: encapsulation header write/read, status text
- [x] RegisterSession / UnRegisterSession
- [x] SendRRData with an Unconnected Message (null address + unconnected data items), 8/16-bit path segments
- [x] Get_Attribute_Single / Set_Attribute_Single, reply parsing, CIP status text
- [x] CLI: `tcpip --ip` (config method, IP/mask/gateway/DNS/domain, host name, MAC, status, capability, notes)
- [x] CLI: `disable-bootp --ip` (skip if static, refuse with no IP, set, read back, hints on refusal)
- [x] `selftest`: RegisterSession/request bytes, replies, errors, truncation, attribute data (82 checks total)
- [x] `tools/fake_device.py`: ListIdentity + CIP TCP/IP object, `--config`, `--protected`, `--duplicates`
- [x] Design: enet-tool-design.md section 3c

Verify
- [x] Against the fake device: tcpip → disable-bootp → tcpip shows static → disable-bootp again says nothing to do
- [x] Protected device refusal, closed port, unreachable IP (timeout), usage errors
- [ ] Real device: `tcpip` and `disable-bootp` on an AENT / EN2T / 843, then power-cycle and confirm

### M3: BOOTP/DHCP server - `bootp.hpp`, `bootp.cpp` (done except the real-device checks)
- [x] Design: enet-tool-design.md section 4 (port 67 binding needs no admin; broadcast replies; firewall note)
- [x] Safety: only answer MACs given with `--assign`; everything else is logged and ignored
- [x] BOOTP/DHCP packet build/parse (options 1, 3, 12, 50, 51, 53, 54, 60), replies padded to 300
- [x] Plain BOOTP → BOOTREPLY; DHCP DISCOVER → OFFER, REQUEST → ACK / NAK / other server, DECLINE logged; infinite lease
- [x] CLI: `bootp-server --nic [--assign mac=ip]... [--mask] [--gateway] [--disable] [--timeout]`, live log, summary
- [x] CLI: `--disable` runs Disable BOOTP/DHCP after assigning, retries 30 s while the device boots
- [x] CLI: `disable-bootp` logic shared with the server (`disable_bootp()` in cli.cpp; moved to `commission.cpp` / CIP jobs in G1)
- [x] `selftest`: requests, replies (OFFER/ACK/NAK/BOOTREPLY), parsing edge cases, MAC text (106 checks total)
- [x] `tools/fake_device.py --request bootp|dhcp --server <ip>`: out-of-box device that asks for an address
- [x] Test target decided: the fake device (real hardware later)

Verify
- [x] Fake device, DHCP: DISCOVER → OFFER → REQUEST → ACK, device configured, server exits
- [x] Fake device, plain BOOTP with gateway
- [x] Unlisted MAC: logged, never answered (fake device kept asking)
- [x] `--disable`: assigned, then disabled over CIP, `tcpip` shows static
- [x] `--disable` with an unreachable address: retries, gives up after 30 s, exit 2
- [x] Argument errors, log-only mode
- [ ] Real device: AENT (DHCP) and EN2T/843 (BOOTP) get their address; Windows Firewall lets requests in
- [ ] Real device: after `--disable` and a power cycle, no more requests

### M4: BOOTP probe (fake client) - `bootp.hpp`, `bootp.cpp` (done)
- [x] Port 68: binding the NIC IP:68 works without admin next to the Windows DHCP Client; source is the NIC IP, ciaddr 0
- [x] `bootp`: probe start/poll/stop; BOOTREQUEST and/or DHCPDISCOVER, resend at 2 s, never a DHCPREQUEST
- [x] CLI: `bootp-probe --nic [--type bootp|dhcp|both] [--mac] [--timeout]`; made-up locally administered MAC by default
- [x] Report each server's offer (IP, mask, gateway, lease), mark this PC's own server, count only other servers

Verify
- [x] Home network: the router answered DHCPDISCOVER (0.3 s), ignored plain BOOTP
- [x] With `bootp-server` running for the probe's MAC: both its replies seen and marked "this PC", plus the router's
- [x] Usage errors

---

## Troubleshooting trace (done)
- [x] `src/lib/trace.cpp`: `<exe>.log` next to the exe, overwritten each run, flushed per line, 50 MB cap
- [x] Library traced: net (adapters, sockets, every packet in hex, errors), raw, enip, cip, bootp, commission, arp
- [x] CLI: arguments, everything printed (via `out()`), exit code; GUI: startup, settings, every Log-tab line, shutdown
- [x] Checked: `tcpip` against the fake device and a GUI Discover run produce complete traces; selftest unaffected

## Tools

### T1: Replace `tools/fake_device.py` with a C++ fake device (done)
Same behavior as the Python script, same coding rules as the rest of the project (simple C-style C++, no third parties), no Python.
- [x] `src/fake-device/fake_device.cpp` → `plc_enet_fake_device.exe` (+ `_debug`); `build.bat fake` target, built by default too
- [x] Reuses `src/lib`; added device-side helpers: `enip_build_list_identity_reply`, `cip_parse_request`, `cip_build_reply`, `net_tcp_listen` / `net_tcp_accept`, vendor class option in `bootp_build_request`
- [x] UDP 44818: ListIdentity with the random reply delay from the sender context; `--duplicates N`
- [x] TCP 44818: RegisterSession / UnRegisterSession / SendRRData; Get on 0xF5 attributes 1-6 and 0xF6 attribute 3; Set on 0xF5 attribute 3; the same CIP errors as the script
- [x] `--protected`: refuses the Set with 0x10
- [x] `--request bootp|dhcp --server <ip>`: out-of-box client (DISCOVER → REQUEST → ACK, BOOTREPLY, NAK starts over)
- [x] Same options and log lines as the script; also writes `plc_enet_fake_device.log` (trace)
- [x] Settings kept in memory while running
- [x] `selftest`: 8 device-side round-trip checks (129 total)
- [x] Reran against the new exe: discover (with duplicates), tcpip, disable-bootp (twice), protected, second copy (port in use), bootp-server DHCP + --disable, plain BOOTP + gateway, unlisted MAC, 30 s give-up, GUI Discover → Device and BOOTP assign → Disabled
- [x] Deleted `tools/fake_device.py`; README, DESIGN, CLAUDE.md updated

---

## Build output folders (done)
- [x] `bin\<cli|gui|fake>\<release|debug>\`, mirroring `obj\`; logs and the GUI's ini sit next to each exe

## Backlog (undecided)
- [ ] Alias-IP subnet sweep for devices on another subnet that don't answer the broadcast (needs admin; enet-tool-design.md section 8)
- [ ] Optional MAC lookup (ARP for same-subnet devices, or CIP Ethernet Link object 0xF6 attr 3)
- [x] Fix `README.md` to match the fact-check (enet-tool-design.md section 8)

---

## v2: GUI (design: enet-tool-design.md section 6)
- [x] Design proposal written (section 6); open decisions listed in 6.8
- [x] Main decisions made (6.8): tabs per feature, remember adapter + mask/gateway + disable checkbox, Assign IP starts blank

### G0: Shell - `gui.cpp` (done)
- [x] Window, D3D11, ImGui (Win32 + DX11 backends), DPI awareness, Segoe UI font
- [x] `build.bat`: imgui sources and include paths for the gui target, `d3d11.lib` (gdi32, dwmapi, d3dcompiler come from the backends' pragmas)
- [x] Adapter bar (picker, refresh, Npcap status), status bar, tabs, Log tab (copy all, clear)
- [x] `ini.hpp/.cpp`: own INI parser/writer (section 6.9), 15 selftest checks
- [x] `plc_enet_tool.ini` next to the exe: last adapter, mask/gateway, disable checkbox (never assignments); temp file + MoveFileEx

### G1: Library prep (section 6.5) (done)
- [x] Non-blocking TCP in `net` (connect start/poll, send, recv); blocking versions removed
- [x] `CipJob` start/poll: read TCP/IP settings, disable BOOTP/DHCP; `cip_job_summary` wording shared by CLI and GUI
- [x] `commission.hpp/.cpp`: assign → disable with retries, per-assignment states
- [x] `bootp_server_add` / `bootp_server_remove`
- [x] MAC text, scan range and action text moved from `cli.cpp` into the library (`net`, `arp`, `bootp`)
- [x] CLI switched to the shared code; every CIP and server scenario rerun against the fake device (same results)

### G2: Discover + Device tabs (done)
- [x] Discover: delay, optional unicast target (Enter runs it), results table, IP-mismatch marker
- [x] Device: read settings, Disable BOOTP/DHCP with confirmation, notes as colored banners, re-read after a disable

### G3: BOOTP/DHCP tab (done)
- [x] Start/stop, mask/gateway, "disable after assigning"; live request log
- [x] Click a request (or Add...) → Assign popup: MAC filled, IP blank, off-subnet warning, own-IP refused
- [x] Assignments table with states and attempt count, Remove; firewall hint after 30 s without requests

### G4: ARP + Probe tabs (done)
- [x] ARP: listen toggle, range scan (+ probe), combined table (first seen, subnet, conflict), Npcap-missing explanation
- [x] Probe: type, MAC (empty = made up), results table, "this PC" marker, summary

### G5: Polish (done)
- [x] Right-click on rows: read settings, disable, unicast discover, probe as this MAC, copy IP/MAC
- [x] Confirmation before Disable in the Device tab; features stop when the adapter changes
- [x] Features keep polling while the window is minimized

Verify (GUI, driven with scripted clicks and screenshots)
- [x] Discover finds the fake device; right-click → Read settings jumps to Device and reads it
- [x] Device: Disable with confirmation → static, table re-reads
- [x] BOOTP/DHCP: requests logged as ignored → click → assign → Offered → Disabled (static)
- [x] Probe: home router's offer shown, summary correct
- [x] Settings saved on close and restored on start (adapter preselected)
- [ ] ARP tab live (needs Npcap)
- [ ] Real hardware

### G6: Split and organize (done)
- [x] `gui.cpp` (1772 lines) split into `gui.cpp` + one file per tab + `gui.hpp`
- [x] `src/lib/`, `src/cli/`, `src/gui/` folders; `build.bat` uses `/I src\lib`
- [x] Rebuilt warning-free; selftest; GUI rechecked (Discover → right-click → Device, BOOTP assign → Disabled)

### Hardware pass with `enetprobe`
- [x] `test/enetprobe/`: a read-only probe built on `src/lib` (net, enip, cip, trace only).
  Broadcast and subnet-broadcast ListIdentity, ListIdentity straight to each ini target over UDP
  and TCP, and the TCP/IP settings read, then a table of which ways reached each device. One log
  with `ipconfig /all`, the firewall state, and every packet. Smoke-tested against the fake device.
  The fake device answers ListIdentity over UDP only; over TCP it returns status 0x0001.
- [ ] Run it on a real network (with `abprobe`, task 10d) and go through the log
