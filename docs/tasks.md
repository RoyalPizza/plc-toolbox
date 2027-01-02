# PLC Toolbox — Task List

Sequential. Do them in order. Stop for human review where marked.
Requirements live in `docs/overview.md`, design in one doc per product
(`library-design.md`, `cli-design.md`, `gui-design.md`, `scada-design.md`,
`enet-tool-design.md`), and what was settled in `decisions.md`. `enet-tool` keeps its own
task list, `enet-tool-tasks.md`.

Status key: `[ ]` not started · `[~]` in progress · `[x]` done

---

## Setup

- [x] **1. Folder structure.**
  `docs/`, `library/{src,bin,obj,third-party}/`, `cli/{src,bin,obj}/`,
  `gui/{src,bin,obj,third-party}/`. Each product owns its own `third-party/` —
  SQLite under `library/`, Dear ImGui under `gui/`. The CLI has none.

- [x] **2. Project documentation under `docs/`.**
  One markdown file for requirements + design + technical notes (`design.md`), and a
  separate markdown file for this task list only (`tasks.md`).

- [x] **3. Git and AI environment.**
  - `git init`
  - A sensible `.gitignore`: `bin/`, `obj/`, build artifacts, IDE junk.
  - Root AI instructions (`CLAUDE.md` and/or skills) derived from the design doc:
    C-style C++, no CMake, batch/shell builds, simplicity, repo layout, milestones.
  - Explicit rule, stated plainly: **never add Claude or any AI as a git co-author.**

---

## Design review

- [x] **4. Pitch the library design for human review.**
  Types, file split, engine loop, SQLite schema, protocol function-pointer table,
  simulator behavior. Approved; `docs/library-design.md` §5 now carries the settled design and
  §10 lists what was decided.

- [x] **5. Empty-but-building environment.**
  - `build.bat` at the root plus one per product. MSVC, found via `vswhere`.
  - `library/bin/plc.lib` built by `lib`.
  - Stub `main` for `cli/` (`plc.exe`) and `gui/` (`suii.exe`).
  - SQLite 3.53.4 amalgamation vendored at `library/third-party/sqlite/`.
  - Dear ImGui submodule at `gui/third-party/imgui` (master, not docking), core plus the
    Win32 and DX11 backends compiling into the GUI exe.
  - Linux `.sh` still waiting. Windows first.

- [x] **6. Design review against the docs.**
  Twenty-three holes found: seven blockers, eight smaller gaps, three doc inconsistencies,
  five items noted for later. Every blocker was decided and folded into `design.md` — see
  §10, "Settled at design review (task 6)". The holes deliberately left open are listed in
  §10 and §11.

---

## Implementation

- [x] **7. Milestone 1 — library with the simulator only.**
  Project SQLite file, engine tick loop, CRUD while stopped, change-detect logging,
  health-check API, explicit tag types. No Allen-Bradley, no Siemens.
  Built to `library-design.md` §5. `library/src/` is now `plc.h/.cpp`, `protocol.h`, `sim.h/.cpp`,
  `project.h/.cpp`, `engine.h/.cpp`. Debug and release both compile clean at `/W4`.
  Eleven decisions the design did not cover are recorded in §10 under "Settled while
  building milestone 1", and three holes the implementation exposed are listed under the
  open items below it — the tick loop's missing poll timeout being the one that matters.

- [x] **8. Milestone 2 — CLI.**
  Implement it and use it to test the library. Fix the library as gaps appear.

  - [x] **8a. Design prep.** `cli-design.md` §6 is the settled CLI design; §10 records what was
    decided. The write gap turned out not to need a new API: giving `engine_start` an
    auto-stop budget (§5.7) lets the CLI drive the genuine engine loop in three lines, so
    `run` and `write` are real recording sessions that end on their own, and `write` queues
    through the existing `engine_write_tag`. Seventeen commands, positional grammar, things
    named never indexed, `.plcproj`, exit codes 0/1/2.
  - [x] **8b. Implement.** `cli/src/main.cpp` is the seventeen commands over a command
    table; the library gained `engine_start`'s auto-stop parameter, the text-to-type and
    name-to-index helpers, and two calls the command set turned out to need —
    `plc_browse` and `project_value_count` (§6.6). Debug and release both compile clean at
    `/W4`. Driven by hand against the simulator: config CRUD, cascade deletes, the poll-rate
    clamp, browse, read and health leaving no rows behind, a two-PLC recording run, history,
    and every error path. Confirming a write is the one thing that does not work, and it is
    the simulator's fault rather than the CLI's — see the open items below.

