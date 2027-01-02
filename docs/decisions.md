# PLC Toolbox — Decisions

What was settled while designing and building, and what is still open.

Section numbers are shared across the design docs, so a reference like §5.4 always means one place: §1–4, §9, §13 `overview.md` · §5, §8, §11, §12, §14, §15, §16 `library-design.md` · §6 `cli-design.md` · §7 `gui-design.md` · §10 `decisions.md`. `[proto §n]` is `protocol-ethernet-ip.md`.

---

## 10. Deferred decisions

Open, and deliberately not blocking:

- The engine's final name.
- Retention or downsampling for `tag_values`, if row counts turn out to be a problem.
- A per-tag deadband for REAL change detection, if exact compare proves too noisy.
- **Whole-structure reads and the Template Object.** Milestone 4 is atomic tags only
  (§12.1). Reading a UDT in one request and unpacking it locally needs template parsing,
  member offsets, and a nested walk, and brings `STRING` with it. Revisit if somebody is
  reading many members of one structure and the per-member reads start to hurt.
- **Symbol Instance Addressing** (§12.4). Worth ~2.4× more tags per packet and declined for
  milestone 4 because it buys nothing at tens of tags while costing a mandatory browse at
  connect and a silent-invalidation failure mode. The reason to revisit is tag count, not
  correctness.
- **Program-scoped tag enumeration** (§12.9). Program-scoped tags read fine; browse just
  does not list them. One more nested loop when it is wanted.
- **Listing arrays in a browse** (§12.9). Skipped, because the bare name is not readable and
  expanding elements would flood the caller's buffer. A later improvement is to list the
  base name with its dimensions as a hint the user completes.
- **Validating a device address at add time** (§12.3). Parsed at connect for now, so a
  malformed address fails on the retry cycle rather than at the point of entry. Cheap to add
  later; not worth a protocol-shaped hole in the project API today.
- **Writing a bit inside an integer** (§12.11). Read Modify Write is the right mechanism,
  but the tag model has no notion of a bit within a word and inventing one reaches out of
  the protocol file into `Tag` and both front ends.
- ~~Re-typing a device to correct its address.~~ Solved in 0.4.0: PLCs, groups and tags are edited
  in place (§7.4).
- **What per-frame querying actually costs.** The GUI reads its live values and its chart
  series out of SQLite on every frame (§7.4, §7.5) rather than keeping its own copy, on the
  grounds that the stored row *is* the live value (§3.4) and one source of truth is worth
  paying for. Whether sixty queries a second over a real project is fine or silly is a
  measurement nobody has taken. If it hurts: live values come from the engine's in-memory
  `Tag.last` while running, and the chart series get a refresh timer. Neither changes what
  is on screen.
- **Confirming a write.** `write` prints what the tag reads afterwards, but against the
  simulator that is mostly noise — the RNG moves a tag one poll in four, so the read-back
  usually disagrees for reasons that have nothing to do with the write (§6.5). Deliberately
  not tuned around, because tuning against a device that randomises its own tags would not
  transfer. The first real protocol is what settles it — and it does: **settled at task 10b**
  (§12.11), where Write Tag returns a CIP status and success means the processor took the
  value. Open only for the simulator, where it cannot be answered at all.

Settled while building the Allen-Bradley protocol (task 10c):

- **The poll timeout needed no engine change.** §12.10 predicted one; step 5 already routed
  `poll_read`'s `-1` into `drop_plc`, which task 7 wrote for a protocol that reports a read
  failure. Milestone 4 supplies the deadline and the existing recovery does the rest.
- **Writes had to stop colliding with a pending poll** (§5.7, step 1). The write drain called
  `write` on any connected device, including one with a group still in flight, so on a real
  connection the write's reply would have been read as the poll's. The drain now skips a busy
  device and leaves its requests queued for the next tick; nothing is dropped. Impossible to
  hit with the simulator, which answers inside `poll_begin`, so milestone 1 never saw it.
- **`AbState` grew a `results[]` array** (§12.5). A multi-packet poll fills values across
  several `poll_read` calls, and writing them straight into the caller's buffer would have
  assumed the same buffer arrives every time. Holding them and copying once on completion
  makes the surface's contract honest. One state is ~16 KB, so eight devices are ~130 KB, not
  the ~64 KB §12.5 first estimated.
