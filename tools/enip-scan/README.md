# enip-scan

Reads every EtherNet/IP device in a list **once** when you press **Refresh**, shows what each one
says about itself, and saves it as CSV. No polling, no live monitoring (that is PLC work).
It only reads, except for the counter resets you ask for (statistics only, see below): the
connection counters of Rockwell devices, and the Ethernet port counters of 1734-AENTR adapters and
843ES safety encoders. It uses none of a device's I/O connections and never changes configuration.

![enip-scan after a refresh of seven fake test devices, problems highlighted](docs/screenshots/devices.png)

## Use

1. Put `enip-scan.exe` in its own folder on a PC that can reach the devices.
2. Run it once. It creates `devices.ini` next to itself.
3. **Find Devices...**: give a range (`10.1.1.1-254` or `10.1.1.0/24`), Search, **Add selected**.
   Or type `[device]` sections into `devices.ini` (**Edit devices.ini**). Add `name =` so the
   tables show your names.
4. **Refresh** (or F5). A progress bar next to the tabs shows while it reads. A device that doesn't answer is tried a second time before it shows No answer. Red rows have something wrong. Tables open
   sorted by IP. Click any column header, in any table, to sort by it; click again to
   reverse, a third time for the devices.ini order. Hover a header for what the column means; columns that can show a problem also have a
   Troubleshooting section: what is normal, likely causes, and how to tell them apart.
5. Refresh again any time: the tables stay on screen (with your sort) and only the numbers
   change, so you can watch a counter.
6. **Details:** right-click a row and pick **Details...**, or double-click it: one window with
   everything about that device, plus what only that kind of device can tell. So far, for a
   1734-AENTR: the fault cause of every point of its POINT Guard safety modules (IB8S inputs
   and test outputs, OB8S, OBV2S, IE4S), read through the backplane as 1734-UM013 Appendix B
   describes (discrepancy, short circuit, overload...). Read when the window opens, not on
   Refresh.
7. **Resetting port counters** (FCS, alignment, collisions, errors, traffic), 1734-AENTR
   adapters and 843ES safety encoders only: right-click a row and pick **Reset Port
   Counters**, or use **Reset All Port Counters...** (it asks first). These are statistics:
   no setting or configuration changes and I/O keeps running. The device is read again
   straight after; the status bar names any device that refused, and the
   counts from just before go to `enip-scan.log`. The connection counters are separate: see
   the next step.
8. **Resetting connection counters** (opens, closes, rejects, timeouts), one Rockwell device at a
   time, the PLC included: right-click its row, **Reset Connection Counters...** (it asks first).
   It writes zero to those statistics, as RSLinx's Reset Counters does, and nothing else. The counts
   from just before go to `enip-scan.log`; a refusal shows in the status bar. Not tried on real
   devices yet.
