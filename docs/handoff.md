# Handoff

State on 2027-01-02, morning. Delete this file when nothing in it is open.

## Where it stands

**Read `scada-tasks.md` too: one page with what is done and what is next in the SCADA.**

- Everything is on `main`, pushed, and released as **0.12.0**: the whole toolbox in one zip, every program in it.
  Older releases are deleted, their tags are there. All tests passed on the release build.
- Nothing is running in the background, and nothing is half done.
- The HMI screens get their values from the data logger itself (design 1, chosen on 2027-01-02). The other way is in
  `scada-design-2.md`. The branch `scada-service` is merged and no longer needed.
- New on 2027-01-02: `test/plccheck`, `tools/profinet-tool` with its library part (`protocol-profinet.md`), values on
  Suii's vertical bar, *Load tags* in Suii, and Suii's move to `tools/suii/`.

## Next: the first visit to real hardware

Planned for 2027-01-02, 15:00; it may be another day. Two parts: an Allen-Bradley safety PLC, connected straight to
the processor's own port, then a PROFINET network where a module has to get its name.

**Needed from the owner:** a free address for the computer on the PLC's network, Studio 5000 at hand, and how the
name switches on the PROFINET module are set, if it has any.

1. The PLC, **reading only**: see *On a real PLC* below.
2. Suii on the same PLC: *Load tags*, then trend a few. Note how long the loading takes.
3. PROFINET: `profinet-tool`, Search, look at what it finds, Blink, then Assign Name on the module. The name is the one in
   the controller's project. This does change the device, and the owner asked for it. *Read All* for ports and cables last:
   part of that is a guess from public documents.
4. What real hardware shows is fixed, all tests run again, and 0.12.1 released: the whole toolbox.

**With the laptop:** the programs are in `release\plc-toolbox-0.12.0\`, Npcap is installed, and the AI runs `plc-check`
itself while the owner compares with Studio.

**Without the laptop:** any Windows PC on that network does.

1. Download `plc-toolbox-0.12.0.zip` from the GitHub releases and unzip it.
2. For PROFINET install [Npcap](https://npcap.com) with its default options. It needs an administrator.
3. In the folder `plc-check`, with the PLC's address in place of `192.168.1.10`:

```
plccheck 192.168.1.10 --identify
plccheck 192.168.1.10 --list
plccheck 192.168.1.10 --tags <the ...-pick.txt file that --list wrote>
```

4. Before the third, look through the pick file. After it, compare about five values with Studio 5000.
5. Keep every file the programs write beside themselves, `profinet-tool-frames.txt` too, and bring them to the laptop.
   They hold real names and addresses: never into this repo.

How to work with the owner, learned the hard way that day: say what is running and how long it takes; stop
when told to; measure only what a decision needs; ask for as few prompts as possible and do not work around
them; no Node.js for anything.

## The night of 2027-01-02: everything tested again

What was wrong and is fixed, with a test for each where one could be made:

- **Library:** a UDT with BOOLs in it, as a real PLC describes it, was not read. The change markers were not
  taken in the form the manual's own example shows. Found by reading the manual again, not on a PLC.
- **Data logger:** `count` took a wrong time for a right one.
- `enip-scan` and AC500 Card used a whole processor core while minimized.
- **Screens** connect again after 10 s of silence, and the logger tries again when its port was taken.

Known and not fixed:

- A UDT that can only be read by name (firmware before 21) can have the values of two members of the same type
  swapped for up to 5 minutes, after a download that changes their order.
- A Suii or live-tag group with a period over about 8.5 minutes loses its connection between polls and makes it
  again each time.
- A screen on a very slow link can show an update as live that took over 3 seconds to arrive.

## On a real PLC

The owner allows **reading only** for now.

What to look for in its report: tags it could only read "by name" (the change markers do not work there), and "the
answer has the wrong length".

`test/plccheck` comes first, before any app; its README has the steps. `--list` gets every tag without a value, then
a few of each kind are picked and polled with `--tags`, each read by number and by name and compared. About five
values are compared with Studio by hand. After that `test/plcspeed`, which also only reads, on a large DINT array that is
there already.

Keep the reports on the laptop: they hold real tag names and never go into this repo.

Only if the owner wants them, as they are not reading: the key to PROG and back, a download of a changed program
while it reads (the one that matters most), the cable pulled, writing to `LT_W_` tags, and the station.

Only a real PLC can also tell: how an element of a BOOL array is numbered (`protocol-ethernet-ip.md`
§5.5), what it answers for a UDT that may not be read whole, and whether connections survive a download. Also unproven: TIMER and
COUNTER members, and how large a PLC says a BOOL array is.

## Suii

The trend tool (`tools/suii`, `library`) was worked on until 2026-12-24. The owner tested it on a
real Allen-Bradley processor and reported back; each round ended in a release. 0.3.0
brought the new window and the lane charts; 0.4.0 the editable tag tree, pages without cards or
margins, and Studio's `\Program.Tag` names, all asked for after seeing 0.3.0. 0.5.0
renamed the app to Suii (推移), the owner's pick, and fixed what a night of stress testing found: long
recordings froze the window and the polling, sleep and NaN were drawn as data, and a lost graphics
device left a dead window. The stress mode is in `gui-design.md` §7.9.

Proven on a real processor (with 0.2.0): connecting, and the health check reading every configured
tag, a program-scoped one included. Everything else ran only against the simulator and the virtual
PLCs of `test/library`: long recordings, writes, browse, reconnecting.

## Running all the tests before a release

`build.bat release`, then the `build.bat release` in each folder of `test/`, and the test programs in `bin/` of `scada/data-logger`,
`scada/feed`, `tools/profinet-tool`, `tools/abb-plc`, `tools/enip-scan`; `enet-tool`'s is `plc_enet_tool_cli.exe selftest`. Then
`release.bat no-build`. These can run side by side, each line in its own order:

- bulk, station
- library, vplc, plcspeed, plccheck
- `data-logger-e2e`, `serve-tests`
- `feed-tests`, `data-logger-tests`, `profinet-tests`, `ac500-card-tests`, `enip-scan-tests`, enet-tool

Never run two suites of one line, or one suite twice, at the same time: they share loopback addresses.

## Ask the owner

- May more than reading be done on the PLC? The list is under *On a real PLC*.
- Do the lanes work for them, or should something about them change? They called it a prototype.

## Settled by the owner (2026-12-24), do not ask again

- `controls-tools` is archived on GitHub (read-only) and no longer has a local copy. Its 18 old
  enip-scan releases stay there. Do not copy them here and do not delete the repo.
- The git history of this repo is not rewritten.

## Next, unless they say otherwise

The open list is at the end of `docs/tasks.md`. The ones closest to what they are doing: pasting a whole list of tags, changing a chart while recording, lane order.

Bugs found by reading `enet-tool` and `enip-scan`, not reproduced and not fixed, are listed in
`docs/enet-tool-tasks.md` and `tools/enip-scan/TASKS.md`.
