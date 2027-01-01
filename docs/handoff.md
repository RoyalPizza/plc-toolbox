# Handoff

State on 2027-01-01, after Suii 0.5.0 and the move of the one-off tools into `tools/`. Delete this file when nothing in it is open.

## Where it stands

On 2027-01-01 the owner turned to the SCADA, starting with the data logger. Built that day, all of it
tried on simulated PLCs only:

- **Library:** live tags for apps (§14), a virtual PLC for simulators (§15), bulk reading by symbol ID
  with UDTs (§16), and writes that never hold up a loop, in Suii too.
- **`test/station`:** an operator station with its simulated PLC.
- **`scada/data-logger`:** the data logger, with a simulator of six PLCs. Design and the other routes:
  `datalogger-design.md`.
- **`test/plcspeed`:** the speed test for a real processor.
- C++ simulators in place of every Python one.

What the owner asked for, and its state: `backlog.md`.

## On a real PLC (the owner has one from 2027-01-04)

Use a test PLC, not a running line. In this order; the first three only read.

1. `plcspeed <address> <DINT array> 10000`, its README says what to make. Keep `plcspeed.csv` and what it
   prints above the table. Run it with the key in RUN and again in PROG: how we read the two status
   words is a guess.
2. `datalogger browse`, then log a few tags, a UDT with a UDT inside it, and a STRING. Compare with Studio.
3. While it logs, download a changed program (add a tag, change the UDT). It must look everything up
   again, and log nothing wrong. This is the one that matters most.
4. The station, with its UDT and the README's structured text, which has never been in Studio.

Only a real PLC can also tell: how an element of a BOOL array is numbered (`protocol-ethernet-ip.md`
§5.5), what it answers for a UDT that may not be read whole, and whether connections survive a download.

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

- Data logger: when should old values be deleted? Nothing is, yet. And is it fine to stop it to change its
  setup?
- Station: a bool Clear cannot say which number it clears. Add a `ClearNumber` DINT to the UDT?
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