- **`net.*` is Winsock only, and the socket is non-blocking after connect.** A blocking
  connect with our own timeout via `select`, then `FIONBIO`, which is what lets `poll_read`
  return `0` without ever waiting. `TCP_NODELAY` is set: every message here is a whole
  request the peer cannot answer until it has all of it, so coalescing is pure added latency.
- **A refused or unanswered connect blocks the whole tick loop.** Measured, and it is the one
  real hole milestone 4 leaves — see the open items below.

Settled at the Allen-Bradley design prep (task 10b):

- **Atomic tags only** (§12.1). A tag's address is a symbolic path resolving to one atomic
  value, so nothing needs the Template Object, member offsets, nested template walks, or
  `STRING`. This is the largest scope decision in milestone 4 and it deletes most of the
  work. The cost is that reading six members of one UDT is six tags, which is the right
  trade at 2–3 PLCs and tens of tags and would be the wrong one at two hundred.
- **Connected class-3 messaging** via `Large_Forward_Open`, falling back to a standard
  `Forward_Open` (§12.4). Unconnected is used only for the opens themselves. The fallback is
  free because the multi-packet split has to exist regardless — a smaller connection is only
  slower, never broken.
- **Symbolic addressing, not Symbol Instance Addressing** (§12.4). It also means nothing is
  cached across a reconnect to invalidate, and it agrees with §5.3 and §7.4 already treating
  a tag name as the durable identity.
- **`192.168.1.10/1/0`** as the address grammar, a bare IP defaulting to `/1/0` (§12.3). One
  string, no schema change, multi-hop expressible. Parsed at connect, so `project_add_plc`
  stays protocol-agnostic.
- **Lossless widening is accepted, everything else is a mismatch** (§12.8). A tag declared
  `DINT` that is really a `SINT` reads correctly and is not worth an error; one that is
  really a `REAL` gets `good = 0`, `HEALTH_BAD`, and a message naming both types. Nothing is
  ever coerced — a plausible wrong number on a trend is worse than a visible gap. This closes
  the type-coercion item open since task 4.
- **The reply budget is computable after all** (§12.7). The protocol reference warns that a
  Multiple Service Packet is bounded by a reply size not known until it arrives; that is true
  of a client that does not know what it asked for. Every tag here carries a declared type,
  and atomic-only scope caps a member reply at 8 bytes, so the packer sizes both directions
  before sending and the fragmented services are never needed.
- **One `poll_begin` may span several round trips** (§12.7). `poll_read` returning `0` for
  not-ready is already the hook, so a group too large for one packet costs several ticks
  rather than blocking. No change to §5.4.
- **A poll timeout, at last** (§12.10). `poll_begin` stamps a 2-second deadline — the same
  number §5.8 already uses — and `poll_read` returns `-1` past it. The engine's step 5 gains
  the `-1` case: bad rows, disconnect, and onto the existing 5-second retry. A timeout is
  treated as connection loss rather than a failed group, because on a class-3 connection a
  late reply would otherwise be matched against the next request's sequence count. Closes the
  item open since task 7, and it is protocol-neutral so S7 inherits it.
- **Connect means all three steps** — TCP, `RegisterSession`, and `Forward_Open` (§12.10). A
  session that registers proves only the Ethernet module is alive; a missing, faulted, or
  wrongly-addressed processor surfaces at the Forward Open and nowhere earlier. This is what
  makes §5.4's "device health is whether `connect` succeeded" true for a real device.
- **`tag_check` stays null** (§12.12). CIP has no existence check short of a read, so §5.8's
  existing fallback is already right and no new code appears.
- **Writes can finally be confirmed** (§12.11). Write Tag returns a CIP status, so success
  means the processor took the value. Closes the item open since task 8, which was unanswerable
  against a simulator that randomises its own tags.
- **One surface change, put to review and approved** (§12.10). §5.4 gains a nullable
  `int (*idle)(Plc *plc)`, called for a connected device with nothing due, so `abcip` can send
  an encapsulation `NOP` before the target's session inactivity timeout drops an idle
  connection. Task 10 says nothing above the protocol surface should change; this is a change
  *to* it — one pointer and one `if` — so it was asked rather than assumed. Rejected
  alternative: document that poll periods above about a minute churn the connection, which
  for a 5-minute trend group means a bad row and a reconnect on every cycle, forever.

Settled at the GUI design prep (task 9):

