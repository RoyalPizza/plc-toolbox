# enip-scan tasks

## Ask the owner later (not to build until they say so)

- **Set Baseline** (raised 2026-12-20, owner: "mark it as a future thing to consider and ask me
  later"). A button that remembers every counter as it is now; from then on each counter also
  shows how much it grew since (+42). Works for every counter on every device, including the
  Connection Manager counters (Open Other Rejects and so on), and
  changes nothing on the devices.

## Waiting on the owner

- **CPU units.** devices.csv has "CPU (Raw Value)" (Connection Manager attribute 11). Compare
  one adapter's value with its web page (30.5% there; 305 here would mean tenths of a percent),
  then add a CPU % column to Devices and Details.
- **Form login for Read Web Pages.** A real 1734-AENTR (2026-12-23) logs in through `login.html`
  (inputs `username` and `password`, id `newpwd1`, no form tag: a script sends it). The values are
  on `ModuleDiags.html` with the labels the parser knows. Needed: `LOGIN.txt` from 0.9.0, or the
  login request from the browser. Also check that the page has the numbers without its scripts.
- **Forced password change** (`/config/SetPassword.html`). The owner is fine with the tool setting a
  password there: an optional New Password box, only for adapters that insist. Needs the
  request it sends, and an exception in CLAUDE.md's read-only rule.

## Ideas offered, not yet asked for

- Details for other products: ACS880 active fault and warning codes, 843ES status, GuardLogix
  diagnostics.

## From the stress test (2026-12-20)

- **A device that answers every request slowly** (each reply just under timeout_ms) is read to
  the end: about 45 x timeout per adapter, so one such device can make a refresh take ~30 s
  or more. A per-device time limit would cap it; ask before building.
- **Big tables redraw every row each frame** (about 4 ms a frame with ~2,900 module rows,
  only while the mouse moves). Drawing only the visible rows would cut it; not needed at
  site sizes.

## From the code review (2026-12-24)

Found by reading, not reproduced, and not fixed but for those marked.

- `enip-scan-tests --reset-connections <ip>` resets counters without the checks the app makes
  first (`tests_main.cpp`).
- A counter reset does not read the identity again first, so a device swapped since the scan
  would be reset (`probe.cpp`, `scan.cpp`). The counts from before a reset can be lost.
- Fixed 2027-01-02, measured: minimized, the window used a full CPU core (`gui_main.cpp`, the `IsIconic`
  branch).
- Counters that could not be read show as 0 (`tables.cpp`, `details_view.cpp`, `report.cpp`).
- Find Devices, Add Selected can drop mistyped lines and comments from the list (`gui_main.cpp`,
  `scan.cpp`).
- Read Web Pages: look again at which links it follows, and at its second login attempt
  (`web_page.cpp`, `web_scan.cpp`).
- A low `timeout_ms` loses the rack (`scan.cpp`, `probe.cpp`).
- Fixed 2027-01-02, a re-sort under an open menu not tried: the row menu could act on another device if the
  table re-sorts while it is open (`tables.cpp`). It closes now.
