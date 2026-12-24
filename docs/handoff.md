# Handoff

State on 2026-12-24, after Suii 0.5.0. Delete this file when nothing in it is open.

## Where it stands

The trend tool (`gui`, `cli`, `library`) is what is being worked on. The owner is testing it on a
real Allen-Bradley processor and reports back; each round has ended in a release. 0.3.0
brought the new window and the lane charts; 0.4.0 the editable tag tree, pages without cards or
margins, and Studio's `\Program.Tag` names, all asked for after seeing 0.3.0. 0.5.0
renamed the app to Suii (推移), the owner's pick, and fixed what a night of stress testing found: long
recordings froze the window and the polling, sleep and NaN were drawn as data, and a lost graphics
device left a dead window. The stress mode is in `gui-design.md` §7.9.

Proven on a real processor (with 0.2.0): connecting, and the health check reading every configured
tag, a program-scoped one included. Everything else ran only against the simulator and the fake
processor in `test/library`: long recordings, writes, browse, reconnecting.

## Ask the owner

- Do the lanes work for them, or should something about them change? They called it a prototype.
- `controls-tools` (GitHub and `D:\royal-git\controls-tools`) was merged into `enip-scan/` here.
  Its 18 old enip-scan releases are still only there. Copy them over, then delete the repo? Do not
  delete it without a yes.
- An old commit holds a real controller's IP address. It is gone from the current files. Rewrite
  the history to remove it? That changes every commit after it.

## Next, unless they say otherwise

The open list is at the end of `docs/tasks.md`. The ones closest to what they are doing: picking tags
from a list in the window, pasting a whole list of tags, changing a chart while recording, lane order.

Bugs found by reading `enet-tool` and `enip-scan`, not reproduced and not fixed, are listed in
`docs/enet-tool-tasks.md` and `enip-scan/TASKS.md`.