- **ImPlot** — vendored as a second submodule at `gui/third-party/implot` and compiled into
  `suii.exe` alongside Dear ImGui (§7.1). It ships no build system, so nothing in §2
  changes. Charts are the one part of the GUI where hand-rolling means four hundred lines of
  tick spacing and hit testing.
- **The frame loop is the engine loop** — pump, `engine_tick`, and render only when ~16 ms
  has passed, presenting without vsync so `Present` cannot stall a tick (§7.2). Ticks are not
  tied to frames; many pass between two frames. A 10 ms group therefore polls at 10 ms under
  the GUI exactly as it does under the CLI, instead of being silently capped at the frame
  rate.
- **The GUI passes no auto-stop budget** — `engine_start(&p, 0)`. The record button is what
  stops it (§7.2, §5.7).
- **Live values come from SQLite** — `project_last_values`, one query per frame for the whole
  tag table, because the most recent stored row *is* the live value (§3.4, §7.4). Noted as a
  deliberate cost, with the in-memory fallback written down and not taken. It carries a
  `have[]` array beside the values (settled while building 9b-1): a tag that has never been
  logged is not a tag whose value is bad, and a new project should not open showing a page of
  faults.
- **Selection is held by name** — the GUI stores selected names and re-finds indices each
  frame, since indices do not survive a configuration change (§5.9, §7.3). Same rule as the
  CLI, and the thing most likely to bite if it is got wrong.
- **No editing API** (reversed in 0.4.0, below) — device, group, and tag configuration stays
  add-and-delete, the set the library already has (§7.4). A tag under a new name is a new tag, and the trend that was
  recorded belonged to the old one. The cost is above tag level: correcting a PLC's address
  means deleting the PLC, which cascades its groups, tags, and history. Accepted; noted in
  the open list.
- **Chart series colors are a preset palette** — eight colors in `plc.h`, auto-assigned,
  swatch cycles. `chart_tags.color` still stores `0xRRGGBB`, so a picker is a later UI change
  and not a schema one (§7.5). Closes the "color picker versus preset palette" item.
- **Chart resampling is a last-known-value hold** — `project_series` walks the window in
  `interval_ms` steps and emits the value in force at each step, drawn with `PlotStairs`
  because a held value is a step function and a sloped line between two change points is data
  nobody sampled. `good = 0` becomes NaN, which draws as a gap (§7.5). Closes the "chart
  resampling" item.
- **A chart is edited in place** — `project_update_chart` exists where `project_update_tag`
  does not, because turning a chart's knobs cascades nothing and rebuilding a chart to widen
  its window would be absurd (§7.5). Whether chart CRUD is allowed while *recording* is left
  open below; stopped-only until 9b says otherwise.
- **Errors go to the status bar, and nowhere else** — no message boxes, no modal dialogs of
  our own; the only dialog in the product is the OS file dialog (§7.7, §7.8).
- **Five files, one per page plus the shell** (§7.9). **Browse, a read-now button, docking,
  and undo are out** (§7.11).

Settled while building the GUI shell (task 9b-2):

- **`WinMain` and `/SUBSYSTEM:WINDOWS`** — this is a windowed app and it gets no console
  window standing behind it. A project path on the command line still works, read from
  `__argc` / `__argv`.
- **Neither demo file is compiled.** `imgui_demo.cpp` and `implot_demo.cpp` are left out of
  `gui/build.bat`, because nothing in the product opens them. `io.IniFilename` is null for
  the neighbouring reason: §7.11 says we ship no layout, and we do not write one either.
- **`ui.h` also declares `ui_status` and `ui_error`.** §7.9 gives the header the `Ui` struct
  and the three page functions; the two status helpers are defined in `main.cpp` beside the
  status bar they feed, and every page needs them, so the declarations sit with the struct.
  The alternative is the same `snprintf` copied into four files.
- **Record is disabled when no tags are configured**, next to the existing "no project"
  case. Starting the engine on a project with nothing to poll opens a connection for no
  reason.
- **An occluded window still ticks.** Minimized or with the screen locked, the frame is
  skipped and the swap chain is polled with `DXGI_PRESENT_TEST`, but `engine_tick` runs on
  every pass regardless. Recording does not stop because nobody is looking at it.
- **`Ui` carries the health check's timestamp and problem count.** §7.3's sketch does not
  list them and §7.6 needs them: the page shows the last check and when it ran.

Settled while building the GUI pages (task 9b-3):

