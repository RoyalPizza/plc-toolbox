# PLC Enet Tool - Design

Status: v1 (library + CLI) and v2 (GUI) are built and tested against the fake device and a home network. Not yet tested on real hardware or with Npcap. Tasks and progress live in `TASKS.md`.

## 1. Goal

Find and commission Allen-Bradley EtherNet/IP devices on a wire when you don't know their IP address,
or when their address is on a different subnet from the laptop.

Platform: Windows only (Windows 10/11, x64).

| Version | Scope |
|---|---|
| v1 | Shared library + CLI. All three features: discovery, BOOTP/DHCP server with Disable BOOTP/DHCP, BOOTP probe. Built one feature at a time. |
| v2 | Dear ImGui GUI on top of the same library (section 6). |

The project started from a product brief (the first README) written from assumptions. Section 8 records what the reference docs actually say; the current README reflects those findings.

## 2. Architecture

```
cli.cpp  main()     ─┐
gui.cpp  WinMain()  ─┤   (v2)
                     ▼
        enip.hpp/.cpp    EtherNet/IP encapsulation, ListIdentity, discovery    (M1)
        arp.hpp/.cpp     ARP listener and scan                                 (M1b, needs Npcap)
        cip.hpp/.cpp     CIP explicit messaging, Disable BOOTP/DHCP            (M2, uses enip)
        bootp.hpp/.cpp   BOOTP/DHCP packets, server, probe                     (M3, M4)
        commission.hpp/.cpp  server + Disable BOOTP/DHCP after each assignment (G1, uses bootp + cip)
        ini.hpp/.cpp     simple INI text for saved settings                    (G0)
        trace.hpp/.cpp   trace file for troubleshooting (section 9b)
                     ▼
        bytes.hpp        Inline byte read/write helpers (LE/BE)
        net.hpp/.cpp     Thin OS layer: adapters, UDP/TCP sockets, time, sleep.
                         Winsock + IP Helper.
        raw.hpp/.cpp     Raw Ethernet frames through Npcap, loaded at runtime (optional).
```

- **The library** is one file pair per protocol plus `bytes`, `net` and `raw`. Both front ends link the same files.
- **Dependencies only point down.** `cip` uses `enip` (for the encapsulation header), `arp` uses `raw`, all protocols use `bytes` and `net`, and the protocols otherwise don't know about each other.
- **Names are prefixed with their file:** `enip_*` / `Enip*`, `arp_*` / `Arp*`, `cip_*` / `Cip*`, `bootp_*` / `Bootp*`, `net_*` / `Net*`, `raw_*` / `Raw*`.
- **Protocol files never include `<windows.h>`.** All Windows calls live in `net.cpp` and `raw.cpp`. This keeps the protocol code pure and testable by `selftest` without a network.
- **The library never prints.** It returns data plus an error string, and the CLI or GUI decides how to show it.
- **No threads.** Every long-running feature is a struct with `start / poll / stop`:
  - The CLI calls `poll` in a loop with a short sleep.
  - The GUI calls `poll` once per frame.
  - One design serves both front ends without adding threading.
- **Packets are read and written with explicit helpers** (`read_u16_le`, `write_u32_be`, ...). No packed structs are cast over buffers.
- **Types** are the `<stdint.h>` fixed-width ones, with fixed-size arrays for results (for example 256 devices max).

### Files

| File | Contents |
|---|---|
| `src/cli/cli.cpp` | `main()`, argument parsing, console output |
| `src/fake-device/fake_device.cpp` | Test tool: fake EtherNet/IP device (T1) |
| `src/gui/gui.cpp`, `src/gui/gui_<tab>.cpp`, `src/gui/gui.hpp` | GUI: window + main loop, one file per tab (section 6.6) |
| `src/lib/enip.hpp`, `src/lib/enip.cpp` | EtherNet/IP encapsulation, ListIdentity build/parse, discovery, vendor/device-type names (M1) |
| `src/lib/cip.hpp`, `src/lib/cip.cpp` | RegisterSession, SendRRData, Get/Set_Attribute_Single, reply parsing, TCP/IP object constants (M2) |
| `src/lib/bootp.hpp`, `src/lib/bootp.cpp` | BOOTP/DHCP packet build/parse, server (only answers assigned MACs), probe (M3, M4) |
| `src/lib/arp.hpp`, `src/lib/arp.cpp` | ARP frame build/parse, passive listener, active scan, Rockwell MAC prefixes (M1b) |
| `src/lib/commission.hpp`, `src/lib/commission.cpp` | BOOTP/DHCP server + Disable BOOTP/DHCP after each assignment, retries, per-assignment state (G1) |
| `src/lib/ini.hpp`, `src/lib/ini.cpp` | Simple INI text parse/format for saved settings (G0) |
| `src/lib/trace.hpp`, `src/lib/trace.cpp` | Trace file: timestamped lines and hex dumps, one file per exe (section 9b) |
| `src/lib/bytes.hpp` | `static inline` read/write u8/u16/u32, LE and BE |
| `src/lib/net.hpp`, `src/lib/net.cpp` | Adapters, sockets, time |
| `src/lib/raw.hpp`, `src/lib/raw.cpp` | Loads Npcap's `wpcap.dll` at runtime; open adapter, send/receive raw frames |

Each file pair is created by the milestone that first needs it.

### Builds

`build.bat` builds everything, and `build.bat cli`, `build.bat gui` or `build.bat fake` builds one target.