- [x] **9. Milestone 3 — GUI.**
  Dear ImGui app, once the CLI proves the library is useful. Tag page carrying both
  configuration and live values, charts page replaying stored history, run control, and
  the native file dialog for new/open. Chart CRUD lands here — it is not in milestone 1.

  - [x] **9a. Design prep.** `gui-design.md` §7 is the settled GUI design; §10 records what was
    decided. One window, and the main loop **is** the engine loop — pump, `engine_tick`,
    render only when ~16 ms has passed, present without vsync — so a 10 ms group polls at
    10 ms instead of being capped at the frame rate. Three pages (Tags, Charts, Health) plus
    a tree, a run control, and a status bar that is the only place errors go. Live values and
    chart series are read from SQLite every frame, deliberately, with the in-memory fallback
    written down and not taken. ImPlot is vendored as a second submodule for the charts.
    Chart series colors are a preset palette and chart resampling is a last-known-value hold
    drawn as stairs — the two deferred items milestone 3 owed. There was **no editing API** until 0.4.0:
    device, group, and tag configuration stays add-and-delete, since a tag under a new name is
    a new tag. The library calls the pages need are listed in §7.10 — chart CRUD, the bulk
    live-value read, and the resampled series — and whether chart CRUD works while recording
    is left for 9b to settle with the page in front of us.
    **STOP for human review.**
  - [x] **9b. Implement.** Build it against that design, fixing the library where gaps
    appear rather than working around them in the GUI. Three checkpoints, each of which
    compiles and runs before the next one starts.

    - [x] **9b-1. Library additions (§7.10).** `plc.h` gained `Chart`, `ChartTag`, the four
      chart limits and the eight-color palette; `project.cpp` gained chart loading and slicing,
      the six chart CRUD calls plus `project_find_chart`, `project_last_values`, and
      `project_series`. Debug and release both compile clean at `/W4`. Driven by a throwaway
      harness (55 checks, all passing): CRUD and reload round-trips, the interval and window
      clamps, palette colors, the cascade taking a charted tag's series with it, chart edits
      refused while recording, and `project_series` for gaps before the first row, held values
      across a flat tail, buffer limits, and unix-second times. `project_last_values` grew a
      `have[]` array over what §7.10 first listed — a never-logged tag is not a bad value, and
      §7.4 says why.
    - [x] **9b-2. Shell.** The ImPlot submodule compiles into `suii.exe` beside Dear ImGui;
      `gui/build.bat` builds both, drops the two demo files nothing opens, links `comdlg32`
      and `/SUBSYSTEM:WINDOWS`. `gui/src/` is now `main.cpp` (window, D3D11, the frame loop of
      §7.2, menu bar, run control, tab bar, status bar, the two dialogs), `ui.h`, and the
      three page files as placeholders for 9b-3. Debug and release both compile clean at
      `/W4`. Driven by hand against the simulator: opens a project from the command line and
      from the native Open dialog, records and stops from the run control, greys the whole
      File menu while recording, closes a project back to an empty window, and exits leaving
      no WAL behind. §7.2's claim measured rather than assumed — a 10 ms group recorded 133
      rows in 5.4 s under the GUI against the CLI's 128 in 5.0 s, so the group polls at 10 ms
      and is not capped at the frame rate. Six decisions the design did not cover are in
      §10 under "Settled while building the GUI shell".
    - [x] **9b-3. Pages.** `ui_tags.cpp` is the tree, the three detail panes, and the tag
      table with live values and the queued write; `ui_charts.cpp` is the chart list, the
      in-place editor, the palette-swatch series list, and the ImPlot stairs plot;
      `ui_health.cpp` is the Check button and the results table. `Ui` grew the in-progress
      edit fields §7.3 left as a placeholder. Debug and release both compile clean at `/W4`,
      and no library call was missing — §7.10 turned out to be the complete list.
      Driven by hand against the simulator, building a project from an empty file entirely
      through the GUI: add PLC, group, and tags; the poll-rate clamp reported rather than
      silently applied; delete with its cascade; live values with a never-logged tag showing
      a dash instead of a fault; a queued write and a rejected one landing in the status bar;
      chart create, series add with the palette, swatch cycling, in-place edit and Apply,
      a charted tag's series taken by the tag's own delete, the held-value stairs across the
      gap where recording had stopped, and the live plot while recording; health checking
      clean and leaving no rows behind. Nine decisions the design did not cover are in §10
      under "Settled while building the GUI pages" — the first of them closes the chart-CRUD
      question §7.5 had left for 9b.