9. The CSV files are in `snapshots\<date_time>\` next to the exe (**Open CSV folder**). Every refresh
   gets its own folder, so you can compare two in Excel.

### Connections in use (Read Web Pages)

1734-AENT and 1734-AENTR adapters don't give their connections in use over EtherNet/IP, only on
their web pages. **Read Web Pages...** (after a refresh) is a separate step for that; Refresh never
does it. Tick the adapters, type the login if they need one, **Read Selected**. The Devices table
then gets an I/O Conns column (open / limit). The window also shows the adapter's uptime and CPU. It keeps the last numbers read until you read again.

- It only opens pages (HTTP GET on port 80), never a configuration page, and submits nothing.
- The login is tried once per adapter, kept in memory only, and never saved or logged. It may cross
  the network unencrypted. Try one adapter first: failed logins can lock the web pages for a minute.
- An adapter that insists on a new password is reported; change it in a browser.
- **Export CSV...** saves the window's list where you choose: IP, name, current connections, limit,
  connection and CPU utilization, uptime.
- The pages read and `web_connections.csv` (the same columns) go to `snapshots\<date_time>_web\`.
- **Logins through a form on the page, and https, aren't supported yet.** Newer 1734-AENTR firmware
  uses a form. The tool then sends no login; it saves the page, its scripts and a short `LOGIN.txt`
  with the parts about logging in, which is what's needed to add it.

`enip-scan.log` next to the exe logs every error. With `trace = yes` in `devices.ini` (the default
for now), it also logs every request and reply in hex.

## What it reads

| Table | From | Shows |
| --- | --- | --- |
| Devices | Identity (class 0x01) | Product, firmware, serial, status word (owned, faulted connection, major/minor fault) |
| Devices | DLR (0x47) | Ring or linear, ring status (normal / ring fault / unexpected loop / partial fault / rapid fault), this node's role, active supervisor IP and MAC |
| Devices | Connection Manager (0x06) | Open requests, open rejects (format, resource, other), close counts, connection timeouts, CPU (raw) |
| Ports | Ethernet Link (0xF6), every port | Link, speed, duplex, MAC; in/out errors and discards; FCS, alignment and collision counters; traffic counts |
| Devices | Counted from the Modules table | Standard, safety (POINT Guard) and bad modules per adapter |
| Modules | Identity of each rack slot, through the adapter's backplane | Catalog, firmware, serial, status; a slot that doesn't answer shows the CIP error |

Counters count from the device's power-up (or from the last counter reset).

What to look for:

- **FCS / alignment errors on one port**: that cable, connector or the device on the other end.
- **HALF duplex**: a speed/duplex mismatch with whatever is on the other end.
- **Open other rejects climbing**: the PLC keeps trying a connection that is refused, often a
  missing, failed or mismatched module. Check the Modules table for that rack.
- **Connection timeouts**: connections that were up and then dropped.
- **Ring status not Normal**: the node sees a fault in the ring right now.

## Device list (`devices.ini`)

```ini
[settings]
timeout_ms = 1500        ; wait for each reply
slot_timeout_ms = 1000   ; wait for each module through the backplane
threads = 8              ; devices read at the same time
read_modules = yes
trace = yes

[device]
name = LINE1_RACK_A
ip = 10.1.1.20
slots = 14               ; optional; without it the rack is read until 3 empty slots in a row
```

## Console tool

`enip-scan-tests.exe` runs the code checks, and has these modes too:

```
enip-scan-tests.exe --read 10.1.1.20 [--slots 14] [--trace]   one device, printed
enip-scan-tests.exe --find 10.1.1.1-254                        who answers ListIdentity
enip-scan-tests.exe --live devices.ini C:\out                  a whole refresh, CSV saved
enip-scan-tests.exe --web 10.1.1.20 C:\out                      an adapter's connections in use, from its web pages
enip-scan-tests.exe --fuzz 500000 [seed]                       parser fuzzing (stress test)
```

`--web` does what **Read Web Pages...** does, for one adapter, and asks for the login if the
adapter wants one.

## Build

`build.bat` (debug) or `build.bat release`. Needs Visual Studio with the C++ workload. Dear ImGui
is a git submodule (`third-party/imgui`, v1.93.1): after cloning, run
`git submodule update --init`.

Without hardware: `bin\enip-scan-sim.exe devices` runs pretend devices on 127.0.0.2-8 until Ctrl+C,
and `enip-scan-sim.exe devices --print` prints a `devices.ini` for them. `enip-scan-sim.exe web` runs
adapter web pages (login: admin / secret). What each one does is at the top of
`src/sim/sim_main.cpp`.

## Stress testing

- `build.bat asan`: a debug build with AddressSanitizer in `bin\asan\` (memory errors stop it
  with a report).
- `enip-scan-sim.exe stress --many 200` runs 200 healthy pretend racks plus 12 hostile
  devices (garbage, truncated, hanging, byte-at-a-time, corrupted, flooding replies);
  `--print` gives their `devices.ini`.
- `enip-scan-tests.exe --fuzz 500000 [seed]` feeds random and corrupted bytes and text to every
  parser.
- `enip-scan.exe --devices stress.ini --test-soak 300 --snapshots C:\temp\snap` refreshes 300
  times back to back (another page and Details each time) and logs memory, handles, threads,
  GDI/USER objects and CPU time after each refresh.

## Not checked on real hardware yet

Everything was tested against the fake devices only. To confirm on site:

- Reading rack slots through the AENTR backplane (port 1, slot n).
- What the CPU value in the Connection Manager means (shown raw).
- Which DLR attributes the AENTR answers as a ring node.

Protocol references: ODVA's public EtherNet/IP and CIP overviews (PUB00123, PUB00213), the OpENer stack sources, and Wireshark's ENIP/CIP dissectors (read only, GPL).