| Exe | Entry | Subsystem |
|---|---|---|
| `bin\cli\release\plc_enet_tool_cli.exe`, `bin\cli\debug\plc_enet_tool_cli_debug.exe` | `cli.cpp` | CONSOLE |
| `bin\gui\release\plc_enet_tool.exe`, `bin\gui\debug\plc_enet_tool_debug.exe` | `gui.cpp` | WINDOWS |
| `bin\fake\release\plc_enet_fake_device.exe`, `bin\fake\debug\plc_enet_fake_device_debug.exe` | `fake_device.cpp` | CONSOLE |

Libraries: `ws2_32.lib` and `iphlpapi.lib` (the library); the GUI adds `user32.lib d3d11.lib` (section 6.6). Every source file is compiled with `/I src\lib`.

## 3. Feature 1: Discovery (ListIdentity)

### Wire format

All fields in the encapsulation header are little-endian. Sources: `docs/downloaded/opener/encap.c`, `docs/downloaded/wireshark/packet-enip.c`.

**Request:** one bare 24-byte encapsulation header, sent over UDP to `255.255.255.255:44818` from an ephemeral port bound to the chosen NIC's IP.

| Offset | Size | Field | Value |
|---|---|---|---|
| 0 | 2 | Command | `0x0063` ListIdentity |
| 2 | 2 | Length | 0 |
| 4 | 4 | Session handle | 0 |
| 8 | 4 | Status | 0 |
| 12 | 8 | Sender context | bytes 0-1 = **max response delay in ms** (LE), rest are ours; echoed back |
| 20 | 4 | Options | 0 |

**Response delay:** every responder waits a random 0..max delay before replying so a broadcast doesn't flood the wire. A max of 0 means the default of 2000 ms, and the minimum is 500 ms (OpENer `DetermineDelayTime`).

**Reply:** the same header (command `0x0063`, length = payload size), followed by a CPF item list.