---

## Later

- [~] **10. Allen-Bradley Ethernet/CIP.**
  Modern processors only — CompactLogix and ControlLogix. Adds a second entry to the
  protocol table beside the simulator; nothing above the protocol surface should change.

  - [x] **10a. Protocol reference.** `docs/protocol-ethernet-ip.md` — a standalone
    write-up of how the protocol itself works, sourced from Rockwell and ODVA
    documentation and the public specs. Not about our app; no mention of our types, our
    library, or how we would integrate it. The encapsulation layer (TCP 44818, the
    encapsulation header, `RegisterSession` / `UnRegisterSession`, `SendRRData` and
    `SendUnitData`), CIP above it (paths, classes, instances, attributes, service codes),
    connected versus unconnected messaging and the Forward Open that sets a connection up,
    the symbolic-segment tag addressing Logix uses, Read Tag / Write Tag and their
    fragmented variants, Multiple Service Packet for batching, the tag and template
    browse through the Symbol and Template objects, the CIP data types and their
    on-the-wire encodings, arrays, structures and UDTs, connection timing — RPI, the
    inactivity timeout, keepalives — and the CIP status and extended status codes.
    Byte-level layouts where a byte layout is the answer. Important links and reference
    material at the end.
    **STOP for human review.**

    Written. `docs/protocol-ethernet-ip.md` is seventeen sections: the four-layer stack and
    the little-endian rule with its one big-endian exception (§1), encapsulation — header,
    commands, status codes, `RegisterSession`, `SendRRData`/`SendUnitData`, CPF (§2), CIP —
    object model, message router request/reply, EPATH segment encoding, common services
    (§3), connected versus unconnected with `Unconnected_Send`, `Forward_Open`,
    `Large_Forward_Open` and `Forward_Close` laid out field by field (§4), Logix tag
    addressing including program scope, array members, and why there is no path segment for
    a bit (§5), port segments and worked route paths (§6), Read/Write Tag, their fragmented
    forms, and Read Modify Write (§7), arrays, structures, UDT alignment, and the Logix
    `STRING` (§8), Multiple Service Packet (§9), the Symbol and Template browse including
    the symbol type word and the `(size × 4) − 23` template read (§10), the data type table
    (§11), general, Connection Manager, and Logix `0xFF` status codes (§12), Identity and
    `ListIdentity` (§13), RPI, the watchdog, the two keepalive timers, and reconnection
    (§14), size limits and a complete byte-level connected Read Tag exchange (§15), the
    polling strategies the protocol allows with the packet arithmetic behind them (§16), and
    specs, Rockwell publications, open implementations, and Wireshark at the end (§17).
    Standalone as required — no mention of this project's types or how it would integrate.

    Three capability questions raised on review are answered up front in §1.1 and worked out
    where they belong. **Tag browse** is real and first-class: §10 opens by saying so, and
    tabulates what a browse yields (names, types, dimensions, element sizes, instance IDs,
    and full UDT layouts) against what it does not (§10.5 — descriptions, units, aliases,
    and any change notification). **The optimized addressing mode is real**: Symbol Instance
    Addressing, §5.6, now a full subsection — a 6-byte numeric path instead of the name,
    from firmware v21, sourced only from a browse, base tag only, and invalidated silently
    by a program download, which is a fallback story 10b has to own. **CIP is not
    optional** — EtherNet/IP *is* CIP, so §4 now separates explicit from implicit messaging
    in a table and says plainly that implicit (class 0/1, UDP 2222, cyclic, no service code,
    no tag names) is controller-to-I/O traffic and cannot do tag access at all. That is the
    thing SCADA clients skip; the CIP object model underneath is unavoidable.

    Four things the write-up surfaced that 10b will have to settle: a `RegisterSession`
    that succeeds proves only the Ethernet module is alive, not the processor, so a
    connectivity check has to reach at least `Forward_Open` (§14.3); nothing in the stack
    recovers partially, so any failure at any layer means rebuilding from the TCP connect
    (§14.3); a Multiple Service Packet is bounded by the size of the *reply*, which is not
    known until it arrives, so batching cannot be sized off the requests alone (§9); and
    named tag access is polled — there is no subscription or exception reporting for tags,
    so change detection stays the client's job (§16).
  - [x] **10b. Design prep.** A new `design.md` section: how that protocol becomes a
    second entry in our protocol table. Which of the two messaging styles we use, what
    lives in a device's connection state, how a tag's name maps to a request path, how a
    group's tags batch into a packet, how CIP types map onto our tag types and what
    happens on a declared/actual mismatch, what browse returns, and how connect, timeout,
    and reconnect behave against a real device — including the poll timeout the tick loop
    still lacks. `decisions.md` §10 records what was decided. No code.
    **STOP for human review.**

    `library-design.md` §12 is the settled Allen-Bradley design; §10 records what was decided. It
    lands at the end of the file rather than beside §5–§7 because §10 is referenced by number
    from `CLAUDE.md`, `tasks.md`, and throughout `design.md` — renumbering four sections for a
    tidier contents page is not worth it, and §5.4 points forward instead.

    Three scope answers drive the rest. **Atomic tags only** (§12.1): a tag's address is a
    symbolic path resolving to one atomic value, so the Template Object, member offsets,
    nested walks, and `STRING` all disappear — the largest single deletion in the milestone.
    **`192.168.1.10/1/0`** as the address grammar with a bare IP defaulting to `/1/0`
    (§12.3), one string and no schema change. **No hardware**, so §12.13 splits the
    verification: byte-level checks against the reference's worked frames and a `cpppo`
    software target now, a real processor later.

    Then: connected class-3 via `Large_Forward_Open` with a standard-open fallback (§12.4);
    symbolic addressing rather than Symbol Instance Addressing, declined with reasons (§12.4);
    `AbState` on `Plc.state`, two fixed buffers, no allocation in the poll path (§12.5); the
    path builder, where `Program:` needs no special case (§12.6); Multiple Service Packet
    batching where one `poll_begin` may span several round trips through `poll_read`
    returning `0` (§12.7); the type table, lossless widening accepted and everything else a
    mismatch with no coercion ever (§12.8); browse returning atomic controller-scope scalars
    with the skipped count reported rather than dropped (§12.9); connect, the poll timeout,
    reconnect, and keepalive (§12.10); writes (§12.11); and health unchanged (§12.12).

    Four items closed that had been open for milestones: type coercion (open since task 4),
    the tick loop's poll timeout (task 7), confirming a write (task 8), and 10a's warning that
    a Multiple Service Packet cannot be sized off its requests — which turns out not to apply
    here, because every tag carries a declared type and atomic scope caps a member reply at
    eight bytes, so both directions are sized before sending and the fragmented services are
    never needed (§12.7).

    **One surface change, asked and approved at the stop.** §5.4 gains a nullable
    `int (*idle)(Plc *plc)` so an idle connection can be kept alive past the target's session
    inactivity timeout (§12.10). Task 10 says nothing above the protocol surface should
    change, and this is a change *to* the surface — one pointer and one `if` in the tick loop
    — so it was put to review rather than assumed. The rejected alternative was to drop it and
    document that poll periods above about a minute churn the connection, which for a 5-minute
    trend group means a `good = 0` row and a reconnect every cycle.
  - [x] **10c. Implement.** Build it against that section, fixing the library where gaps
    appear rather than working around them in the protocol file. No Allen-Bradley hardware is
    available, so this splits (§12.13): the byte-level harness and the `cpppo` software target
    can be done now, and a final pass against a real processor stays open until one exists.

    **Written.** `library/src/` gained `net.h/.cpp` (the socket layer §5.1 deferred until
    something needed it — blocking connect with our own `select` timeout, then non-blocking,
    `TCP_NODELAY`) and `abcip.h/.cpp` (~1100 lines: encapsulation, CIP, address and tag-path
    builders, the type table, Multiple Service Packet batching, browse, write, idle). The
    protocol table's `abcip` row is filled in and `Protocol` gained the approved `idle`
    entry. Debug and release both compile clean at `/W4`, and all three products link — the
    `#pragma comment(lib, "ws2_32")` in `net.cpp` propagates, so no build script changed.

    **Two library fixes, not workarounds.** The engine's write drain called `write` on any
    connected device including one with a group in flight, so a write's reply would have been
    read as the pending poll's — it now skips a busy device and keeps the request queued
    (§5.7 step 1). And the poll timeout §12.10 designed turned out to need no engine change:
    step 5 already routes `poll_read`'s `-1` into `drop_plc`. Both are in §10 under
    "Settled while building the Allen-Bradley protocol".

    **Verified so far.** A throwaway harness (91 checks, all passing) covers what §12.13 said
    it could: tag paths against the worked encodings of the protocol reference §5, including
    the pad byte, multi-dimension indices, index widening at 255 and 65535, `Program:` needing
    no special case, and eight rejection cases; address parsing including the two-hop
    extended-link-address form and seven rejections; the whole §12.8 type matrix both
    directions, with structures and `STRING` confirmed to reject rather than slip through as a
    plausible integer; value decoding including sign extension, unsigned widening, and that a
    mismatch leaves `good = 0` rather than coercing; and the complete Read Tag request of the
    reference §15.2, byte for byte. Separately, through the CLI: the simulator still records
    exactly as before (no regression from the engine changes), and the `abcip` failure paths
    report properly — malformed addresses caught at connect with the reason in `health_text`,
    a refused connection named, and tags left `HEALTH_UNKNOWN` rather than bad.

    **One error found in the protocol reference and corrected.** §4.2 said the T→O connection
    ID from a Forward Open reply is the one to send on. It is the **O→T** ID: a connection ID
    names one direction and the sender labels a packet with the direction it is sending in.
    Sending on the T→O ID opens cleanly and then answers nothing, which is a bad way to find
    out. The reference now says which and why.

    **One real hole, measured, and deferred by decision.** A connect attempt blocks the tick
    loop. `Protocol.connect` has no "still trying" answer, so it waits: the TCP connect,
    `RegisterSession`, and the Forward Open (twice, on the fallback path) are sequential, which
    is up to **9 s in one `engine_tick` call** for a device that accepts TCP then goes quiet,
    and ~2 s for one that refuses — against a fixed 5 s retry. A simulated PLC on a 50 ms group
    wrote 54 rows in 10 s alone and **27 with one dead `abcip` device beside it**. Half the
    loop, from a device that is not there. `abcip_write` blocks the same way in tick step 1,
    though it only ever runs against a device that is answering; the polling path is genuinely
    non-blocking as §5.4 intends. Reviewed and left as written — §10 carries the measurement,
    the per-step breakdown, and the three ways out.

    **The `cpppo` software target was declined at review** (§12.13). It is not a Logix, so a
    green result against it would have read as more assurance than it was. Milestone 4 is
    verified by the harness and the CLI runs above, and by nothing else.

    **What remains is the pass against a real processor**, which no amount of work on this
    machine can substitute for. Tracked in the deferred list below rather than folded into
    "done": Forward Open negotiation and the large-to-standard fallback, real status and
    extended-status codes, browse against a real tag database and the §12.9 filters, real
    packet-size limits and the multi-packet path, and the timeout and reconnect behavior of a
    genuine device are all still unverified.

  - [ ] **10d. Hardware pass with `abprobe`.** A read-only probe, `test/abprobe/` (`abprobe.exe`), run once
    against a real processor: a 1756-L8x GuardLogix in slot 0. Configured by
    `abprobe.ini` beside the exe; writes `abprobe-<date>-<time>.log` beside it, with every step,
    every value, and a hex dump of every packet. Covers the §12.13 hardware list: ListIdentity,
    connect and the Forward Open fallback, the processor's identity, a raw unfiltered symbol
    listing (controller and every program) against the library's browse, the ini's tags read raw
    and through the library, every browsed tag through the batched read, deliberate failures
    (missing tag, wrong type, array bounds, program scope, a structure), a timed poll loop, an
    idle period on the NOP keepalive, and disconnect/reconnect cycles.
    **It never writes.** It does not reference the write entry (its build script refuses a source
    that does), and the packet trace stops the program before any request whose CIP service is
    not a read leaves the machine. Built with the static runtime (`/MT`) so the exe runs on a
    machine with no Visual C++ runtime.
    Two library additions for it, both diagnostic: `net_set_trace` in `net.hpp` (off by default) and
    `abcip_request` in `abcip.h` (one connected request, blocking).
    Smoke-tested against a throwaway fake target only, to prove the probe's own code paths --
    which, like `cpppo`, says nothing about the protocol. **Next: bring the log back and go
    through it.**