- **Chart CRUD stays stopped-only.** This is the item 9b was left to decide, and the page
  decided it: pause plus ImPlot's own pan and zoom already give you the live look-around the
  case for editing-while-recording was really about, for free and without storing anything.
  Persisting a new window mid-run buys little over that, and buying it would mean splitting
  the one reload path that guarantees a running engine's array indices cannot move (§7.5).
  Closes the open item.
- **The tree is navigation; add and delete live on the detail pane.** §7.4 read as buttons on
  the tree rows. Instead each pane carries the delete for the thing it describes and the add
  form for the level below it, and the tag table grew a sixth column for its per-row delete.
  Right-aligned icons in a 260 px tree is layout arithmetic for its own sake (§7.4).
- **The running freeze is per widget, not per pane.** The tag table's write column is live
  exactly when the rest of the page is not, and `BeginDisabled` nests one way only — an inner
  `BeginDisabled(false)` cannot re-enable anything inside an outer disabled scope. One guard
  around the pane would have quietly killed the one control that has to work while recording.
- **Every configuration change is deferred to the end of the frame.** ImGui draws and reacts
  in the same pass and every library call reloads the arrays, so a delete that ran the instant
  its button was clicked would shift indices the rest of the frame is still holding. Each page
  records what was asked for in a small action struct and does it once drawing is finished.
  This is the immediate-mode shape of §5.9's rule about indices, and it is the single thing
  most likely to bite anybody extending a page.
- **One write box per tag, cleared on any configuration change.** `Ui` carries
  `write_text[MAX_TAGS][24]`, because one shared box across a table of tags is a good way to
  write the right value to the wrong one. It is indexed by tag index, which shifts on a
  delete, so the whole array is cleared whenever the configuration moves.
- **Renaming a chart is the editor's name field.** §7.5 gave the chart list New, Rename, and
  Delete; the editor already has a name field and Apply is already the button that writes one,
  so a separate Rename would be a second way to do the same thing.
- **`ImPlotSpec`, not `SetNextLineStyle`.** ImPlot obsoleted the Set-next-style calls in 1.0
  and the vendored submodule is past that; the series color goes in `spec.LineColor` (§7.5).
- **The health page says where its numbers came from.** The engine fills the same health
  fields as it polls, so the table can read green before Check has run (§7.6).
- **The add-series combo is the one index held across frames.** Everything else is held by
  name (§7.3). It is a cursor rather than a selection — nothing is stored against it — so it
  is validated each frame instead of being carried as a name.

Settled at the CLI design prep (task 8):

- **Engine auto-stop** — `engine_start` takes a millisecond budget and the loop stops itself
  when it expires; `0` means no budget (§5.7). One parameter and one check, and it is what
  lets the CLI run the genuine engine instead of an imitation of it.
- **The CLI drives the real loop** — `run` and `write` are `engine_start` / `tick` /
  `engine_stop` under that budget (§6.4). Supersedes the task-4 item below. The CLI still
  looks fire-and-finish from outside: no signal handler, no daemon, every command
  terminates on its own.
- **The write gap closes itself** — with a tick loop in the CLI, `write` queues through the
  existing `engine_write_tag` and the first tick drains it (§6.5). No `plc_write_once`, one
  write path in the library, and the GUI's own write path gets tested in milestone 2.
- **The one-shots keep their job** — `plc_read_all` and `plc_health_check` stay, because
  their promise is *never writes*, which a bounded engine run cannot make (§5.8).
- **CLI grammar** — `plc <command> <project> [args...]`, positional, no flags, things
  addressed by name and never by index (§6.1). Closes "exact CLI flag grammar".
- **Project extension** — `.plcproj`, by convention; the CLI enforces nothing and the GUI's
  dialog defaults to it (§6.1, §7).
- **Exit codes** — `0` ok, `1` error, `2` health ran and found problems, mirroring
  `plc_health_check`'s own return convention (§6.1).

Settled while building the CLI (task 8b):

- **`plc_browse` and `project_value_count`** — two library calls the command set needed and
  the library did not have (§6.6). Both are small, and both existed only because a command
  would otherwise have had to reach past the library API.
- **The auto-stop check runs at the top of `engine_tick`**, before the pass rather than
  after it, so a run always ends on a committed tick with nothing left pending (§5.7).

Settled at design approval (task 4):