| Size | Field | Notes |
|---|---|---|
| 2 | Item count | Normally 1 |
| 2 | Item type | `0x000C` CIP Identity |
| 2 | Item length | |
| 2 | Encapsulation protocol version | 1 |
| 16 | Socket address | **Big-endian**: sin_family (2), sin_port (44818), sin_addr (device's configured IP), 8 zero bytes |
| 2 | Vendor ID | 1 = Rockwell Automation/Allen-Bradley |
| 2 | Device type | 0x0C comms adapter, 0x0E PLC, 0x22 encoder, ... |
| 2 | Product code | |
| 1+1 | Revision major.minor | Firmware revision |
| 2 | Status | Identity status word |
| 4 | Serial number | Show as 8 hex digits |
| 1+n | Product name | SHORT_STRING, up to 32 chars |
| 1 | State | |

**The reply has no MAC address.** MAC isn't a requirement for discovery. If it's wanted later, add a best-effort ARP lookup for same-subnet devices, or a CIP read of the Ethernet Link object once CIP messaging exists.

### Behavior

1. Open a UDP socket with `SO_BROADCAST`, bound to `<nic ip>:0`, so the broadcast leaves the chosen NIC.
2. Send one request, with the sender context carrying `max_delay_ms` (default 2000).
3. Collect replies until `timeout_ms` (default max_delay + 1000). Ignore anything that isn't a well-formed `0x0063` reply.
4. De-duplicate by (source IP, serial number).
5. For each device, keep the UDP source IP, the IP inside the reply, the identity fields, and the reply time. The two IPs should match; if they don't, show both.

**Windows Firewall:** Windows Firewall allows unicast replies to our broadcast for only about 3 s by default. Keep the max delay at or below about 2500 ms, or replies get dropped silently.

### API

The headers (`src/lib/enip.hpp`, `src/lib/net.hpp`) are the full, current API. The core of discovery:

```c
struct EnipIdentity {                      // one device
    uint32_t from_ip;                      // UDP source address (host order)
    uint32_t reported_ip;                  // socket address inside the reply
    uint16_t reported_port, encap_version, vendor_id, device_type, product_code;
    uint8_t  rev_major, rev_minor;
    uint16_t status;
    uint32_t serial;
    char     product_name[33];
    uint8_t  state;                        // 0xFF if the reply left it out
    uint32_t reply_ms;                     // time from request to reply
    uint8_t  raw[512]; int raw_len;        // the reply as received (for --hex)
};

// target_ip 0 = broadcast, otherwise unicast (stops at the first reply)
bool enip_discovery_start(EnipDiscovery *d, uint32_t nic_ip, uint32_t target_ip, int max_delay_ms, int timeout_ms);
bool enip_discovery_poll (EnipDiscovery *d);   // drains waiting replies; false once finished
void enip_discovery_stop (EnipDiscovery *d);

int  enip_build_list_identity(uint8_t *buf, int cap, uint16_t max_delay_ms);
bool enip_parse_list_identity(const uint8_t *buf, int len, EnipIdentity *out);
int  enip_build_list_identity_reply(uint8_t *buf, int cap, const EnipIdentity *id, const uint8_t context[8]);  // fake device
const char *enip_vendor_name(uint16_t id);        // small hand-written table, unknown -> NULL
const char *enip_device_type_name(uint16_t type);
```

`net` gives the adapters (`NetAdapter`: index, name, description, GUID, ip, mask, gateway, MAC), non-blocking UDP and TCP (client and, for the fake device, listen/accept), time, IP and MAC text, and the exe path.

### CLI

```
plc_enet_tool_cli adapters
plc_enet_tool_cli discover --nic <index|ip> [--target <ip>] [--delay <ms>] [--timeout <ms>] [--hex]
plc_enet_tool_cli help
```

- `adapters` lists the up IPv4 adapters with an index, name, IP/mask, and MAC.
- `--nic` is required. There's no default adapter.
- `--target <ip>` sends a unicast ListIdentity to one IP instead of broadcasting. It uses the same default timeout (some devices delay even unicast replies) but stops at the first reply. It isn't subject to the firewall's broadcast-reply window.
- `--hex` also dumps each raw reply, for debugging and for capturing test fixtures.
- Exit codes: 0 = ran (even with zero devices found), 1 = usage error, 2 = runtime error.

Example output:
```
Broadcasting ListIdentity on 192.168.1.20 (Ethernet), waiting 3000 ms...

IP              Vendor                 Type                 Product                          Rev     Serial   Status
192.168.1.50    Rockwell/Allen-Bradley Comms Adapter        1734-AENT Ethernet Adapter       5.018   12345678 0x0030
192.168.1.60    Rockwell/Allen-Bradley Encoder              843ES Encoder                    1.004   0012AB34 0x0060
    note: reply came from 192.168.1.60 but the device reports its IP as 10.0.0.12

2 device(s) found. 1 duplicate reply ignored.
```

## 3b. Feature 1b: ARP discovery (optional, needs Npcap)

Covers the gap from section 8: a device with an IP on another subnet that doesn't answer ListIdentity.

- **Every IPv4 device answers ARP** for its own address.
- **EtherNet/IP devices send a gratuitous ARP at startup** (ENET-RM002 L556). Devices with ACD (RFC 5227, PUB00123 §3.3.10) send probes and announcements.
- **ARP works below IP,** so it doesn't care about subnets.

### Why Npcap

Windows gives user programs no way to send or receive ARP frames:
- Raw sockets only see IP.
- `SendARP` only reaches on-subnet addresses.
- The ARP cache ignores other subnets.

Npcap's driver provides that access. It's optional:
- `raw.cpp` loads `System32\Npcap\wpcap.dll` at runtime (`LoadLibraryEx` with `LOAD_WITH_ALTERED_SEARCH_PATH`).
- It declares the eleven pcap functions it uses itself, so there's no SDK or import library in the build.
- Without Npcap, `raw_init()` fails and only the ARP commands are unavailable.
- Npcap can't be bundled without an OEM license, so users install it from npcap.com. Wireshark installs it too.

### Frames

Ethernet II + ARP for IPv4 (RFC 826), 42 bytes, padded with zeros to 60.

| Offset | Size | Field |
|---|---|---|
| 0 | 6 | Destination MAC (`FF..FF` for requests) |
| 6 | 6 | Source MAC |
| 12 | 2 | Ethertype `0x0806` (after an optional 802.1Q tag `0x8100` + 2 bytes when receiving) |
| 14 | 2+2+1+1 | Hardware 1, protocol `0x0800`, lengths 6 and 4 |
| 20 | 2 | Operation: 1 request, 2 reply |
| 22 | 6+4 | Sender MAC, sender IP |
| 32 | 6+4 | Target MAC, target IP |

Received frames are classified as:

| Kind | Rule | What it means |
|---|---|---|
| Probe | Request with sender IP 0.0.0.0 | ACD: the device is about to use the target IP |
| Announce | Sender IP == target IP | Gratuitous ARP / ACD announcement of its own IP |
| Request / reply | Otherwise | Ordinary ARP |

For a probe, the IP recorded for the device is the target IP (the address being claimed).

### Behavior

- **`arp-listen`:**
  - Capture filter `arp`, not promiscuous, so it sees broadcasts and frames sent to us, which is all ARP needs.
  - Records each new (IP, MAC) pair and prints it as it appears. Frames from our own MAC are skipped.
  - Flags an IP used by two MACs as a conflict.
  - Runs until `--timeout` or Ctrl+C.
- **`arp-scan`:**
  - Sends a broadcast request to every address in `--range` at 1000 per second, up to 65536 addresses.
  - `--range` can be `/16`..`/32`, `a-b`, or one IP.
  - Sender IP is the NIC's IP, or 0.0.0.0 with `--probe`, which avoids any "requester is on another subnet" check in the device.
  - Accepts only replies addressed to our MAC and sender IP, from inside the range.
  - Waits `--wait` ms (default 1000) after the last request.
- **Both:**
  - Mark addresses outside the NIC's subnet as "(other subnet)".
  - Name Rockwell MAC prefixes (14 MA-L prefixes from `docs/downloaded/ieee-oui.csv`).

ARP only gives IP + MAC. For product, serial and firmware, follow up with `discover --target` once the device is reachable. That means same subnet, or an extra laptop IP in its subnet.

## 3c. CIP explicit messaging: `tcpip` and `disable-bootp` (M2)

### Wire format

Everything is over TCP 44818, little-endian. Sources: OpENer `cpf.c` / `ciptcpipinterface.c`, Wireshark `packet-enip.c` / `packet-cip.h`.

1. **RegisterSession** (`0x0065`): header + protocol version 1 + options 0. The reply header carries the session handle.
2. **SendRRData** (`0x006F`), one per request:

   | Size | Field |
   |---|---|
   | 4 | Interface handle 0 |
   | 2 | Timeout 10 s |
   | 2 | Item count 2 |
   | 4 | Null address item (`0x0000`, length 0) |
   | 4 | Unconnected data item (`0x00B2`, length n) |
   | n | Message Router request: service, path size in 16-bit words, path, data |

   - **Path:** class `0x20 cc` (or `0x21 00 cccc`), instance `0x24 ii` (or `0x25`), attribute `0x30 aa` (or `0x31`).
   - **The reply has the same layout.** The Message Router reply inside it is: service|0x80, reserved, general status, additional status word count, the additional status words, then the data.
   - **A non-zero encapsulation status in the header** is a session-level error (e.g. 0x64 invalid session). It's separate from the CIP general status in the reply.
3. **UnRegisterSession** (`0x0066`): no reply. Then close.

### Objects used

| Object | Attribute | Type | Meaning |
|---|---|---|---|
| TCP/IP `0xF5`/1 | 1 Status | DWORD | Bits 0-3: 0 not configured, 1 from BOOTP/DHCP/stored, 2 from hardware switches. 0x20 change pending, 0x40 ACD conflict, 0x80 ACD fault |
| | 2 Capability | DWORD | 0x01 BOOTP, 0x02 DNS, 0x04 DHCP, 0x08 DHCP-DNS update, 0x10 settable, 0x20 hardware configurable, 0x40 change needs reset, 0x80 ACD |
| | 3 Configuration Control | DWORD | Bits 0-3: 0 static, 1 BOOTP, 2 DHCP. 0x10 DNS enable |
| | 5 Interface Configuration | struct | IP, mask, gateway, DNS 1, DNS 2 as UDINTs (so 192.168.1.50 is sent as `32 01 A8 C0`), then domain STRING |
| | 6 Host Name | STRING | UINT length + chars, padded to even |
| Ethernet Link `0xF6`/1 | 3 Physical Address | USINT[6] | MAC |

### Behavior

- **`tcpip --ip`:** reads attributes 3, 5, 6, the MAC, then 1 and 2. Each one that fails prints "(not available: reason)" instead of stopping. It adds notes when BOOTP/DHCP is on, when the switches set the address, and when the device isn't settable.
- **`disable-bootp --ip`:**
  1. Reads attribute 3. If it's already static, it stops there.
  2. Refuses if attribute 5 shows no IP, since that would lock in an unconfigured device.
  3. Writes attribute 3 with the method bits cleared, keeping the DNS bit.
  4. Reads it back to confirm.
  5. On refusal, prints the CIP error with a hint: busy/protected (0x0C, 0x10), otherwise RSLinx Module Configuration.
- **Non-blocking:** each command is a `CipJob` (start/poll) with a non-blocking TCP connect, one request at a time. `--timeout` (default 3000 ms) applies to the connect and to each reply. The CLI polls the job in a loop; the GUI polls it once per frame. There's one implementation for both (G1).

### Testing without hardware

`plc_enet_fake_device.exe` (`src/fake-device/`) answers ListIdentity (UDP) and these CIP requests (TCP) on port 44818. It keeps its settings while running, and `--protected` simulates an 843ES refusing changes.

## 4. Feature 2: BOOTP/DHCP server + Disable BOOTP/DHCP (M3)

```
bootp-server --nic <n|ip> [--assign <mac>=<ip>]... [--mask <m>] [--gateway <ip>] [--disable] [--timeout <ms>]
```

### Safety rule

**The server only answers MACs given with `--assign`.** Every other request is logged as "ignored" and gets no reply. A BOOTP/DHCP server on a plant or office network must never hand addresses to devices it wasn't told about. Rockwell's BOOTP-DHCP tool works the same way. With no `--assign`, it's a pure request logger.

### Packets

- **Format:** RFC 951 fixed header (236 bytes), magic cookie `63 82 53 63`, then options (RFC 2132). Everything is big-endian.
- **Parsed:** op, xid, flags, ciaddr/yiaddr/siaddr/giaddr, chaddr, and options 53 (type), 50 (requested IP), 54 (server id), 1, 3, 51, 12 (host name) and 60 (vendor class). Pad (0) and end (255) are handled; option overload (52) is ignored.
- **Plain BOOTP** is a request with no option 53. It gets a BOOTREPLY with options 1 and 3 and no DHCP options.
- **DHCP** (the 1734-AENT is a DHCP client):

  | Request | Reply |
  |---|---|
  | DISCOVER | OFFER |
  | REQUEST for the assigned IP | ACK |
  | REQUEST for another IP | NAK |
  | REQUEST naming another server (option 54 ≠ us) | none |
  | DECLINE | Logged as "address already in use"; the assignment isn't done |

- **OFFER/ACK carry:** 53, 54 (our NIC IP), 51 = infinite lease (so the AENT never renews into a different address), 1 (mask), and 3 (gateway, if set).
- **Every reply is padded to 300 bytes.**
- **Replies are always broadcast** to 255.255.255.255:68, since the device has no IP yet. A unicast reply would need an ARP entry for it, which needs admin. The exception is a relay agent (giaddr ≠ 0), which gets the reply at giaddr:67.

### Behavior

- **Binding:** the socket binds to `<nic ip>:67` with SO_BROADCAST, so replies leave the chosen NIC. Binding 67 and 68 needs no admin rights (tested). A socket bound to the NIC IP receives broadcast requests arriving on that NIC.
- **Live log**, one line per request: time, MAC (Rockwell prefix marked), type, requested IP, host name, vendor class, then what the server did.
- **Checks before starting:**
  - Refuses the NIC's own IP and repeated MACs or IPs.
  - Warns when an assigned IP isn't on the NIC's subnet, since the PC may not reach it afterwards.
- **`--disable`:** once the device has its address (ACK or BOOTREPLY), the CLI waits 2 s, then runs Disable BOOTP/DHCP (section 3c). It retries every 2 s while the device is still starting up and gives up after 30 s with a hint to run `disable-bootp` later. Each attempt blocks for up to 1 s. That's acceptable in the CLI; the orchestration lives in `cli.cpp`, not the library.
- **Ending:** it stops when every assignment is done (and disabled, if asked), at `--timeout`, or on Ctrl+C. A summary lists each assignment's result and every MAC that asked. Exit 0 if every assignment finished, 2 otherwise.
- **Windows Firewall:** requests arriving from a device are unsolicited inbound UDP 67, which the firewall may block. Allow the tool when Windows asks, or add a rule (README). Local tests with the fake device don't go through the firewall, so this can only be checked with a real device.

## 5. Feature 3: BOOTP probe (M4)

```
bootp-probe --nic <n|ip> [--type bootp|dhcp|both] [--mac <mac>] [--timeout <ms>]
```

- **What it sends:** a plain BOOTREQUEST and/or a DHCPDISCOVER (default both), broadcast to 255.255.255.255:67 with the broadcast flag set. It resends once after 2 s in case of loss, and listens for `--timeout` (default 5000 ms).
- **It never sends a DHCPREQUEST,** so it never takes a lease. An offer just expires on the server.
- **Port 68:** the socket binds `<nic ip>:68`. That works without admin even with the Windows DHCP Client service running. The source address is the NIC's IP rather than 0.0.0.0, which a normal socket can't send from; ciaddr is 0, and servers accept it.
- **Which MAC it asks as:**
  - **Default:** a made-up, locally administered MAC (`02-50-4C-xx-xx-xx`). It finds servers that answer anyone.
  - **`--mac <device MAC>`:** asks exactly as the device would. It also finds servers set up for that device, such as a forgotten BOOTP tool with an entry for it.
- **Accepts only replies** with our xid and MAC. One entry per (server, request type).
- **Report:** each reply shows the server, type, offered IP, mask, gateway and lease, marked "this PC" when it's the tool's own server. The summary counts only other servers.
- **Tested on a real network:** the home router answered DHCPDISCOVER in 0.3 s and ignored plain BOOTP.

## 6. v2 GUI

Status: built (G0–G5), tested against the fake device and the home network. The ARP tab hasn't been tested live yet (needs Npcap).

The GUI (`plc_enet_tool.exe`) is a front end over the same library as the CLI. It has the same features and the same safety rules, just clickable. Anything the GUI can do, the CLI can do too, so the CLI stays the test harness.

### 6.1 Stack

- **Dear ImGui** (`third-party/imgui`, master branch, so no docking) with the Win32 + DX11 backends. It follows the pattern of `examples/example_win32_directx11`.
- **One window.** Default 1200×750, resizable, title "PLC Enet Tool". One ImGui full-window panel with a tab bar; no floating ImGui windows.
- **DPI and font:**
  - `ImGui_ImplWin32_EnableDpiAwareness()`.
  - Font: Segoe UI from `C:\Windows\Fonts\segoeui.ttf` at 16 px × DPI scale, falling back to the built-in font.
- **Style:** ImGui's default dark style. Color only means status: green ok, yellow warning, red error, grey ignored.
- **No `imgui.ini`** (`io.IniFilename = NULL`): the layout is fixed, so there's nothing to save.
- **Saved settings:** `plc_enet_tool.ini`, next to the exe, in the INI format from 6.9.
  - Kept: the last adapter (by GUID), the server's mask and gateway, and the "Disable BOOTP/DHCP after assigning" checkbox.
  - **Assignments and results are never saved.** Every commissioning job starts fresh, so yesterday's assignments can't answer today's devices.
  - Read at start and written on exit. If the folder isn't writable (e.g. Program Files), settings just aren't saved.

### 6.2 Frame loop

```
WinMain: create window, D3D11 device + swap chain, ImGui context
loop:
    PeekMessage / DispatchMessage (quit on WM_QUIT)
    poll every running feature once   (discovery, ARP, BOOTP server, probe, CIP jobs)
    build the UI for this frame
    render, Present(1, 0)             (vsync paces the loop at the monitor rate)
    minimized: Sleep(10) instead of rendering, but keep polling
```

The start/poll/stop design (section 2) exists for exactly this: every feature is polled once per frame, and there are no threads.

### 6.3 Layout

```
+----------------------------------------------------------------------------------------------+
| Adapter: [ Wi-Fi  192.168.0.12/24  10-91-D1-06-88-12        v] [Refresh]   Npcap: 1.79 (ok)  |
+----------------------------------------------------------------------------------------------+
| [ Discover ] [ BOOTP/DHCP ] [ Device ] [ ARP ] [ Probe ] [ Log ]                             |
|                                                                                              |
|   (tab content, see 6.4)                                                                     |
|                                                                                              |
+----------------------------------------------------------------------------------------------+
| Ready.                                                               BOOTP server: running   |
+----------------------------------------------------------------------------------------------+
```

- **Adapter bar**, always visible:
  - **Picker:** a combo of `net_list_adapters()` (name, IP/prefix, MAC). This is the `--nic` of every feature.
  - **Refresh** re-reads the list, for when a cable is plugged in.
  - **Npcap status:** version, or "not installed" with a link to npcap.com.
- **Status bar:** the latest message on the left, running background features on the right (server, ARP listener).
- **Changing adapters stops** anything running on the old one.

### 6.4 Tabs

Each tab maps to CLI commands. A tab's table rows have a right-click menu that jumps to the related action in another tab, with the IP or MAC filled in.

**Discover** (`discover`)

- **Controls:** a [Discover] button, "Max delay" (ms, default 2000), "Only this IP" (optional unicast target).
- **Table** (sortable): IP, Vendor, Type, Product, Rev, Serial, Status, Reply ms. An IP mismatch shows as a yellow note icon with the reported IP in its tooltip.
- **Right-click:** Read TCP/IP settings (→ Device), Disable BOOTP/DHCP, Copy IP, Copy row.
- **Results stay** until the next Discover. [Clear] empties the table.

**BOOTP/DHCP** (`bootp-server`): the main commissioning screen

```
[Start server] Mask [255.255.255.0] Gateway [0.0.0.0]  [x] Disable BOOTP/DHCP after assigning

Requests                                                   Assignments
Time    MAC                Vendor    Type          Host    MAC                IP              State
 12.4s  00-00-BC-12-34-56  Rockwell  DHCPDISCOVER  aent1   00-00-BC-12-34-56  192.168.0.200   Disabled ✓
 14.1s  5C-88-16-AA-BB-CC  Rockwell  BOOTREQUEST           5C-88-16-AA-BB-CC  192.168.0.201   Waiting...
 15.0s  AC-12-...          -         DHCPDISCOVER          [Remove]
```

- **Requests** is the live log, newest at the bottom, auto-scrolling while it's at the bottom. Unassigned MACs show greyed "ignored". Clicking a request row opens the **Assign** popup:
  - The MAC, filled in.
  - The IP, left blank. You type every address, so nothing is guessed.
  - "Disable BOOTP/DHCP after assigning", following the toolbar checkbox.
  - [Assign] adds it to the running server. The device gets the address on its next request, so there's no need to restart.
- **Assignments** shows each assignment's state: Waiting → Offered → Assigned → Disabling (attempt n) → Disabled ✓, or Declined, NAK'd, or "Disable failed: reason". [Remove] takes one out.
- **The safety rule is unchanged:** only MACs in Assignments get answers.
- **Validation** is the same as the CLI, shown inline: the PC's own IP is refused, and an off-subnet address gets a warning.
- **If no request arrives within about 30 s,** a hint about Windows Firewall appears (README).

**Device** (`tcpip`, `disable-bootp`)

- **Controls:** an IP field, [Read settings], [Disable BOOTP/DHCP].
- **Shows** the same fields as `tcpip`: configured-by, IP, mask, gateway, DNS, domain, host name, MAC, status, capability. The notes from the CLI (BOOTP on, set by switches, not settable) are colored banners.
- **[Disable BOOTP/DHCP]** asks for confirmation, "Switch <ip> to static, keeping <ip>/<mask>?", then shows the result and the CIP error or hint if it fails.

**ARP** (`arp-listen`, `arp-scan`; disabled with an explanation if Npcap is missing)

- **[Listen] toggle:** the "power-cycle the device now" workflow. **Range** field + [Scan], with a "Probe (from 0.0.0.0)" checkbox.
- **Table:** First seen, IP, MAC, Vendor, Seen as, Subnet (other-subnet highlighted), with a conflict icon when an IP has two MACs.
- **Right-click:** Discover this IP (unicast ListIdentity), Read TCP/IP settings, Copy.

**Probe** (`bootp-probe`)

- **Controls:** Type (BOOTP / DHCP / Both), MAC ("made up" or a field, with a right-click "use this MAC" from the other tabs), [Probe].
- **Table:** Time, Server, Type, Offers, Mask, Gateway, Lease. The PC's own server is marked. A summary line uses the same wording as the CLI.

**Log**

- **Every action and result** as the CLI would print it, timestamped, in one scrolling text view with [Copy all] and [Clear]. This is what gets pasted into a support email.

### 6.5 Library changes for the GUI (done in G1)

The CLI can block and do some orchestration in `cli.cpp`; the GUI can't. Before building screens:

1. **Non-blocking CIP.** `cip_open` / `cip_send` block for up to the timeout, which would freeze the window. Add a `CipJob` with start/poll/stop that runs one high-level operation (read TCP/IP settings, or disable BOOTP/DHCP) as a state machine: non-blocking connect → RegisterSession → requests → UnRegisterSession. `net` gains non-blocking TCP connect/send/recv. The blocking API stays for the CLI, or the CLI moves to the job API too; one implementation is better.
2. **Commissioning in the library.** Move the "assign, then disable with retries" logic out of `cli.cpp` into a new `commission.hpp/.cpp` (uses `bootp` + `cip`), with per-assignment states (Waiting, Offered, Assigned, Disabling n, Disabled, Failed). The CLI and GUI then behave identically.
3. **Assignments while running:** `bootp_server_add` / `bootp_server_remove`. Per-assignment state (Waiting, Offered, Assigned, Disabling, Disabled, Disable failed, Declined) lives in `commission.cpp`; the server keeps just `done`.
4. **Text for the Log tab:** results already come back as data. The GUI formats them with the same wording as the CLI, via shared small formatting helpers (e.g. `enip_device_type_name`, `cip_status_text`, `bootp_type_name`, which already exist).

### 6.6 Files and build

- **Files** (`src/gui/`):
  - `gui.cpp`: `WinMain`, window, D3D11 setup, frame loop, adapter bar, settings, shared helpers.
  - `gui_log.cpp`, `gui_discover.cpp`, `gui_bootp.cpp`, `gui_device.cpp`, `gui_arp.cpp`, `gui_probe.cpp`: one per tab. Each owns its state and has `<tab>_poll()` (every frame), `<tab>_stop()` (adapter change and exit) and `<tab>_tab()` (drawing).
  - `gui.hpp`: what they share, including the cross-tab actions used by the right-click menus (`device_read`, `discover_start`, `probe_set_mac`, ...).
- **`build.bat` gui target:**
  - Adds `imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp backends/imgui_impl_win32.cpp backends/imgui_impl_dx11.cpp`.
  - Adds `/I third-party\imgui /I third-party\imgui\backends`.
  - Links `user32.lib d3d11.lib`. The backends link `gdi32`, `dwmapi` and `d3dcompiler` themselves via `#pragma comment(lib)`.
- **Warnings:** ImGui compiles warning-free at the same `/W4` as our code.
- **Windows Firewall** treats the GUI exe and the CLI exe as separate programs, so each asks for permission once.

### 6.7 Build order (v2 milestones)

1. **G0 shell:** window, D3D11, ImGui, font/DPI, adapter bar, empty tabs, Log tab.
2. **G1 library prep:** non-blocking CIP jobs, `commission.cpp`, server add/remove (6.5). CLI switched over and retested.
3. **G2 Discover + Device tabs.**
4. **G3 BOOTP/DHCP tab:** click-to-assign, assignment states, auto-disable.
5. **G4 ARP + Probe tabs.**
6. **G5 polish:** right-click cross-actions, confirmations, firewall hint, keyboard (Enter runs the tab's main action).

### 6.8 Decisions

Decided (2026-09-29):
- **Tabs per feature,** not one merged device list. The tabs match the CLI one to one.
- **Remember a few basics:** adapter, mask/gateway, and the disable checkbox. Never assignments (6.1).
- **The Assign popup's IP starts blank.**

Defaults, open to change:
- **Confirmation before Disable BOOTP/DHCP:** yes in the Device tab; no in the server flow, where the checkbox is the confirmation.
- **Dark theme only.**
- **No app icon** (Windows' default exe icon).

### 6.9 Settings files (INI)

Anything the project saves uses a simple INI format, read and written by our own code in `src/lib/ini.hpp` / `src/lib/ini.cpp`. There's no third-party library, and it doesn't use the Win32 `GetPrivateProfileString` API (which would need `<windows.h>` in a portable file and is slow).

**Format:**
```
; comment (also #)
[gui]
adapter={4D36E972-E325-11CE-BFC1-08002BE10318}
mask=255.255.255.0
gateway=0.0.0.0
disable_after_assign=1
```
- **Lines:** `[section]`, `key=value`, `;` or `#` comments, and blank lines. Whitespace around keys and values is trimmed. Keys before any section belong to section "".
- **Values** are plain text with no quoting or escapes. Numbers and booleans (`0`/`1`) are parsed by the caller.
- **Limits** are fixed arrays (e.g. 64 entries; key 64 chars, value 256). Longer lines are skipped.
- **Unknown sections and keys are kept.** Rewriting the file doesn't drop them, but comments aren't preserved on rewrite.
- **Writing** goes to a temp file first, then replaces the old one (`MoveFileExW` in `gui.cpp`), so a crash can't leave a half-written file.

**API sketch:**
```c
struct IniEntry { char section[64]; char key[64]; char value[256]; };
struct Ini      { IniEntry entries[64]; int count; };

bool        ini_parse(Ini *ini, const char *text, int len);        // pure, used by selftest
int         ini_format(const Ini *ini, char *out, int cap);        // pure
const char *ini_get(const Ini *ini, const char *section, const char *key, const char *fallback);
bool        ini_set(Ini *ini, const char *section, const char *key, const char *value);
```
- **Where file I/O lives:** reading and writing the file is plain `fopen`/`fread`/`fwrite` in the GUI. `ini.cpp` only works on text, so `selftest` can check it without touching the disk.

## 7. Testing

- **Discovery on the home network:** a home network may have no EtherNet/IP devices at all, so zero replies only proves the send path. The broadcast leaving the chosen NIC was confirmed with per-adapter counters (TASKS M1); Wireshark (`enip` filter) works too.
- **Fake device:** `bin\fake\release\plc_enet_fake_device.exe` (`src/fake-device/fake_device.cpp`, built with the rest; it replaced the original Python script in T1). It answers ListIdentity and the CIP requests the tool uses, and with `--request bootp|dhcp --server <ip>` it starts with no IP and asks for one like an out-of-box device. It reuses `src/lib` (the device-side helpers `enip_build_list_identity_reply`, `cip_parse_request`, `cip_build_reply`, `net_tcp_listen/accept`). Run it on this PC or another one; `help` lists the options.
- **`selftest` CLI command:** 129 checks with no network and no test framework. Hand-built packets for every protocol, parse edge cases and truncation, round trips through the device-side builders, IP/MAC/range text, and INI.
- **GUI:** checked by driving the real window with scripted clicks and screenshots (TASKS v2).
- **Not yet:** real Allen-Bradley hardware, Windows Firewall with a real device on UDP 67, and Npcap/ARP live.

## 8. Fact-check of the original README

The original README's claims were checked against `docs/` on 2026-09-29. Line numbers refer to the `.txt` versions.

### Cross-subnet discovery: not guaranteed

The original README said "same cable, different subnets is fine". **No document promises this.**

- **ODVA** says only that ListIdentity "typically is sent as a broadcast" (PUB00123 L3134).
- **Rockwell** says local browse reaches devices "on the same subnet" (ENET-UM006 L949-956).
- **Replies are unicast.** OpENer replies with a unicast `sendto()` to the requester's IP (`encap.c` L349, L691-693), not a broadcast. The device's IP stack must be willing to send to an off-subnet address:
  - A device with no gateway may drop the reply.
  - A device with a gateway will ARP for a gateway that doesn't exist on a bare cable.
- **Many stacks reply anyway, so it often works in practice, but it depends on the device.**

**Ways the tool covers the gaps:**
1. **Device has no IP (BOOTP/DHCP mode, the out-of-box state):** the BOOTP/DHCP server (M3) sees its requests no matter what subnet anything is on. This is the most reliable path.
2. **Device has an IP on another subnet and doesn't answer the broadcast:** add a temporary alias IP on the NIC in the suspected subnet and rebroadcast. Candidate subnets include the switch-default `192.168.1.x`. This needs admin rights. Not built (backlog).
3. **IP is known:** send a unicast ListIdentity to it; unicast requests are answered immediately (`encap.c` L238). Built in M1 as `discover --target`.
4. **IP unknown, any subnet:** listen for ARP while power-cycling the device, or ARP-scan a suspected range. Built in M1b; needs Npcap (section 3b).

### Corrections

| Original claim | Actual |
|---|---|
| "Legacy" discovery port 2222 | **Wrong.** 2222 is the implicit I/O port (PUB00213 L1129). Discovery uses only 44818. |
| Reply includes the MAC | **Wrong.** There's no MAC in ListIdentity. The MAC lives in the Ethernet Link object 0xF6 attr 3. |
| 843ES-UM001 | Doesn't exist. One manual, 843-UM001, covers the 843E and 843ES. |
| 843 "rotary/DIP" switches | Rotary only. Ships at 999 with BOOTP/DHCP enabled. 001-254 gives 192.168.1.xxx /24 with gateway .1. 888 is a factory reset. 900/000 turn Explicit Protected mode on and off. |
| AENT 999 = BOOTP | Any invalid value (000, >254, anything but 888) means DHCP if enabled, otherwise the stored address. **The AENT is a DHCP client** (factory default: DHCP enabled). |
| AENT at 150 "locks" the IP | **Wrong.** It forces 192.168.1.150 and overrides the BOOTP-assigned address. |
| EN2T switches are hex | Decimal 001-254. Ships at 999 with BOOTP enabled. |
| Forgot Disable: keeps the last IP | **Wrong.** The IP is cleared at every power cycle and the device asks again (ENET-UM006 L1313). |
| EN2T faceplate scrolls BOOTP + MAC; LLDP from firmware v5.007 | Not in the docs. Unverified. |
| Admin rights for 67/68, raw sockets | Not in the docs. Tested: no admin needed for 67 or 68 (M3, M4). No raw sockets; only ARP needs Npcap. |

### Confirmed

- The random reply delay (sender context bytes 0-1).
- BOOTP on 67/68.
- Disable BOOTP/DHCP stops requests after a power cycle (ENET-UM006 L1306-1308). If Disable fails, fall back to RSLinx → Module Configuration (L1316-1340).
- 843 hardware specs.
- AENT: leave it on 999 after Disable, then power-cycle.

### Facts for later milestones

- **DHCP clients need Offer/Ack with option 53** (RFC 2131 L695). The AENT is a DHCP client, so M3 must speak DHCP and not just BOOTP.
- **Reply addressing:** with ciaddr=0 and the broadcast flag set, the server broadcasts its reply (RFC 2131 L1270-1281).
- **Rockwell's tool fails if the PC has more than one NIC on the network** (ENET-UM006 L1282). Binding to `--nic` avoids that.
- **The 843ES in Implicit Protected mode** (I/O connections active) rejects IP and DHCP changes (843-UM001 L2240).
- **The EN2T can get its first IP over USB + RSLinx** (ENET-UM006 L1176-1186).

## 9. Open questions

- **Cross-subnet discovery:** confirm on real hardware whether AENT, EN2T and 843 answer ListIdentity from another subnet (section 8).
- **Windows Firewall:** confirm requests from a real device reach UDP 67, and whether the first-run prompt is enough.
- **ARP:** run `arp-listen` / `arp-scan` live once Npcap is installed; check that devices announce themselves at power-up.
- **Alias-IP sweep** (section 8, option 2): only if real hardware shows it's needed.

## 9b. Trace file (troubleshooting)

A detailed log for debugging the code, separate from and much more detailed than the GUI's Log tab.

- **One file per exe,** next to it: `<exe name>.log`, for example `bin\gui\release\plc_enet_tool.log` or `bin\cli\debug\plc_enet_tool_cli_debug.log`. It's overwritten at every start, so it always holds the last run. Separate files mean a CLI run can't wipe the log of a GUI that's still open.
- **Line format:** `HH:MM:SS.mmm +seconds [category] message`. Packets are hex + ASCII dumps, up to 768 bytes each.
- **What's in it:**
  - **start:** exe, build date, debug or release.
  - **net:** every adapter Windows reports and why it was skipped; every socket open, bind, send and receive with a hex dump; every Winsock error with its code.
  - **raw:** Npcap loading, device open and filter, every frame.
  - **Library features:** each one traces its decisions and state changes:
    - **enip:** each reply's parsed identity, duplicates, ignored packets.
    - **cip:** each job step and reply status.
    - **bootp:** each request's fields and the reply chosen.
    - **comm:** state transitions and disable attempts.
    - **arp:** each frame.
  - **Front ends:** the CLI's arguments, everything it printed, and its exit code. The GUI's startup (Direct3D, DPI, font, settings contents) and every Log-tab line.
- **Safety:**
  - every line is flushed immediately, so the file is complete after a crash;
  - writing stops at 50 MB with a note;
  - it's a no-op when the file can't be opened.
- **Placement:** `trace.cpp` uses only the C runtime. The exe path comes from `net_exe_path` (the only Windows call it needs lives in `net.cpp`).
