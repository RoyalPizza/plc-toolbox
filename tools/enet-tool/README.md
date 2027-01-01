# PLC Enet Tool

A Windows field utility for finding and commissioning Allen-Bradley EtherNet/IP devices: the 843E/843ES encoders, 1734-AENT/AENTR POINT I/O adapters and 1756-EN2T/EN2TR ControlLogix modules, plus any other EtherNet/IP device.

It's for the jobs RSLinx and the Rockwell BOOTP-DHCP tool make awkward:
- a device whose IP you don't know,
- a device on the wrong subnet,
- a device that shows nothing in BOOTP because it already has an address,
- a device that forgets its address at every power cycle because BOOTP/DHCP was never switched off.

It comes as a GUI (`plc_enet_tool.exe`) and a command-line tool (`plc_enet_tool_cli.exe`) built on the same library. Windows 10/11, x64.

> **Status:** everything is built and tested against a simulated device and a home network. It hasn't been tested on real Allen-Bradley hardware yet, and ARP discovery hasn't been run live.

## What it does

| Feature | What it's for |
|---|---|
| **Discover** | Broadcasts an EtherNet/IP ListIdentity request. Every device that hears it answers with its IP, product name, type, firmware revision and serial number. |
| **ARP listen / scan** | Finds any device with an IP, on any subnet, from its ARP traffic: power-cycle it while listening, or scan a range. Needs [Npcap](https://npcap.com). |
| **BOOTP/DHCP server** | Gives a requesting device an address, then switches it to static so it keeps the address. It only answers the MACs you assign. |
| **Device settings** | Reads a device's TCP/IP settings over CIP (static/BOOTP/DHCP, IP, mask, gateway, host name, MAC) and switches BOOTP/DHCP off. |
| **BOOTP probe** | Asks for an address like a device would, to prove no other server on the wire will answer your device first. |

Everything runs on one network adapter you choose, which should be the wired one cabled to the device.

## Getting started

**Requirements:**
- Visual Studio 2022 or later with the "Desktop development with C++" workload (MSVC), and Git.
- Optional: [Npcap](https://npcap.com) for ARP discovery. When installing it, leave "Restrict Npcap driver's access to Administrators only" unchecked. Wireshark installs Npcap too.

**Build:**
```
git clone --recursive <repo url>
cd plc-toolbox\tools\enet-tool
build.bat
```
- `build.bat` finds MSVC by itself and calls it directly; there's no other build system.
- It builds release and `_debug` versions of the GUI, the CLI and the fake device into `bin\<gui|cli|fake>\<release|debug>\`.
- `build.bat cli`, `build.bat gui` or `build.bat fake` builds one.
- If you cloned without `--recursive`, run `git submodule update --init` first (Dear ImGui is a submodule).

**Run:**
- **GUI:** `bin\gui\release\plc_enet_tool.exe`
- **CLI:** `bin\cli\release\plc_enet_tool_cli.exe help`

No admin rights are needed, including for the BOOTP/DHCP ports. See [Windows Firewall](#windows-firewall) the first time you run the BOOTP/DHCP server.

## Commissioning a new device

The typical job: a device fresh out of the box, set to BOOTP/DHCP (switches on 999), that needs a fixed address.

1. **Cable the laptop straight to the device.** Some managed switches block BOOTP.
2. **Check nothing else will answer it** (optional): `bootp-probe --nic 1`. In the GUI, use the Probe tab.
3. **Start the server before powering the device:**
   ```
   plc_enet_tool_cli bootp-server --nic 1
   ```
   Power the device on. Its MAC appears in the request log.
4. **Assign it an address and switch BOOTP/DHCP off:**
   ```
   plc_enet_tool_cli bootp-server --nic 1 --assign 00-00-BC-12-34-56=192.168.1.50 --disable
   ```
   In the GUI: BOOTP/DHCP tab → Start server → click the request → type the IP → Assign.

   The device takes the address. The tool then switches it to static over CIP, retrying for up to 30 s while the device finishes starting up.
5. **Power-cycle the device and confirm:** `tcpip --ip 192.168.1.50` should say "static", and no more requests should appear.

**An assignment isn't done until Disable BOOTP/DHCP succeeds and a power cycle produces no more requests.** Without Disable, the device drops its IP at the next power cycle and asks again.

## Finding a device you can't see

1. **`discover --nic 1`:** finds every EtherNet/IP device on the cable. Many answer even from another subnet, but that isn't guaranteed: the reply goes straight to the laptop's IP, and it depends on the device's network stack.
2. **`arp-listen --nic 1`,** then power-cycle the device. It announces its IP and MAC at power-up, whatever the subnet (needs Npcap). `arp-scan --nic 1 --range 192.168.1.0/24` asks a whole range instead.
3. **Put it back into BOOTP/DHCP mode** (switches or thumbwheels on 999) and use the BOOTP/DHCP server.
4. **Once you know its IP,** give the laptop a second IP address in that subnet if it isn't reachable, then use `discover --target <ip>` or `tcpip --ip <ip>`.

## Command-line reference

`plc_enet_tool_cli help` lists every option. Pick the adapter with `--nic <index or IP>` (see `adapters`).

| Command | Does |
|---|---|
| `adapters` | Lists network adapters and shows whether Npcap is installed |
| `discover --nic 1 [--target <ip>] [--delay <ms>] [--hex]` | ListIdentity broadcast, or ask one device with `--target` |
| `arp-listen --nic 1 [--timeout <ms>]` | Shows devices as they ARP, on any subnet (Npcap) |
| `arp-scan --nic 1 --range <range> [--probe]` | Asks every address in a range: `10.0.0.0/24`, `10.0.0.5-10.0.0.40` or one IP (Npcap) |
| `tcpip --ip <ip>` | Reads a device's TCP/IP settings |
| `disable-bootp --ip <ip>` | Switches BOOTP/DHCP off, keeping the current IP, and reads it back |
| `bootp-server --nic 1 [--assign <mac>=<ip>]... [--mask] [--gateway] [--disable]` | BOOTP/DHCP server; without `--assign` it only logs who is asking |
| `bootp-probe --nic 1 [--type bootp\|dhcp\|both] [--mac <mac>]` | Lists every BOOTP/DHCP server that answers. It never takes an address |
| `selftest` | Checks packet building and parsing without a network |

Exit codes: 0 = done, 1 = usage error, 2 = runtime error or unfinished assignment.

## GUI

Pick the adapter at the top, then use the tabs:
- **Discover**
- **BOOTP/DHCP:** click a request to assign it an address; each assignment shows its progress through to "Disabled (static)".
- **Device:** read settings, Disable BOOTP/DHCP.
- **ARP**
- **Probe**
- **Log**

Right-click any row for related actions: read its settings, disable BOOTP/DHCP, discover that IP, probe as that MAC, copy.

The last adapter and the server's mask, gateway and "disable after assigning" setting are remembered in `plc_enet_tool.ini` next to the exe. Assignments never are.

## Device notes

These are checked against the Rockwell manuals listed in [docs/downloaded.md](../../docs/downloaded.md). Details and sources are in [docs/enet-tool-design.md](../../docs/enet-tool-design.md) section 8.

**All three:**
- **Disable BOOTP/DHCP** is a CIP write to the device (TCP/IP Interface Object, attribute 3), not a BOOTP packet. It needs the device to be reachable at its new IP.
- **Discovery uses port 44818.** Port 2222 is EtherNet/IP I/O traffic, not discovery.
- **ListIdentity replies don't include the MAC.** `tcpip` and ARP do.

### 843E / 843ES absolute encoder
- **Manuals:** 843-UM001 covers both models (there is no 843ES-UM001). Install: 843-IN001.
- **Rotary switches:**
  - **999:** factory setting, BOOTP/DHCP.
  - **001–254:** 192.168.1.xxx, gateway 192.168.1.1.
  - **888:** factory reset.
  - **900 / 000:** Explicit Protected mode on / off.
- **With I/O connections active** (Implicit Protected mode), it refuses IP and DHCP changes. The tool reports this as "device state conflict".

### 1734-AENT / AENTR POINT I/O adapter
- **Manuals:** 1734-UM011 (AENT) and 1734-UM014 (AENTR). Install: 1734-IN590 and 1734-IN040.
- **It's a DHCP client** (factory default DHCP enabled). The server speaks DHCP and hands out an infinite lease, so it never renews into a different address.
- **Thumbwheels:**
  - **001–254:** force 192.168.1.xxx. 150 doesn't "lock" anything; it forces 192.168.1.150.
  - **888:** factory reset.
  - **Anything else:** DHCP if enabled, otherwise the stored address.
- **The common trap:** assigning an address, leaving the wheels on 999 and not sending Disable. The address is lost at the next power cycle.
- **After 888:** power-cycle, set the final value, then power-cycle again. On the AENTR the Ethernet ports stay disabled until you do.

### 1756-EN2T / EN2TR ControlLogix module
- **Manuals:** 1756-IN050 (install), ENET-UM006 (configuration).
- **Rotary switches,** read only at power-up:
  - **999:** factory setting, BOOTP.
  - **001–254:** 192.168.1.xxx.
  - **888:** factory reset.
- **If Disable fails,** use RSLinx → Module Configuration → Port Configuration. The USB port with RSLinx is another way to set the first IP.

## Windows Firewall

Requests from a device reach the BOOTP/DHCP server as inbound UDP 67, which Windows Firewall may block. The GUI and CLI each ask once. If the request log stays empty while a device is clearly asking, add a rule from an admin terminal:
```
netsh advfirewall firewall add rule name="PLC Enet Tool BOOTP" dir=in action=allow protocol=UDP localport=67 program="C:\path\to\plc_enet_tool_cli.exe"
```
Use the same rule with `plc_enet_tool.exe` for the GUI.

## Troubleshooting logs

Every run writes a detailed trace next to its exe, overwritten each time:
- `bin\gui\release\plc_enet_tool.log` for the GUI,
- `bin\cli\release\plc_enet_tool_cli.log` for the CLI,
- `bin\fake\release\plc_enet_fake_device.log` for the fake device,
- one each for the `_debug` builds.

It has every packet in hex, every decision and every Windows error code. Send it along when reporting a problem.

## Testing without hardware

`bin\fake\release\plc_enet_fake_device.exe` pretends to be an Allen-Bradley device. Run it in one terminal, then point the tool at it:
```
plc_enet_fake_device
plc_enet_tool_cli discover --nic loopback
plc_enet_tool_cli tcpip --ip 127.0.0.1
```
To test the BOOTP/DHCP server, make it act like a device fresh out of the box:
```
plc_enet_fake_device --request dhcp --server 127.0.0.1
plc_enet_tool_cli bootp-server --nic loopback --assign 00-00-BC-12-34-56=127.0.0.2 --disable
```
`--nic loopback` keeps everything on this PC: nothing is sent to a real network. With `--listen 127.0.0.2`, `--listen 127.0.0.3`
and so on, several fakes run side by side. It answers on 127.0.0.1 unless told otherwise; `--listen 0.0.0.0` puts it on
the real network, where other people's tools will find it too. ARP can't be tried this way: it needs Npcap and a real adapter.

`plc_enet_fake_device help` lists its other options: starting method, protected mode, duplicate replies, refusing an address, and so on.

## Repository layout

| Path | Contents |
|---|---|
| `src/lib/` | Shared library: network layer, EtherNet/IP, CIP, BOOTP/DHCP, ARP, commissioning, INI, trace |
| `src/cli/` | Command-line tool |
| `src/gui/` | GUI (Dear ImGui, Win32 + Direct3D 11), one file per tab |
| `src/fake-device/` | Fake EtherNet/IP device for testing |
| `third-party/imgui/` | [Dear ImGui](https://github.com/ocornut/imgui) (git submodule) |
| `build.bat` | The build; output in `bin\` (git-ignored) |

**More documentation** (in the repo's root `docs/`; RFCs, ODVA publications and Rockwell
manuals are fetched by `docs\download.ps1` and listed in
[docs/downloaded.md](../../docs/downloaded.md)):
- [docs/enet-tool-design.md](../../docs/enet-tool-design.md): how everything works, down to the byte layouts.
- [docs/enet-tool-tasks.md](../../docs/enet-tool-tasks.md): milestones and what's still open.
- [CLAUDE.md](CLAUDE.md): coding rules.

## Third-party

- **Dear ImGui** (MIT license) is the only library compiled in.
- **Npcap** is optional and loaded at runtime if installed. It isn't bundled; install it from [npcap.com](https://npcap.com) under its own license.