- **Tag identity** — the SQLite rowid is the ID; array indices are load-time only (§5.9).
- **Poll floor** — 10 ms minimum, `timeBeginPeriod(1)` at engine start (§5.7).
- **Tag types** — BOOL, INT, DINT, REAL in milestone 1. STRING deferred to Allen-Bradley.
- **Change detection** — library-side last-value map, exact compare, no deadband (§5.10).
- **CLI and the loop** — the CLI is fire-and-finish and uses the one-shot API; it never
  runs the tick loop and never writes values (§5.8). ***Superseded at task 8:*** it still
  looks fire-and-finish from outside, but `run` and `write` drive the real engine under an
  auto-stop budget (§6.4).
- **Schema column lists** — written out in §5.9.

Settled at design review (task 6):

- **Error reporting** — negative return plus `plc_last_error()` (§5.2).
- **Reconnect** — fixed 5 s retry inside the tick loop (§5.7).
- **Writes** — queued and drained at the top of each tick (§5.7).
- **Restart** — clears the last-value map, so every start writes a full snapshot (§5.7).
- **Health** — no device-level protocol slot; optional `tag_check`, falling back to a read.
  One bulk call returning a problem count, detail on the structs (§5.4, §5.8).
- **Deleting a tag** — cascades, taking its history with it (§5.9).
- **Creating over an existing file** — the CLI overwrites; the GUI's native dialog prompts
  (§3.4, §5.6).
- **`MAX_NAME`** — 512 (128 before 0.3.0, which cut long names), for Allen-Bradley symbolic paths (§5.3).
- **Clocks** — monotonic for scheduling, wall clock for row timestamps (§5.7).
- **Schema version / oversized files** — refuse both, loudly (§5.9).

Settled while building milestone 1 (task 7):

- **One poll in flight per device** — the protocol surface carries no request identity, so
  a device polls one group at a time, longest-overdue first (§5.4, §5.7). Found the hard
  way: two groups on one PLC deadlocked the second one pending forever.
- **`engine_start` returns the connected count** — a device that will not answer is a retry,
  not a failed start (§5.7).
- **The tick transaction opens lazily** — on the first changed value rather than buffering
  rows and flushing at the end. Same one commit per tick, less machinery (§5.7).
- **The poll-rate clamp lives in `project_add_group`** — the stored period is the honest
  one, and the message is left in the error buffer (§5.7).
- **`project_close` stops the engine** if it is running, rather than stranding its
  connections and whatever the protocol allocated behind them.
- **One-shot calls refuse to run while the engine runs**, with a 2 s poll timeout (§5.8).
- **A device that will not connect is one health problem**, and its tags stay unknown (§5.8).
- **`engine_write_tag` requires the engine running** — nothing else drains the queue — and
  requires the value's type to match the tag's. It is not the place to discover a type
  mismatch on the wire; that is still Allen-Bradley's problem.
- **The simulator holds 64 tags per device.** A 65th reads back `good = 0` rather than
  failing the whole poll.
- **`plc.h` is the type header**, and `project.h` / `engine.h` include it. A caller that
  only wants the structs includes `plc.h` alone; one that does something includes the two.

Raised by the implementation and still open. None of them block milestone 2:

- ~~**A pending group has no timeout inside the tick loop.**~~ **Settled at task 10b**
  (§12.10). `poll_begin` stamps a 2-second deadline and `poll_read` returns `-1` past it;
  the engine's step 5 gains the `-1` case and treats it as connection loss. Protocol-neutral,
  so it is not an Allen-Bradley detail.
- **Tags on a device that never connected log nothing at all** — not even a `good = 0` row.
  The bad rows come from the drop path, and a device that was never up never drops. A chart
  over that tag is empty rather than visibly bad.

**Settled 2026-12-24 (standards and trend tool pass):**

- **Connecting no longer blocks the tick loop.** Deferred at task 10c, when one dead device cost
  up to 9 s per tick and halved a healthy one's rows. Connecting is now a state machine moved
  one step per tick (§12.2). Measured with three misbehaving devices: longest tick 9 ms.
- **Protocol dispatch is a `switch`**, not a function pointer table (§5.4), per dev-standards.
- **A write reports what happened** (§5.7): done, refused with the PLC's reason, or dropped.
- **Time nobody recorded is a gap on the chart** (§5.7), not a flat line.
- **A stopped or paused chart can be moved over the whole history** (§7.5).
- **Connection serials differ each run.** Constant ones made a processor refuse a reconnect,
  or a second PC, until its old connection timed out.
