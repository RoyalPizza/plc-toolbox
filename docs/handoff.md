# Handoff

State on 2027-01-02, morning. Delete this file when nothing in it is open.

## Where it stands

**Read `scada-tasks.md` first: one page with what is done, what the owner has to decide, and what is next.**

- The data logger is finished and on `main`. Test kit **0.2.1** is released for the first real PLC. Do not take
  0.2.0: it may not read a UDT with BOOLs in it from a real one.
- The HMI screens get their values from the data logger itself (design 1, chosen on 2027-01-02). It is on `main`.
  The other way is in `scada-design-2.md`. The branch `scada-service` is merged, and no longer needed.
- Nothing is running in the background, and nothing is half done on `main`.

How to work with the owner, learned the hard way that day: say what is running and how long it takes; stop
when told to; measure only what a decision needs; ask for as few prompts as possible and do not work around
them; no Node.js for anything.

## The night of 2027-01-02: everything tested again

What was wrong and is fixed, with a test for each where one could be made:

- **Library:** a UDT with BOOLs in it, as a real PLC describes it, was not read. The change markers were not
  taken in the form the manual's own example shows. Found by reading the manual again, not on a PLC.
- **Data logger:** `count` took a wrong time for a right one.
- **Suii 0.5.2** has the library's fixes. `enip-scan` and AC500 Card used a whole processor core while minimized:
  fixed on `main`, no release made.
- **Screens** connect again after 10 s of silence, and the logger tries again when its port was taken.

Known and not fixed:

- A UDT that can only be read by name (firmware before 21) can have the values of two members of the same type
  swapped for up to 5 minutes, after a download that changes their order.
- A Suii or live-tag group with a period over about 8.5 minutes loses its connection between polls and makes it
  again each time.
- A screen on a very slow link can show an update as live that took over 3 seconds to arrive.

## On a real PLC (the owner has one from 2027-01-04)

Use a test PLC, not a running line. In this order; the first three only read.

1. `plcspeed <address> <DINT array> 10000`, its README says what to make. Keep `plcspeed.csv` and what it
   prints above the table. Run it with the key in RUN and again in PROG: how we read the two status
   words is a guess.
2. `datalogger browse`, then log a few tags, a UDT with a UDT inside it, and a STRING. Compare with Studio.
3. While it logs, download a changed program (add a tag, change the UDT). It must look everything up
   again, and log nothing wrong. This is the one that matters most.
4. The station, with its UDT and the README's structured text, which has never been in Studio.

Set one tag's External Access to None and log it, to see whether the PLC says anything but "no such tag".

Look at how the logger says it reads the tags: "by name" on firmware 21 or later means that it did not
understand the PLC's change markers. It works, but slower; keep what it prints. "The answer has the wrong
length" is the other message to keep.

Only a real PLC can also tell: how an element of a BOOL array is numbered (`protocol-ethernet-ip.md`
§5.5), what it answers for a UDT that may not be read whole, and whether connections survive a download. Also unproven: TIMER and
COUNTER members, and how large a PLC says a BOOL array is.

## Suii

The trend tool (`gui`, `cli`, `library`) was worked on until 2026-12-24. The owner tested it on a
real Allen-Bradley processor and reported back; each round ended in a release. 0.3.0
brought the new window and the lane charts; 0.4.0 the editable tag tree, pages without cards or
margins, and Studio's `\Program.Tag` names, all asked for after seeing 0.3.0. 0.5.0
renamed the app to Suii (推移), the owner's pick, and fixed what a night of stress testing found: long
recordings froze the window and the polling, sleep and NaN were drawn as data, and a lost graphics
device left a dead window. The stress mode is in `gui-design.md` §7.9.

Proven on a real processor (with 0.2.0): connecting, and the health check reading every configured
tag, a program-scoped one included. Everything else ran only against the simulator and the virtual
PLCs of `test/library`: long recordings, writes, browse, reconnecting.

## Ask the owner

- Do the lanes work for them, or should something about them change? They called it a prototype.

## Settled by the owner (2026-12-24), do not ask again

- `controls-tools` is archived on GitHub (read-only) and no longer has a local copy. Its 18 old
  enip-scan releases stay there. Do not copy them here and do not delete the repo.
- The git history of this repo is not rewritten.

## Next, unless they say otherwise

The open list is at the end of `docs/tasks.md`. The ones closest to what they are doing: picking tags
from a list in the window, pasting a whole list of tags, changing a chart while recording, lane order.

Bugs found by reading `enet-tool` and `enip-scan`, not reproduced and not fixed, are listed in
`docs/enet-tool-tasks.md` and `tools/enip-scan/TASKS.md`.