- [ ] **11. Siemens S7.**

  - [ ] **11a. Protocol reference.** `docs/protocol-s7.md` — a standalone write-up of how
    the protocol itself works, sourced from Siemens documentation and the public
    reverse-engineering work (Snap7, Wireshark's S7comm dissector, and the rest). Not
    about our app. The stack underneath it — TCP 102, TPKT, and the COTP connection
    request with its TSAP addressing — the S7comm PDU above that (header, parameter, and
    data sections, job and ack-data message types), the Setup Communication negotiation
    and the PDU size it settles on, Read Var and Write Var with their item lists and
    address specifications, the memory areas and how DB, I, Q, M, T, and C are addressed
    down to the bit, the S7 data types and their on-the-wire encodings, the item return
    codes, what changes on S7-1200/1500 with optimized blocks and the extended protocol,
    and which families each variant reaches. Byte-level layouts where a byte layout is the
    answer. Important links and reference material at the end.
    **STOP for human review.**
  - [ ] **11b. Design prep.** A new `library-design.md` section: how that protocol becomes a third
    entry in our protocol table. Addressing — an S7 address is a byte offset, not a name,
    so say what a tag's identity is here — what lives in a device's connection state, how
    a group's tags batch into one PDU and what the negotiated PDU size does to that, how
    S7 types map onto our tag types, whether a browse is possible at all and what it
    returns if not, and connect, timeout, and reconnect behavior. Note where S7 does not
    fit the protocol surface Allen-Bradley shaped and settle it here rather than in the
    code. `decisions.md` §10 records what was decided. No code.
    **STOP for human review.**
  - [ ] **11c. Implement.** Build it against that section, fixing the library where gaps
    appear rather than working around them in the protocol file. Driven by hand against a
    real processor.

- [ ] **12. Linux build.**
  `.sh` scripts mirroring the `.bat` ones, GCC instead of MSVC, plus the BSD-socket and
  file-dialog halves of the platform-specific code.

- [ ] **13. One repo for all the PLC apps.** `overview.md` §13.
  - [x] **13a. Combine.** `scada-toolbox` copied in as `scada/`, `plc-enet-tool` as
    `enet-tool/`, without history. Their submodules re-registered at the root at the same
    commits. The top-level `build.bat` builds both; a full debug build passes.
    Moved into `D:\royal-git\plc-toolbox`; first commit `20632dd` pushed, and a fresh clone
    builds. The Allen-Bradley protocol name was settled as `abcip` (was `ab-cip` in code).
    Loose ends, none blocking:
    - [x] Commit the `abcip` rename and the handoff-to-tasks move.
    - [ ] Delete `D:\local-git\plc-toolbox\docs` when satisfied. It is all that is left of
      the old checkout, and holds nothing the root `docs/` lacks.
    - [ ] Recreate the root `plc-toolbox.10x` editor workspace, if wanted. It was lost
      before the move.
  - [x] **13a-2. Bring in `enip-scan`.** Merged from the `controls-tools` repo with its history
    and `enip-scan-v*` tags. The top-level `build.bat` builds it. Its tasks stay in
    `tools/enip-scan/TASKS.md`.
  - [x] **13a-3. One-off tools under `tools/`.** `enip-scan`, `abb-plc` and `enet-tool` moved there,
    listed in `tools/README.md`.
  - [x] **13b, 13c. Split the library.** Done by separating the headers; it stays one library
    (`library-design.md` §5.1). An app that records nothing links no SQLite.
  - [x] **13c-2. Live tags.** `live.hpp` (§14), for apps with a screen, and `test/station` on it.
    Not tried on a real processor yet.
  - [x] **13c-3. Virtual PLC.** `vplc.hpp` (§15), tested by `test/vplc`. The library tests, the station
    and `test/plcspeed` each have a simulator on it; `fake_logix.py` is gone.
  - [x] **13c-5. Bulk reading.** `bulk.hpp` (§16): by symbol ID, UDTs taken apart, program changes
    noticed. Tested by `test/bulk`.
  - [x] **13c-6. Data logger.** `scada/data-logger`, `datalogger-design.md`.
  - [x] **13c-7. Checking the library on site.** `test/plccheck`: lists, then reads picked tags two
    ways and compares them, with a report and every byte. Against virtual PLCs so far.
  - [ ] **13c-4. All of it on a real processor.** The steps are in `handoff.md`.
  - [ ] **13d. Tag tool.** A new small app: connect, browse, read, write. On live tags
    (§14).
  - [ ] **13e. One copy of EtherNet/IP.** `enet-tool` uses the library's CIP code instead
    of its own. **STOP for human review** before deleting either copy.
  - [ ] **13f. SCADA on the library.** `scada/` gets its tag values through the library.

---

## Deferred decisions

Still open. None of them block milestone 1:

- Exact engine naming.
- Retention or downsampling for `tag_values`, if row counts become a problem.
- A per-tag deadband for REAL change detection, if exact compare proves too noisy.
- ~~What per-frame querying costs.~~ Measured 2026-12-24: two days of history cost 500 ms a tag per
  frame. Fixed in 0.5.0 (`gui-design.md` §7.5).
- **Exact peaks when zoomed far out.** A fast-moving number's highs and lows are approximate there
  (§7.5). Exact ones need the lowest and highest value of each minute or so, stored while recording.
- **`abcip` on a real processor.** On 2026-12-24 it connected to one, and the health check read
  every configured tag: bools, a module's input and output members, and a program-scoped member.
  Long recordings, writes, browse and reconnecting are still unproven on hardware (§12.13).
- **Three ways to find MSVC.** `setup_msvc.bat`, `scada/build_config.bat`, and inline code
  in `tools/enet-tool/build.bat` (`overview.md` §13.3). They should become one. Deferred by the
  human, 2026-10-19.
- **dev-standards in `scada/` and `tools/enet-tool/`.** The library, CLI, GUI and tests were moved to
  it on 2026-12-24; those two were not.
- ~~Browse in the GUI.~~ *Load tags* and suggestions while typing (`gui-design.md` §7.4, 2027-01-02). Not
  tried on a real processor yet. Still open there: one BOOL of a BOOL array, and 64-bit numbers, which
  Suii can not trend.
- **Pasting a list of tags.** One name at a time goes into the box; a copied column does not become
  several tags.
- **Charts can only be changed while stopped** (`gui-design.md` §7.5). Choosing tags or settings
  means a gap in the recording.
- **Lane order** is the order of tag names; there is no way to change it.
- **The health check blocks the window** while it runs, up to a few seconds per dead device.

Closed at task 10b (`library-design.md` §12, recorded in §10):

- ~~Type coercion on a declared/actual type mismatch.~~ Lossless widening accepted,
  everything else a mismatch with `good = 0` and both types named. Nothing is ever coerced
  (§12.8).
- ~~A poll timeout inside the tick loop.~~ A 2-second deadline stamped at `poll_begin`,
  `poll_read` returning `-1` past it, and the engine treating that as connection loss
  (§12.10). Protocol-neutral, so S7 inherits it.
- ~~Confirming a write.~~ Write Tag returns a CIP status, so success means the processor
  took the value (§12.11). Unanswerable against the simulator and still open there.

Opened at task 10b, all deliberately not blocking: whole-structure reads and the Template
Object, Symbol Instance Addressing, program-scoped browse, listing arrays in a browse,
validating a device address at add time, and writing a bit inside an integer. Each is in
`decisions.md` §10 with the reason it was declined and the condition that would reopen it.

`docs/decisions.md` §10 is the full record of what was settled and when — task 4 for the
schema and identity decisions, task 6 for error handling, reconnect, writes, health, task 7
for what building milestone 1 exposed, task 8 for the CLI and the engine's auto-stop, task 9
for the GUI, ImPlot, and the two chart questions that had been deferred to it, 9b-2 and
9b-3 for what building the shell and the pages exposed, and task 10b for the Allen-Bradley
design and the three long-open items it closed.