- **The code was moved to dev-standards**; the differences left are listed in `CLAUDE.md`.
- **Numbers are drawn as lines from poll to poll**, bools as steps (§7.5). Owner's request.

**Settled 2026-12-24 (after the owner used 0.2.0 on a real processor):**

- **The trend app is called Suii** (推移, "change over time"), 0.5.0. The repo stays `plc-toolbox`; the
  command-line tool stays `plc.exe`; project files stay `.plcproj`.
- **The computer is kept awake while recording**, and time nobody recorded is a gap (§5.7). 0.5.0.
- **Curves are thinned by index lookups and kept between frames** (§7.5), so the length of a recording
  does not slow the polling. 0.5.0.
- **Configuration is edited in place** (§7.4, 0.4.0), under the same database id, so history and
  charts stay. This reverses the earlier add-and-delete-only decision, at the owner's request.
- **Studio's `\Program.Tag` is accepted** and translated when the request path is built (§12.6); the
  project keeps the name as typed.
- **No cards, margins or background around a page** (§7.3), at the owner's request.
- **A lane for each tag is the default chart** (§7.5), all moving through time together, with one
  time axis that stays put. One plot for everything is a button away.
- **Chart settings are on the right-click menu**, not on the page. No side panel on Charts.
- **The window follows Hanko and Matsuri** (§7.3): own title row, one flat toolbar, Record first,
  project and app name in the status bar, no folder path on screen.
- **Segoe UI instead of Matsuri's textbook font**: tag names need `1`, `l` and `I` to differ.
- **`MAX_CHART_TAGS` is 512**, was 64: every tag there can be, on a chart.
- **A name that is too long is refused**, never cut (§5.3). One too long for its connection makes
  that tag bad and leaves the others alone.

**Settled 2027-01-01 (what the repo is for):**

- **The repo holds all the owner's controls software**, not only what talks to a PLC (§13).
- **One-off tools live in `tools/`**, listed in `tools/README.md`. `enip-scan`, `abb-plc` and
  `enet-tool` moved there. Names, versions and release tags did not change.
- **The library is for every way of talking to a PLC**, being a device in its I/O tree included
  (§13.4). Dividing it by vendor waits for Siemens.

**Settled 2027-01-01 (the library under an app):**

- **One library, not two** (§5.1). The plan was to split it into a communications part and a project
  part. The linker already leaves out what an app does not use, so the headers were separated instead.
- **Apps use live tags** (§14): one call per pass of the app's loop, no thread, no waiting.
- **Writes are sent without waiting for the answer** (§5.4), by the engine too.
- **A write is never sent again after a reconnect** (§14.2).
- **No simulators in Python.** The library has a virtual PLC in C++ (§15), and each app ships its own
  simulator on it: a program for one purpose, not a general one with settings for everybody.

**Settled 2027-01-01 (the data logger):** in `datalogger-design.md`. D10 there has the routes not taken, and
which choices were ours to make and may change. The owner settled two more the same day: how long old
values are kept is a setting in the logger's file, and stopping the logger to change its setup is fine.

**Settled 2027-01-01 (the station):** Clear stays a plain bool. The PLC reads it and wipes the number, and the
station sees that on its next read. It is a test app; no `ClearNumber`.

**Settled 2027-01-02 (how the HMI screens get their values):** design 1. They connect to the data logger, which
sends every value to every screen once a second (`scada-service-design.md`). Design 2, a second service that reads
the SQLite file, is written down in `scada-design-2.md` in case we want to change; its code is under the git tag
`scada-design-2`.

**Settled 2027-01-02 (Suii has a folder of its own):** `gui/` and `cli/` at the root are now `tools/suii/gui/` and
`tools/suii/cli/`, and `plc.exe` is `suii-cli.exe`. They were at the root because the repo began as Suii alone. Older
entries here and in `tasks.md` have the old names.

**Settled 2027-01-02 (releases):** the toolbox is released as a whole, one zip and one version, never an app by itself.
How is in `CLAUDE.md`.

**Settled 2027-01-02 (PROFINET):** the library finds PROFINET devices, sets their name and address, blinks them and
reads their ports (`protocol-profinet.md`), and `tools/profinet-tool` is the app for it. Being a PROFINET device or a
controller is out: Windows is not on time for it. Finding was moved out of `tools/abb-plc`, which still can't change a
device: what changes one is a file of its own that it doesn't compile.
