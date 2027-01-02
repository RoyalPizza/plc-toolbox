# PLC Toolbox — Library Design

The static library: types, protocol table, engine, project storage, Allen-Bradley.

Section numbers are shared across the design docs, so a reference like §5.4 always means one place: §1–4, §9, §13 `overview.md` · §5, §8, §11, §12, §14, §15, §16 `library-design.md` · §6 `cli-design.md` · §7 `gui-design.md` · §10 `decisions.md`. `[proto §n]` is `protocol-ethernet-ip.md`.

---

## 5. Design — Library

The library is the whole product. The CLI and GUI are thin shells over it. What the GUI
needs to show is what the library must expose.

### 5.1 File split

Flat, under `library/src/`.

| File | Contents |
| --- | --- |
| `plc.hpp` / `.cpp` | The types, enums and limits everything shares: `Plc`, `Tag`, `Value`. Clocks, error buffer, value compare, value to and from text. |
| `project.hpp` / `.cpp` | `Project`, `Group` and `Chart`. SQLite: create, open, schema, config CRUD, value insert, history queries. |
| `engine.hpp` / `.cpp` | Start, tick, stop. Connection ownership. Change detection. Also the one-shot `plc_read_all`, `plc_browse` and `plc_health_check` (§5.8). |
| `live.hpp` / `.cpp` | Live tags for an app with a screen (§14). |
| `protocol.hpp` / `.cpp` | The surface every protocol shares (§5.4), as one `switch` per operation. |
| `sim.hpp` / `.cpp` | Simulated PLC. |
| `abcip.hpp` / `.cpp` | Allen-Bradley (§12). |
| `bulk.hpp` / `.cpp` | Reading a great many tags, for a data logger (§16). |
| `vplc.hpp` / `.cpp` | The virtual PLC (§15). |
| `net.hpp` / `.cpp` | Sockets. Besides it, only `vplc.cpp` includes the platform's socket headers, for UDP discovery. |
| `log.hpp` / `.cpp` | Messages to stderr and a log file; results to stdout. |
| `utf8.hpp` / `.cpp` | UTF-8 to and from Windows' UTF-16, at the edges only. |
| `version.hpp` | The version of library, CLI and GUI together. |

It is one library with two halves. `project` and `engine` are for recording and need SQLite; the rest
knows nothing about them. The linker takes only what an app uses, so one that records nothing carries
no SQLite. Keep it so: nothing outside `project` and `engine` may include `project.hpp`.

### 5.2 Error reporting

Every fallible function returns an `int`: zero or a count on success, negative on failure.
The explanation goes into one static buffer, fetched with `plc_last_error()`.

```c
const char *plc_last_error(void);
void        plc_set_error(const char *fmt, ...);   // library side
```

```c
if (project_open(&project, argv[1]) < 0) {
    printf("error: %s\n", plc_last_error());
    return 1;
}
```

One buffer is safe because the engine is single-threaded. No error enum — it could not
carry the sqlite message, the offending tag name, or the path — and no error out-parameter
hanging off the end of every signature in the library.

### 5.3 Core types

```c
enum { TAG_BOOL, TAG_INT, TAG_DINT, TAG_REAL, TAG_TYPE_COUNT };
enum { PROTO_SIM, PROTO_ABCIP, PROTO_S7, PROTO_COUNT };
enum { HEALTH_UNKNOWN, HEALTH_GOOD, HEALTH_BAD };

#define MAX_PLCS        8
#define MAX_GROUPS      64
#define MAX_TAGS        512
#define MAX_NAME        512
#define MAX_ADDRESS     128
#define MAX_WRITE_QUEUE 32

struct Value {
    unsigned char type;
    unsigned char good;
    int32_t       i;      // BOOL (0/1), INT, DINT
    float         f;      // REAL
};

struct Plc {
    int  id;                        // sqlite rowid
    char name[MAX_NAME];
    int  protocol;
    char address[MAX_ADDRESS];
    // runtime
    int     connected;
    int     sock;
    void   *state;                  // protocol-owned, freed by disconnect
    int64_t retry_at_ms;            // next reconnect attempt while disconnected
    int     health;
    char    health_text[MAX_NAME];
};

struct Group {
    int  id, plc_index;
    char name[MAX_NAME];
    int  period_ms;
    // runtime
    int     first_tag, tag_count;   // this group's slice of Project.tags
    int64_t next_due_ms;
    int     pending;
};

struct Tag {
    int  id, group_index;
    char name[MAX_NAME];
    unsigned char type;
    // runtime
    Value last;
    int   have_last;
    int   health;
};

struct WriteRequest {
    int   tag_index;
    Value value;
};

struct Project {
    sqlite3 *db;
    char     path[260];
    int   plc_count;    Plc   plcs[MAX_PLCS];
    int   group_count;  Group groups[MAX_GROUPS];
    int   tag_count;    Tag   tags[MAX_TAGS];
    int   running;
    int   write_count;  WriteRequest write_queue[MAX_WRITE_QUEUE];
};
```

`Value` is a plain 12-byte struct with no union — one less thing to misread in a debugger,
and printing it is a `switch`. **STRING is deferred**; it arrives with Allen-Bradley, where
real string tags exist and their shape is known.

Tags are stored sorted by group, so a group's tags are a contiguous slice:
`&p->tags[g->first_tag]`, `g->tag_count`, both filled in at load. The tick loop never
searches and never allocates.

`MAX_NAME` is 512 because Allen-Bradley symbolic paths
(`Program:MainProgram.MyUDT.Member[3]`) get long: 40 characters a level, several levels deep.
CIP itself stops at 510 bytes of path. A longer name is refused, never cut. The file stores
names as plain text, so the limit can change without touching project files.

### 5.4 Protocol surface

Real and simulated PLCs present the **same** surface. A protocol is selected per device by
its configured type. Each operation is one function in `protocol.cpp` that switches on it — no
virtual classes, no function pointers, no registration.

`protocol_connect_begin` and `protocol_connect_poll` return `1` connected, `0` still trying,
`-1` failed. `protocol_poll_begin` fires a request; `protocol_poll_read` returns `0` not ready,
`1` filled, `-1` the connection is no good. Neither waits, which is what lets one thread hold
several PLCs. Writing is split the same way: `protocol_write_begin` sends, `protocol_write_poll`
returns `0` not yet, `1` written. `protocol_write` does both and waits, for the one-shots; the engine and
live tags never do. A write
tells a refusal (`WRITE_REFUSED`, the connection is fine) from a
broken connection (`WRITE_BROKEN`). `protocol_idle` keeps an idle connection alive (§12.10).

A protocol with no code yet fails with a plain message, and `protocol_is_supported` says so in
advance, so nothing offers it.

**One request in flight per device.** Nothing in a request or its answer says which group
it belonged to, so a second `poll_begin` on a device with one already outstanding cannot be
told apart from the first. The engine therefore polls at most one group per PLC at a time
(§5.7), which is also how a real CIP or S7 connection behaves. The concurrency this surface
buys is across devices, not across the groups of one device.

There is deliberately **no device-level health operation**: device health is whether connecting
worked. Tag health is whether reading the tag worked.

### 5.5 Simulator

Per-PLC `state` is a small struct: a seeded xorshift RNG and up to 64 `{ name, Value }`
entries, created on first touch.

- `connect` always succeeds. `disconnect` frees the state.
- `browse` returns a hardcoded set: `SimBool0..3`, `SimInt0..3`, `SimReal0..3`.
- `poll_begin` marks ready; `poll_read` returns `1` immediately.
- Per tag per poll, a 1-in-4 chance of change. Bools flip. Numerics take a fresh value from
  a hardcoded per-type range.
- `write` stores into the entry, so a read-back shows what was written until the RNG changes
  it again.

Deliberately dumb. It exists to exercise the engine, storage, CLI, and charts.

### 5.6 Project API

What the CLI and GUI actually call. Configuration calls require `p->running == 0`; each one
commits its change and reloads the in-memory arrays in the same transaction.

```c
// Lifecycle
int  project_create(Project *p, const char *path);  // overwrites an existing file
int  project_open  (Project *p, const char *path);
void project_close (Project *p);

// Configuration -- stopped only. Adds return the new array index, or negative.
int  project_add_plc     (Project *p, const char *name, int protocol, const char *address);
int  project_add_group   (Project *p, int plc_index, const char *name, int period_ms);
int  project_add_tag     (Project *p, int group_index, const char *name, int type);
int  project_update_plc  (Project *p, int plc_index, const char *name, int protocol, const char *address);
int  project_update_group(Project *p, int group_index, const char *name, int period_ms);
int  project_update_tag  (Project *p, int tag_index, const char *name, int type);   // ids, history and charts stay
int  project_delete_plc  (Project *p, int plc_index);
int  project_delete_group(Project *p, int group_index);
int  project_delete_tag  (Project *p, int tag_index);
int  project_reload      (Project *p);              // re-read config into the arrays

// History
int  project_last_value(Project *p, int tag_index, Value *out);
int  project_history   (Project *p, int tag_index, int64_t from_ms, int64_t to_ms,
                        int64_t *times, Value *values, int max);
```

**Array indices do not survive a configuration change.** Every add, update and delete rebuilds the
arrays, so an index held across one is meaningless. Callers re-find what they need by name
or by id. The rowid is the thing that is stable, not the index (§5.9).

`project_create` **overwrites** an existing file. The GUI never hits that case because it
creates projects through the platform's native save dialog, which does its own overwrite
prompt; the CLI does it without asking, so a mistyped path destroys a project.

Chart CRUD is not in milestone 1. It arrives with the GUI, and its calls are listed in
§7.10 along with the editing and chart-series calls milestone 3 adds.

### 5.7 Engine loop

```c
int  engine_start    (Project *p);   // begin connecting, prime next_due, clear last values
void engine_stop_after(Project *p, int budget_ms);
void engine_tick     (Project *p);   // one pass
void engine_stop     (Project *p);   // disconnect all
int  engine_write_tag(Project *p, int tag_index, Value v);   // queues, does not block
```

Each tick:

1. `now = monotonic_ms()`.
2. Drain the write queue: for each request, call the protocol's `write` on a connected PLC.
3. Move every connect in progress one step, and begin one for any PLC where `!connected &&
   now >= retry_at_ms`. On failure, `retry_at_ms = now + 5000`.
4. For each **PLC** with nothing in flight, pick its due group with the smallest
   `next_due_ms` and call `poll_begin` on that group's tag slice, setting `pending`. One
   request per device at a time (§5.4); taking the longest-overdue group first keeps a
   10 ms group from starving a 1 s one when ticks run long.
5. For each group with `pending`: call `poll_read` into a scratch `Value` array. On `1`,
   compare each result against `tag.last`, write a row for every tag that differs, clear
   `pending`, and advance `next_due_ms += period_ms` — clamped to `now + period_ms` if it
   has fallen behind.
6. The tick's rows are **one transaction**: it opens on the first changed value and commits
   at the end of the tick, so a tick costs one commit however many rows it produced, and
   none at all when nothing moved.
7. If nothing was due, sleep 1 ms.

No thread per PLC. No worker pool. One loop, one pass, obvious ordering.

`engine_start` **does not wait for the PLCs**. It returns 0, and the ticks finish the
connecting; `engine_connected_count` and `engine_connecting_count` say how far that is. Only a
structural problem — no project open, already running, no PLCs configured — is a failure.

**Events.** What the engine has to tell a person — a PLC lost or back, a write done or refused,
a file it cannot write to — goes in `Project.event_text`, and `event_count` goes up. The CLI
prints them and the GUI's status bar shows the newest.

**Auto-stop.** `engine_stop_after` makes the loop stop itself, which is how the CLI runs the
real loop with no Ctrl-C handler (§6.5):

```c
engine_start(&project);
engine_stop_after(&project, 5000);
while (project.running)
    engine_tick(&project);
```

The engine behaves exactly as it always does for those five seconds — same connections,
same change detection, same per-tick transaction, same restart snapshot. Nothing about the
loop is special-cased for a bounded run; it simply stops at the end.

**Writes** go through the queue rather than straight to the socket, so the loop stays the
only thing touching a connection. `engine_write_tag` appends and returns; the write happens
at the top of the next tick. A full queue is an error, not a stall. Writing a tag *value* is
not a configuration edit, so it is allowed while running — that is most of the point of a
tag-testing tool. The CLI writes through this same queue, running the loop under an
auto-stop budget for as long as it takes to drain (§6.5) — there is one write path in the
library, not one per caller.

**Reconnect.** A PLC whose connection drops is marked disconnected, its tags take one
`good = 0` row, and the loop retries the connect every 5 seconds. Other PLCs keep polling
throughout. Never reconnect per poll; never dispose a healthy socket before stop.

**Two clocks.** Scheduling uses a monotonic millisecond clock, so it is immune to the system
clock moving. Rows are stamped with the wall clock, because a trend has to line up with what
a human saw. A wall-clock jump — NTP correction, DST — can therefore write rows out of
order. Accepted; charts sort by time.

**Restart writes a full snapshot.** `engine_start` clears `have_last` on every tag, so the
first poll after starting writes a row for every tag whether or not it moved. That is
intended: a chart then has a real point at the moment recording began, and a gap in the
history reads as a gap rather than a flat line drawn across it. The gap itself is two rows per
tag: `engine_stop` repeats each good value at the last tick, and the next `engine_start` ends it
there with a `good = 0` row.

**Sleep and lost time.** While recording, Windows is asked not to put the computer to sleep (the screen
may still turn off). Closing a laptop's lid sleeps it anyway. So when more than 5 seconds pass between
two ticks, every held value is ended where the ticks stopped, and the chart shows a gap.

**Not a number.** A REAL that is NaN is stored as a good row with neither column filled, because SQLite
has no NaN. It reads back as NaN; it and infinity draw as gaps.

**Timing.** `engine_start` calls `timeBeginPeriod(1)` on Windows so the 1 ms idle sleep is
real rather than the default ~15 ms; `engine_stop` gives it back. Group periods below
**10 ms** are clamped to 10 and the clamp is reported, so nobody configures 1 ms and
believes it. Sub-10 ms rates are not achievable over TCP to a real PLC. The clamp happens
in `project_add_group`, not at start, so the stored period is the one that will actually be
used; the explanation is left in `plc_last_error()` for a caller that wants to print it,
and the add itself still succeeds.

Connections are **persistent**: one TCP connection per real PLC, opened at start and held
until stop.

### 5.8 One-shot operations

`read` and `health` must be able to answer a question **without recording anything**, since
the history a chart replays belongs to the engine alone. They need a bounded path that
starts up, does one thing, and disposes.

This is a different promise from the engine's auto-stop (§5.7), not a second way to do the
same job: a bounded engine run is a real recording session that happens to end, while these
two connect, look, and leave no trace.

```c
int plc_read_all    (Project *p, Value *out, int max);
int plc_health_check(Project *p);
int plc_browse      (Project *p, int plc_index, char names[][MAX_NAME],
                     unsigned char *types, int max);
```

Both use the same protocol functions the engine does: for each PLC connect, for each group
`poll_begin`, spin on `poll_read` with a **2 second** timeout, then disconnect. Bounded,
returns, done — no engine state, no persistent connections, no reconnect retries. Both
refuse to run while the engine is running, since a second connection to a device the engine
already holds answers a question nobody asked; read the live values out of the project
instead.

`plc_read_all` fills `out[i]` for `p->tags[i]`, and returns how many it filled.

`plc_browse` asks one device what tags it has and returns how many names it filled. It adds
nothing to the project — the caller copies across the names it wants — so a browse never
changes the configuration behind anybody's back. It is here rather than left to the caller
because calling the protocol functions to connect a device by hand is exactly the kind of thing
a thin shell should not be doing.

`plc_health_check` is the whole §3.3 requirement in one call. It connects to every PLC and
checks every tag — via `tag_check` where the protocol offers one, otherwise by reading it —
and returns the **number of problems found**, zero meaning everything is healthy. The detail
lands on the structs as it goes: `Plc.health` and `Plc.health_text` per device, `Tag.health`
per tag. The count answers "is this project OK"; the structs answer "which one is wrong",
which is the question anybody actually has next.

A device that will not connect counts as **one** problem and its tags stay
`HEALTH_UNKNOWN` — they were never checked, and calling them bad would bury the one real
fault under a tag-shaped pile of unknowns.

Both are **diagnostic and never write**. The engine remains the only writer, so a health
check cannot pollute the history a chart replays. That guarantee is the entire reason they
exist alongside a bounded engine run.

### 5.9 Project storage

One SQLite file per project. Opened with:

```sql
PRAGMA journal_mode = WAL;
PRAGMA foreign_keys = ON;
PRAGMA synchronous  = NORMAL;
```

Schema:

```sql
CREATE TABLE plcs (
  id       INTEGER PRIMARY KEY,
  name     TEXT NOT NULL UNIQUE,
  protocol INTEGER NOT NULL,
  address  TEXT NOT NULL);

CREATE TABLE groups (
  id        INTEGER PRIMARY KEY,
  plc_id    INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,
  name      TEXT NOT NULL,
  period_ms INTEGER NOT NULL,
  UNIQUE(plc_id, name));

CREATE TABLE tags (
  id       INTEGER PRIMARY KEY,
  group_id INTEGER NOT NULL REFERENCES groups(id) ON DELETE CASCADE,
  name     TEXT NOT NULL,
  type     INTEGER NOT NULL,
  UNIQUE(group_id, name));

CREATE TABLE tag_values (
  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
  t      INTEGER NOT NULL,          -- unix milliseconds, UTC, wall clock
  good   INTEGER NOT NULL,
  i      INTEGER,
  f      REAL);
CREATE INDEX tag_values_tag_t ON tag_values(tag_id, t);

CREATE TABLE charts (
  id          INTEGER PRIMARY KEY,
  name        TEXT NOT NULL UNIQUE,
  window_ms   INTEGER NOT NULL,
  interval_ms INTEGER NOT NULL,
  y_auto      INTEGER NOT NULL,
  y_min REAL, y_max REAL);

CREATE TABLE chart_tags (
  chart_id INTEGER NOT NULL REFERENCES charts(id) ON DELETE CASCADE,
  tag_id   INTEGER NOT NULL REFERENCES tags(id)   ON DELETE CASCADE,
  color    INTEGER NOT NULL,        -- 0xRRGGBB
  PRIMARY KEY (chart_id, tag_id));

CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT);   -- schema_version
```

The table is `tag_values` because `values` is a SQL keyword.

**Live value** is the most recent stored row:
`SELECT good, i, f FROM tag_values WHERE tag_id = ? ORDER BY t DESC LIMIT 1`.

**Identity.** The SQLite rowid **is** the tag ID, and it is what `tag_values` references.
Array indices are a load-time convenience only, rebuilt whenever configuration changes —
they shift when a row is deleted and are never persisted. No GUIDs.

**Schema version.** `meta.schema_version` is `1`. `project_open` refuses anything else with
a clear message. No migration machinery in milestone 1.

**Too big to load.** A file holding more PLCs, groups, or tags than the fixed arrays can
take fails on open, naming what overflowed. It is never silently truncated — a project that
half-loads would log a subset of its tags and look like it was working.

**Health is not persisted.** It is a runtime property, reported through the API.

**Writers:** the engine is the **only** writer. The GUI and CLI read. WAL permits concurrent
readers alongside the single writer. Nothing stops two processes each running an engine on
the same file; sqlite's locking keeps that from corrupting anything, but the two histories
interleave. Not addressed in milestone 1 — a known hole.

**Config edits** happen only while stopped, and adds/deletes are committed in the same
transaction as the config change. Together with `ON DELETE CASCADE`, value rows never orphan.

**Deleting a tag deletes its history.** That is the cascade doing what it says. A tag with a
month of trend behind it disappears along with the trend, and nothing asks first.

### 5.10 Change detection

The engine keeps the last-known value for each tag in memory and writes a row into
`tag_values` **only when the value differs**:

```c
changed = (v.i != last.i) || (v.f != last.f) || (v.good != last.good);
```

Exact compare, no deadband. A drifting analog writes a row on every poll — that is an
accepted cost for milestone 1. If row counts turn out ugly, a deadband gets added later with
real numbers behind it. SQLite has no stored procedures, so change detection lives in the
library, not in the database.

Quality participates in the compare, so a PLC dropping writes **one** `good = 0` row per tag
on the transition rather than one per poll for as long as it is down.

---

## 8. Technical notes

**Build.** `setup_msvc.bat` at the repo root finds the MSVC toolset with `vswhere` and
calls `vcvars64.bat`, then sets the shared flags: `PLC_CFLAGS` for our own C++ (`/W4`),
`PLC_CFLAGS_TP` and `PLC_CFLAGS_C` for third-party C++ and C (`/W0` — their warnings are
not ours), and `PLC_LDFLAGS`. It takes `debug` or `release`, defaulting to debug.

`lib` produces `library/obj/plc.lib`. The CLI and GUI compile their own sources and link
that archive. Each product has its own `.bat` script that works standalone; the root
`build.bat` sets the toolchain up once and calls all three in order, so `vcvars64` runs
once rather than three times. Object files land in each product's `obj/`, binaries in
`bin/`. Everything is recompiled every build — the tree is small enough that incremental
logic would cost more than it saves — and stale objects are deleted first because `lib`
and `link` glob `obj\*.obj`.

Nothing in the build shells out to another build system. Dear ImGui ships no build system
of its own by design: its sources compile straight into the GUI executable, backends
included. ImPlot is the same shape and is compiled the same way, with the same `/W0`
third-party flags (§7.1), and the GUI links `comdlg32.lib` for the native file dialog
(§7.8).

**SQLite.** Vendored as the amalgamation (`sqlite3.c` / `sqlite3.h` / `sqlite3ext.h`)
under `library/third-party/sqlite/`, currently 3.53.4. Compiled with
`SQLITE_THREADSAFE=0` — the engine is a single-threaded tick loop, so the mutexes are
pure overhead. Compiled straight into the static library. WAL mode is required
for the one-writer / many-readers arrangement. Project files live on local disk — SQLite
on a network filesystem is not supported.

**Sockets.** Winsock on Windows, BSD sockets on Linux. Non-blocking, so the tick loop
never stalls on a slow or dead PLC. The platform difference is small enough to handle
with a few `#ifdef`s rather than an abstraction layer.

**Allen-Bradley (later).** EtherNet/IP / CIP tag access against modern processors
(ControlLogix / CompactLogix class). Register a session, open a connection, read and
write tags by symbolic name. The research task produces how-it-works notes plus reference
links before any implementation.

**Siemens (later).** S7 communication has no public specification; the protocol is known
only through reverse-engineering. Research first, then implement.

**Retention.** Not addressed in milestone 1. If row counts explode, retention or
downsampling is added later.

---

## 11. Out of scope for milestone 1

- Allen-Bradley and Siemens protocol implementations.
- Dear ImGui feature work beyond getting the submodule compiling in an empty GUI exe.
- Multi-threaded pollers.
- SQLite on a network filesystem.
- A full SCADA alarm/historian product.
- Schema migrations. `project_open` refuses anything but version 1.
- Guarding against two processes running an engine on the same file (§5.9).
- Retention. If row counts explode, downsampling is a later problem.
- Automated tests. The CLI is the test harness, and it is driven by hand.

---

## 12. Design — Allen-Bradley EtherNet/IP

Milestone 4. How the protocol described in `docs/protocol-ethernet-ip.md` becomes the second
entry in the table of §5.4. That document is the reference for anything on the wire; this
one is only about the choices, and it cites the reference by section as `[proto §n]`.

This section sits at the end rather than beside §5–§7 because §10 is referenced by number
from `CLAUDE.md`, from `tasks.md`, and from a dozen places in this file. Renumbering four
sections to gain a tidier table of contents is not worth it. §5.4 points here.

### 12.1 Scope

**Atomic tags only.** A tag's address is a symbolic path that resolves to one atomic value:
`Pump1_Speed`, `Motor.Speed`, `Temps[4]`, `Program:MainProgram.Flow`. Reading a structure
member by path returns that member's atomic type, so nothing here needs the Template
Object, member offsets, nested template walks, or the `STRING` structure.

That is the single largest scope decision in this milestone, and it deletes most of the
work: `[proto §10.4]` alone is a member array, a name blob, a `;`-terminated vendor string,
a nested walk, and a byte-offset unpacker, and it drags `STRING` in behind it because a
`STRING` is a structure.

What it costs: a UDT cannot be read in one request and then split apart locally. Reading
six members of one structure is six tags and six entries in the batch rather than one read.
At the scale this project targets — 2–3 PLCs, tens of tags (§1) — that trade is obviously
right. It would be the wrong trade for a tool reading two hundred members of one structure.

Also out of milestone 4, all recorded in §10 as deferred rather than refused:

- **Whole-structure reads and the Template Object.** Above.
- **Symbol Instance Addressing** `[proto §5.6]`. See §12.4.
- **Program-scoped tag enumeration.** See §12.9. Program-scoped tags can be *read* — they
  are just a symbolic path — they are simply not listed by browse.
- **Bit-within-a-word access.** `MyDint.3` is a Studio 5000 convenience, not a wire address
  `[proto §5.5]`. A standalone `BOOL` tag and a `BOOL` array element both work normally.

### 12.2 Where it lands

| File | Contents |
| --- | --- |
| `abcip.hpp` / `.cpp` | The whole protocol: encapsulation, CIP, path building, batching, type mapping. |
| `net.hpp` / `.cpp` | The socket layer. Winsock now, BSD at task 12. |

`net.*` is deliberately thin: begin a connect, ask whether it is done, send, receive what is
there, close. Connecting is a state machine in `abcip.cpp` — TCP, `RegisterSession`, large
Forward Open, standard Forward Open if that is refused, ready — moved one step per tick, so a
dead device costs the others nothing.

### 12.3 The device address

`Plc.address` carries an IP and a CIP route path in one string:

```
192.168.1.10                  bare IP, defaults to /1/0
192.168.1.10/1/0              explicit: backplane, slot 0
192.168.1.10/1/3              ControlLogix, processor in slot 3
192.168.1.10/1/2/2/192.168.1.20/1/0    two hops [proto §6.2]
```

The text after the IP is a slash-separated list of route path elements, alternating port and
link address, encoded exactly as `[proto §6.1]` describes — one byte per element, or the
extended-link-address form when an element is not a single byte, which is what makes the
embedded IP in the two-hop example work.

A bare IP means `/1/0`, because that is right for every CompactLogix and for a ControlLogix
with the processor in slot 0. TCP port is always 44818 and is not configurable; nothing
puts a Logix processor on another port.

**Parsed at connect, not at add.** `project_add_plc` is protocol-agnostic and stays that
way; teaching it each protocol's address grammar is exactly the scattering §2 forbids. A
malformed address therefore fails the connect with a plain message — `bad address
"192.168.1.10/1/": route path ends mid-element` — and the device goes onto the ordinary
5-second retry (§5.7) where it will keep failing with the same message until it is fixed.
The message reaches the user through `Plc.health_text` and the status bar (§7.7), which is
where a connect failure already surfaces. Validating at add would be a nicer experience and
is a cheap thing to add later; it is not worth a protocol-shaped hole in the project API now.

### 12.4 Messaging style: connected class 3, symbolic addressing

**Connected, class 3, via `Large_Forward_Open`** `[proto §4.2]`, falling back to a standard
`Forward_Open` if the large one is refused. Unconnected messaging is used only for the
Forward Open and Forward Close themselves, which have no choice `[proto §4]`.

Why connected: the payload ceiling is ~4000 bytes instead of ~504, per-message overhead is
two bytes of sequence count instead of a repeated route path, and a Logix processor has few
unconnected message buffers that a poller can starve `[proto §4]`.

Why the fallback rather than just picking one: the splitting logic in §12.7 has to exist
regardless, so a smaller connection is only slower, never broken. The fallback is a retry of
the same call with different parameters, which is worth having for older firmware and for
routing through an older bridge module `[proto §15.1]`.

Parameters:

| Field | Value | Why |
| --- | --- | --- |
| Connection size | 4000, then 500 on retry | `[proto §16.2]` |
| O→T and T→O RPI | 1,000,000 µs | Not a schedule for class 3; only feeds the watchdog `[proto §14.1]` |
| Connection timeout multiplier | 7 (×512) | 512 s watchdog — far longer than any poll period |
| Transport type/trigger | `0xA3` | Server, application-triggered, class 3 |
| Connection path | route path, then `20 02 24 01` | `[proto §4.2]` |
| Originator vendor ID / serial | Vendor fixed, serial different each run | A processor holds an abandoned connection for minutes and refuses the same IDs again `0x0100` |
| Connection serial number | Incrementing per open | Reuse while a connection is live returns `0x0100` |

**Symbolic addressing, not Symbol Instance Addressing.** The optimized mode `[proto §5.6]`
replaces a tag name with a 6-byte numeric ID and buys roughly 2.4× more tags per packet. It
is declined for milestone 4 on three grounds:

1. At tens of tags, one Large Forward Open packet holds the whole group either way. The
   optimization buys nothing at this scale — it matters at hundreds of tags.
2. It requires a browse at connect to obtain the IDs, turning a browse from a thing the user
   asks for into a mandatory step on every connect.
3. Instance IDs are silently invalidated by a program download, with no notification and a
   real possibility of reading the wrong tag's value. Handling that correctly means a
   re-browse path, a fallback to symbolic, and treating `0x04`/`0x05` as "re-browse" rather
   than "no such tag" — a meaningful amount of machinery guarding against a failure mode
   symbolic addressing simply does not have.

A tag name is also the durable identity this project already assumes: §5.3 sizes `MAX_NAME`
at 512 precisely so a symbolic path fits, and §7.4 states that a tag under a new name is a
new tag. Symbolic addressing agrees with that; instance IDs would sit underneath it as a
second, weaker identity. Recorded in §10 as deferred, with the note that the reason to
revisit is tag count, not correctness.

### 12.5 Connection state

Hung off `Plc.state`, allocated by `connect`, freed by `disconnect`, exactly as §5.4
specifies. `Plc.sock` holds the TCP socket it already holds.

```c
#define AB_MAX_PACKET  4004        /* Large Forward Open ceiling plus CPF overhead */
#define AB_MAX_ROUTE   32          /* route path bytes; 16 words is a deep chassis */

struct AbState {
    /* session and connection */
    uint32_t session;              /* from RegisterSession        [proto §2.4] */
    uint32_t conn_id_to;           /* what we send on             [proto §4.2] */
    uint32_t conn_id_ot;
    uint16_t conn_serial;
    uint16_t seq;                  /* connection sequence count   [proto §2.7] */
    int      max_packet;           /* what Forward Open granted */

    /* route, parsed once at connect */
    unsigned char route[AB_MAX_ROUTE];
    int           route_len;

    /* the poll in flight */
    int      first_tag, tag_count; /* the whole group poll_begin was given */
    int      sent_upto;            /* tags already covered by completed packets */
    int      batch_first, batch_count;  /* the packet on the wire right now */
    int64_t  deadline_ms;
    int      awaiting;             /* 1 = a reply is outstanding */

    unsigned char tx[AB_MAX_PACKET];  int tx_len;
    unsigned char rx[AB_MAX_PACKET];  int rx_len;
};
```

`results[]` holds the poll's values until the whole group is done, so a multi-packet poll
does not depend on the caller handing `poll_read` the same output buffer every time. With
it, one `AbState` is about 16 KB — 8 KB of packet buffers, 6 KB of results, 2 KB of member
mapping — so eight connected devices cost about 130 KB. It is a `calloc` per connected
device and a `free` on disconnect; nothing is allocated on the poll path itself, which is
what §5.7's "never allocates" is actually about.

`sent_upto`, `batch_first` and `batch_count` are what let one `poll_begin` become several
round trips — see §12.7.

### 12.6 A tag name becomes a request path

`Tag.name` **is** the symbolic path. The builder walks it once per request:

| In the name | On the wire | Reference |
| --- | --- | --- |
| A component between dots | `91 <len> <chars> [pad]` | `[proto §3.3]` |
| `[n]`, n ≤ 255 | `28 <n>` | `[proto §5.3]` |
| `[n]`, n ≤ 65535 | `29 00 <UINT>` | |
| `[n]`, larger | `2A 00 <UDINT>` | |
| `[a,b]` or `[a,b,c]` | One member segment per index, in order | |
| `Program:MainProgram` | Nothing special — a component containing a colon | `[proto §5.4]` |
| `\MainProgram.Tag` | Sent as `Program:MainProgram`, then `Tag` | |

`\Program.Tag` is how Studio 5000 shows a program's tag. It is only display: the controller knows the
program as `Program:<name>`. The name is kept as it was typed and translated here, so names copied
from Studio work.

`Program:` needing no special case is worth noticing: it is literally a symbolic segment
whose text contains a colon, so the generic component encoder already handles it.

`Motor.Speed` becomes two symbolic segments; `Temps[4]` becomes one symbolic segment and one
member segment; `Program:Main.Line[2].Speed` becomes symbolic, symbolic, member, symbolic.

The path is built into `tx` directly while composing the request — there is no separate path
object and no cache. The request path size field holds 255 words `[proto §15.1]`, so a path past
510 bytes is refused, and so is one that will not fit the connection even alone.

A name the builder cannot parse — unbalanced brackets, an empty component, a non-numeric
index — fails **that tag**, not the group: its `Value` comes back `good = 0` and it is
skipped in the batch. One mistyped tag must not stop the other nineteen from logging.

### 12.7 A group becomes one or more packets

A group's tags are already a contiguous slice (§5.3), and `poll_begin` receives the whole
slice. It batches them with Multiple Service Packet `[proto §9]`.

**Packing.** Walk the slice, adding tags until the next one would overflow either budget:

- *Request*: 6 bytes of MSP service and path, 2 of count, then per tag 2 bytes of offset
  plus 1 service + 1 path size + the path + 2 element count.
- *Reply*: 2 bytes of count, then per tag 2 bytes of offset plus 4 of reply header, 2 of
  type code, and the value.

**The reply budget is computable here, which `[proto §9]` warns it generally is not.** That
warning is about a client that does not know what it is asking for. This one does: every tag
carries a declared type (§5.3), so the reply size of each member is known before the request
is sent. The declared type can turn out to be wrong — §12.8 — but a wrong atomic type is at
most 4 bytes off, and the budget is checked against `max_packet` with slack. Atomic-only
scope is doing real work here: the largest possible member reply is 8 bytes, so no single
tag can ever fail to fit, which is why the fragmented services `[proto §7.2]` are not needed
at all.

**Several packets per `poll_begin`.** If the slice does not fit in one packet, `poll_begin`
sends the first batch and sets `sent_upto`. `poll_read` returns `0` while a reply is
outstanding; when one lands it fills that batch's slice of `out`, advances `sent_upto`, and
either sends the next batch and returns `0` again, or returns `1` when the slice is done.

The surface in §5.4 already permits this — `poll_read` returning `0` for not-ready is
exactly the hook — and the engine needs no change. It also means a group whose tags cannot
be read in one round trip costs several ticks rather than blocking, which is the behavior
§5.4 was designed for.

**Per-member status.** Each embedded reply carries its own general status `[proto §9]`, so
a tag that fails — bad name, wrong type, does not exist — comes back `good = 0` while the
rest of the batch fills normally. The outer status is parsed but not trusted: firmware
varies on whether it reports `0x1E`, so every member is checked regardless.

### 12.8 CIP types onto our four

`Value` has four types (§5.3). The reply carries the actual CIP type on every read
`[proto §7.1]`, so a mismatch is detected every poll, for free.

**Rule: a lossless widening is accepted silently; anything else is a mismatch.** A tag
declared `DINT` that is really a `SINT` reads correctly and is not worth an error. A tag
declared `DINT` that is really a `REAL` is a genuine configuration mistake and must say so.

| CIP type | Accepted for | |
| --- | --- | --- |
| `0xC1` BOOL | `TAG_BOOL` | also `0x01C1` to `0x07C1`: which bit of its byte |
| `0xC2` SINT | `TAG_INT`, `TAG_DINT` | widening |
| `0xC3` INT | `TAG_INT`, `TAG_DINT` | widening |
| `0xC4` DINT | `TAG_DINT` | |
| `0xC6` USINT | `TAG_INT`, `TAG_DINT` | widening |
| `0xC7` UINT | `TAG_DINT` | widening; will not fit `TAG_INT` |
| `0xCA` REAL | `TAG_REAL` | |
| `0xD1` BYTE | `TAG_INT`, `TAG_DINT` | bit string, read as an integer |
| `0xD2` WORD | `TAG_DINT` | |
| `0xD3` DWORD | `TAG_DINT` | |
| anything else | — | mismatch |

"Anything else" is `LINT`, `ULINT`, `UDINT`, `LREAL`, `LWORD`, the time and date types, and
every structure (`A0 02 …`) — including a `STRING` tag and any UDT read whole, which is how
§12.1's scope decision shows up at runtime. `UDINT` is a mismatch rather than a widening
because an unsigned 32-bit value does not fit `TAG_DINT`'s signed 32 bits.

**On mismatch:** that tag's `Value` is `good = 0` and `Tag.health` becomes `HEALTH_BAD`, with
the explanation naming both types — `Pump1_Speed: declared DINT, PLC reports REAL`. The
group is unaffected. A `good = 0` row is written by the ordinary change-detection path
(§5.10), which is the same thing a dropped device produces, so a chart shows a visible bad
patch rather than a flat line. Nothing is coerced, ever: silently turning a `REAL` into a
`DINT` would put a plausible wrong number on a trend, which is worse than a gap.

This settles the "type coercion" item that has been open in §10 since task 4.

`BOOL` is read as a full byte, `0x00` or non-zero `[proto §11.1]`, and normalised to
`Value.i` of 0 or 1 so change detection and the GUI see what they already expect.

### 12.9 What browse returns

`plc_browse` (§5.8) runs the Symbol Object enumeration `[proto §10.1]`: `Get Instance
Attribute List` for attributes 1 and 2, paged, continuing from the last instance ID plus one
while the status is `0x06`.

It returns **atomic, non-array, controller-scope tags**, with their `TAG_*` type from the
mapping in §12.8. Filtered out `[proto §10.2]`:

| Skipped | Why |
| --- | --- |
| Structures — type bit 15 set | Out of scope (§12.1). Members can still be typed by hand. |
| Arrays — type bits 14–13 non-zero | The bare name is not a readable address, and enumerating elements would flood `max`. |
| Names beginning `__`, or with type bit 12 set | Rockwell internal. |
| `Program:` entries | Those are programs, not tags (§12.1). |
| Types outside the §12.8 table | Nothing useful could be done with the name. |

The skipped count is reported through `plc_last_error()` rather than dropped —
`browse: 47 tags listed, 112 skipped (89 structures, 20 arrays, 3 unsupported types)` — so
a browse that returns a third of a controller does not look like the whole of it. If the
controller has more listable tags than `max`, browse fills `max`, says so the same way, and
returns `max`.

Arrays are the one filter worth second-guessing. `Temps` as a name is not readable and
`Temps[0]`…`Temps[99]` would exhaust `max` on one tag, so neither listing it plainly nor
expanding it is right. Reporting the count in the skip message is the honest middle, and a
user who wants `Temps[4]` types it. A later improvement — listing the base name with its
dimensions as a hint the user completes — is noted in §10.

Program-scoped enumeration is deferred (§12.1). It is one more nested loop `[proto §10.3]`,
not hard, but it multiplies round trips against a bounded `max` and controller scope is
enough to prove the protocol works. Recorded in §10.

### 12.10 Connect, timeout, reconnect

**Connect** is three steps, all of which must succeed:

1. TCP connect to port 44818, 3-second timeout.
2. `RegisterSession` `[proto §2.4]`.
3. `Large_Forward_Open`, then `Forward_Open` on failure `[proto §4.2]`.

Step 3 is not optional, and this matters. A TCP connect and a `RegisterSession` that both
succeed prove only that the **Ethernet module** is alive; if the processor is missing,
faulted, or in a different slot than the address claims, that surfaces at the Forward Open
and nowhere earlier `[proto §14.3]`. A connect that stopped after step 2 would report a
healthy device that cannot read a single tag. `Plc.connected` therefore means all three
steps passed, which makes §5.4's "device health is whether `connect` succeeded" true for a
real device.

**Disconnect** sends `Forward_Close` then `UnRegisterSession`, then closes the socket. Both
are best-effort — a failure is ignored, since the socket close achieves the same thing — but
the Forward Close is worth attempting: a Logix processor has a bounded connection pool, and
connections left open sit there until their watchdog expires `[proto §4.3]`.

It waits up to half a second for the answer, so it is for stopping and for the one-shots. Inside a
loop a connection that went wrong is dropped with `protocol_drop`: the Forward Close is sent when the
connection still works, and nothing is waited for.

**The poll timeout** — the item open in §10 since task 7, which §5.7 has never had.

Every packet of a poll gets `deadline_ms = now + 2000` when it is sent; a poll of many packets may
take longer than that. `poll_read` checks it before anything else, the answer included, and returns
`-1` when it has passed. So an answer picked up late, after the computer slept or the loop was held
up, is never given out as a fresh value. The 2 seconds matches the one-shot spin already
specified in §5.8, so there is one timeout number in the library, not two.

The engine's step 5 (§5.7) needs no change at all, which this section originally assumed it
would. It already routes a `-1` from `poll_read` into `drop_plc` — bad rows for every tag in
the group, disconnect, `retry_at_ms = now + 5000` — because task 7 wrote that path for a
protocol that reports a read failure. A timeout is a read failure, so it arrives at exactly
the right place on its own. Milestone 4 supplies the deadline; the engine already had the
recovery.

Treating a poll timeout as a **connection loss** rather than a failed group is deliberate.
On a class-3 connection a missing reply does not mean the request failed; it means a reply
may still arrive, and it would then be matched against the next request's sequence count
`[proto §2.7]`. Rebuilding is the only clean recovery, and the existing 5-second retry path
already does exactly that. The alternative — resynchronising on the sequence count — is more
code guarding a case that a rebuild handles correctly.

This change is protocol-neutral and lives in the engine, so it applies to S7 later. The
simulator's `poll_read` never returns `-1`, so nothing in milestone 1 behaves differently.

**Reconnect** is the existing 5-second retry (§5.7), and it rebuilds from the TCP connect
every time. Nothing partial is reusable: a session handle is void on a new TCP connection
and a connection ID is void in a new session `[proto §14.3]`. Symbolic addressing means
there is nothing cached across a reconnect to invalidate — which is the second payoff of
§12.4's decision, after the one about program downloads.

**Keepalive, and the one surface change.** Two timers can kill an idle connection: the CIP
watchdog, which §12.4 sets to 512 s, and the target's encapsulation session inactivity
timeout, which is a device-side setting commonly around 120 s and not ours to control
`[proto §14.2]`. Ordinary polling resets both. A project whose only group has a long period
would drop between polls and log a spurious bad row on every cycle.

The fix needs a hook the surface does not have, because the engine calls into a protocol
only when a group is due. §5.4 gains one nullable entry:

```c
int (*idle)(Plc *plc);   /* optional, may be null — nothing is due for this device */
```

The engine calls it in step 4 for a connected PLC with nothing in flight and no group due.
`abcip` sends an encapsulation `NOP` `[proto §2.2]` if 30 seconds have passed since the last
traffic; the simulator leaves it null; S7 gets the same option for free later.

**Raised at the 10b review and approved.** Task 10 says "nothing above the protocol surface
should change", and this is a change *to* the surface — one nullable pointer and one `if` in
the tick loop, but a change, so it was put to the human rather than assumed. The alternative
considered and rejected was to leave it out and document that poll periods above about a
minute churn the connection: a trending tool plausibly has a 5-minute group, and that group
would write a `good = 0` row for every tag and reconnect on every cycle, forever.

### 12.11 Writes

`write_begin` sends one Write Tag `[proto §7.3]` on the connection — a single request, not
batched — and `write_poll` looks for its answer, for up to 2 seconds. Writes come off the queue one at a time (§5.7) and are rare enough that batching
them would be machinery without a customer.

The type code is built from the tag's declared type using §12.8's table in reverse:
`TAG_BOOL` → `0xC1`, `TAG_INT` → `0xC3`, `TAG_DINT` → `0xC4`, `TAG_REAL` → `0xCA`. A
declared type that does not match the tag returns `0xFF` with extended status `0x2107`
`[proto §12.3]`, which is reported as the mismatch it is.

**This closes the "confirming a write" item** open in §10 since task 8. Against the
simulator a write could not be confirmed, because the simulator moves tags on its own one
poll in four and the read-back usually disagreed for unrelated reasons (§6.5). A real
protocol answers directly: Write Tag returns a CIP status, and success means the processor
took the value. The CLI's read-back becomes a genuine confirmation rather than noise, and
`write` returning 0 means something for the first time.

Writing a bit inside an integer is not supported (§12.1). Read Modify Write `[proto §7.5]`
exists and is the correct mechanism, but the tag model has no notion of a bit within a word,
and inventing one for this would reach up out of the protocol file into `Tag` and the two
front ends — exactly the scattering §2 forbids. A standalone `BOOL` and a `BOOL` array
element both write normally.

### 12.12 Health check

Unchanged, and that is the point. `tag_check` stays **null** for Allen-Bradley: CIP offers no
"does this tag exist" service short of reading it, so §5.8's existing fallback — read the tag
— is already the right answer and no new code appears. Device health is `connect` succeeding,
which per §12.10 now genuinely proves the processor is reachable rather than just its
Ethernet module.

### 12.13 Verifying this without a processor

There is no Allen-Bradley hardware on hand, so 10c cannot be driven the way milestones 1–3
were. What can and cannot be checked:

**Checkable now, in a throwaway harness like the one 9b-1 used:**

- Path building. Feed names, compare bytes against the worked encodings in `[proto §5]`.
- Frame encoding. `RegisterSession`, `Forward_Open`, and a connected Read Tag compared byte
  for byte against `[proto §15.2]`, which exists in the reference for exactly this purpose.
- Reply parsing. Canned replies in, `Value`s out, including the variable additional-status
  offset that `[proto §3.2]` warns about.
- The type mapping table, both directions, including every mismatch case.
- Batch packing arithmetic — that the packer's own size prediction matches the bytes it then
  emits, at boundaries either side of `max_packet`.
- Address parsing, including the two-hop and extended-link-address forms.

**A software target was considered and declined.** `cpppo` can serve named tags over
EtherNet/IP (`python -m cpppo.server.enip`), which would have driven the socket layer, the
encapsulation framing, and `RegisterSession` over a genuine socket. It was put to review at
task 10c and turned down: it is **not** a Logix, so its browse, its status codes and its
packet limits would not match a processor, and if it does not implement Forward Open the way
one does the run proves only that TCP and the session layer work. A green result against it
would have looked like more assurance than it was, which is the wrong thing for a protocol
file to carry. Milestone 4 is therefore verified by the harness above and by nothing else,
and says so.

Since 2027-01-01 the library has a virtual PLC of its own (§15), and the tests run against that. The
same caution holds: it was written from the same reading of the protocol as this driver, so a mistake
in that reading passes.

**Not checkable until there is hardware:** Forward Open negotiation and the large-to-standard
fallback, real status and extended-status codes, browse against a real tag database and the
filters in §12.9, real packet-size limits and the multi-packet path, and the timeout and
reconnect behavior of a genuine device.

So 10c is finished to the limit of what a machine with no PLC on it can show, and the pass
against a real processor stays genuinely open — tracked in §10 and in `tasks.md`, not quietly
folded into "done". Until that pass happens, every claim about this protocol file is a claim
about its encoders, not about its behavior against Rockwell hardware.

---

## 14. Design — Live tags

`live.hpp`. What an app with a screen uses: an operator station, a test app. A few tags on one PLC,
what changed since the last look, and writes that report back. Recording is the engine's job (§5.7);
tens of thousands of tags is a third style, not designed yet.

### 14.1 The loop

The app calls `live_tick` once per pass of its own loop, about every 10 ms. It never waits. It moves the
connection along, takes an answer if one has arrived, sends the next request if one is due, and leaves
what happened in `live.events`. The app reads that array before the next tick. There is no thread and no
callback: the app's flow is a `switch` it can step through.

| Event | When |
| --- | --- |
| `LIVE_CONNECTED` | The PLC is there. Values follow with the first poll. |
| `LIVE_CONNECT_FAILED` | It is not. Said once; it keeps trying every 5 seconds. |
| `LIVE_LOST` | The connection dropped. Every tag then changes to a bad value. |
| `LIVE_CHANGED` | A tag's value or quality changed. |
| `LIVE_WRITTEN`, `LIVE_WRITE_FAILED` | What became of a write. |

A connection carries one request at a time (§5.4). Writes go first, in order, then the poll when it is
due. A finished write makes the next poll due at once, so the screen shows its effect.

### 14.2 Writes and lost connections

A button pressed while the PLC was away must not act when it comes back. So `live_write` is refused
without a connection, and everything still queued fails when the connection drops. Nothing is sent
again by itself. A write that was sent and never answered fails as **not confirmed**: it may have
landed, and only the app knows whether that matters.

### 14.3 What it leaves to the app

What a value means, whether a state should be written again after a reconnect, and heartbeats. The
station (`test/station`) does all three and is the example to copy.

---

## 15. Design — Virtual PLC

`vplc.hpp`. A server that speaks EtherNet/IP as a Logix processor does, on TCP 44818. An app connects to
it exactly as to a real one, with nothing in the app that knows the difference.

### 15.1 Simulators are programs

The library gives the PLC and its tags. What the PLC *does* is different for every app: one watches a
heartbeat, another answers a clear. So each app ships its own simulator, a small program for that one
purpose, with the PLC's side written as plain code between ticks, the way a processor scans its ladder:

```c
while (running)
{
    vplc_tick(plc);             // takes clients and answers them; never waits
    ... vplc_get, vplc_set ...  // the PLC's program
    net_sleep(1);
}
```

One program may hold several PLCs, each on a loopback address of its own. They share nothing.

| Simulator | For | Addresses |
| --- | --- | --- |
| `test/library/src/sim` (`library-sim`) | The library tests, and Suii's stress mode | 127.0.0.21 to .24 |
| `test/station/src/plc` (`station-plc`) | The station | 127.0.0.25 |
| `test/plcspeed/src/sim` (`plcspeed-sim`) | The speed test | 127.0.0.31 to .34 |
| `test/plccheck/src/sim` (`plccheck-sim`) | The check of the library against a real PLC; its tests take .45 to .49 | 127.0.0.41 to .44 |

There are no simulators in Python.

### 15.2 What it answers

Sessions, ListIdentity, Forward Open large and small, Forward Close, Read and Write Tag, the Multiple
Service Packet, and the symbol list for browsing. It holds abandoned connections until they time out
and runs out of them, as a processor does. For tests it can go silent, go quiet after so many requests,
refuse a large connection, and drop its clients.

### 15.3 What it does not do

- It is not proof. It agrees with our reading of `[proto]`, and a real processor may not.
- It is not as slow as a processor. Its speed says nothing.
- No arrays of two or three dimensions, no I/O connections (being in the I/O tree), no other slot than 0.

The simulated protocol `PROTO_SIM` (§5.5) is something else: made-up values inside the app, with no
network at all. Suii keeps it for trying the app out.

---

## 16. Design — Bulk reading

`bulk.hpp`, for programs that poll a great many tags all day: the data logger
(`datalogger-design.md`). It gives the values; what they mean is the caller's. Never writes, never
waits, no threads. One connection to a PLC, and one message on it at a time.

The bytes come from Rockwell's own manual, 1756-PM020D *Logix5000 Data Access*, cited in the source by
page. They were written from that and not from the virtual PLC, so that one misreading does not sit on
both sides.

### 16.1 Use

`bulk_add` a tag, an array, an element, a member or a whole UDT, each with a period. Call `bulk_tick`,
look at `bulk_events`, then `bulk_wait`, which sleeps until an answer is in or something is due.

What was asked for is a **request**; each value in it is a **leaf** (`Pump1.Motor.Speed`). `LAYOUT` says
the leaves were made anew and old indexes are void. `UPDATED` says all of one request was read, or went
bad. A request that can't be read at all has an error and no leaves. A request with something left out
has a note.

Adding a tag while it runs makes it look everything up again.

### 16.2 The lookup

At every connect, after every change in the PLC, and never stored:

1. The PLC's **change markers**: class `0xAC`, attributes 1, 2, 3, 4 and 10 [PM 54].
2. The list of tags, from which only the wanted ones are kept, with number, type and array size. It
   stops early when all are found.
3. The definitions of their UDTs, and of the UDTs inside those.
4. The markers again. Different: start over.

Only the programs somebody asked about are listed. Their tags are read by name: the manual gives numbers
for controller tags only.

### 16.3 Never another tag's value

- The markers are the first thing asked for in every message of reads. If they differ, or say a download
  is running (`0x05`), the whole message is thrown away.
- A structure larger than a message comes in pieces, and is held back until a later message says that
  nothing changed.
- Type and length of every answer are checked, and a UDT's handle, which is a checksum of its
  definition.
- Under CPU Lock the markers answer `0x10`, and nothing can change [PM 56].
- Firmware before v21, or a PLC that refuses the markers: everything is read by name. Nothing then
  tells of a new tag or program, so it looks everything up again every 30 s while a tag has an error,
  else every 5 minutes, and never spends more than a twentieth of its time on that.
- "Path unknown" from the markers means a download, however long it takes. After 30 s it is checked
  whether the tags can be listed all the same; only then are they read by name, and the markers asked
  for again every 30 s.
- An answer more than 2 s old is thrown away, and everything is looked up again.
- **Nothing read for 5 s, for whatever reason: every value goes bad**, and is read again at the first
  chance.

### 16.4 What is read whole

A UDT of the user's own is read in one piece and taken apart with its definition. Rockwell says not to do
that with timers and other predefined types, Add-On Instructions and module tags, nor with a UDT that has
one of them inside [PM 33, 39]. Those are read member by member. So is a UDT the PLC refuses to give whole,
because one of its members allows no access.

STRING is predefined as well, but every client reads it whole, and so does this.

**Members asked for one by one** (`Pump1.Open`, `Pump1.Motor.Speed`) come out of one read of the UDT when
that is fewer bytes, asked and answered together, than a read for each. From the innermost UDT outward,
so three members of `Plant.Line[2].Motor` do not bring in all of `Plant`; a difference under a tenth is
none, and then the small reads win. Only at the same rate, and only UDTs that may be read whole. Each
request keeps its own value, error and events, and members are found by name in the PLC's definition.

| 1,000 UDTs of 20 members, random order | Messages before | Now |
| --- | --- | --- |
| all 20 asked for | 123 | 24 |
| 5 asked for | 31 | 24 |
| 1 asked for | 6 | 6 |
| all 20, by name | 164 | 24 |

A UDT larger than a message is not read for the sake of some members, only when all of it is asked for.
It would come in pieces, and a string or a LINT could be half old and half new. UDTs inside it that fit
are still used.

The bits of one integer share one read, in whatever order they were asked for, and the integer itself
with them, as long as the rate is the same: 1,000 DINTs with every bit asked for take 4 messages and
not 130. A leaf of an integer says how many `bits` wide it is.

Elements of one array that are asked for one after another become one read. An array of BOOL is 32 to an
element, and each BOOL is a leaf.

A request gives 50,000 values at most, and takes 10,000 reads at most, which matters for the kinds
that are read member by member.

A request also says what the PLC has there, from `LAYOUT` on: `DINT`, `REAL[4,8]`, `BOOL[64]`, a UDT's
name.

Leaves are spelled as the PLC spells them, whatever case was asked for. `\Main.Count` becomes
`Program:Main.Count`.

`bulk_list` gives a person every tag to choose from. It connects by itself and waits for all of it, so
it is not for use in a loop.

**Why a request can't be read** is a code (`BulkProblem`) beside the text:

| Code | When |
| --- | --- |
| NOT_FOUND | not in the PLC's list or definition, past the end of an array; CIP status `04`, `05`, `16`, and `FF` with `2104` or `2105` |
| REFUSED | every status not named here, such as `0F` privilege and `10` state conflict |
| UNUSABLE | a name that makes no sense, a system tag, a type that can't be read, an answer of the wrong kind or size; status `06`, `08`, `11`, `13`, `15`, `1A`, `1B`, `20`, `26`, and any other `FF` |

### 16.5 Not certain until a real PLC has been asked

- **External Access None.** The manual says such a tag is left out of the list, so it is NOT_FOUND. What
  a PLC answers when one is asked for by name all the same is not known.

- **The mode.** Bits 4 to 7 of the Identity status: 6 running, 7 program mode, 5 or bits 10 and 11
  faulted. 6 and 7 are CIP's "I/O connection in run mode" and "all in idle mode"; that a Logix processor
  uses them for its own mode is how others' software reads it, not in a Rockwell manual. Anything else is
  UNKNOWN. `test/plcspeed` prints the word.
- **What a PLC answers** for a UDT with a member it will not show. Any refusal is taken for that.
- **Array sizes** are asked for together with the names (attribute 8 in service `0x55`). If a PLC refuses,
  it goes on without, and then a whole array can't be asked for.

### 16.6 Measured

On loopback, against the virtual PLC, release build. Only the computer's side of the work: a real PLC
takes milliseconds to answer each message.

| Tags | Messages | Lookup | Longest tick, lookup | Longest tick, reading | Memory |
| --- | --- | --- | --- | --- | --- |
| 1,000 | 4 | 1 ms | 0.9 ms | 0.2 ms | 0.7 MB |
| 10,000 | 31 | 14 ms | 2 ms | 0.2 ms | 5 MB |
| 30,000 | 93 | 46 ms | 7 ms | 0.2 ms | 16 MB |

`test/bulk` runs program downloads and online edits at every moment of the reading and compares every
value with the tag it is meant to be.

### 16.7 The list, for a person

`bulk_lister_*` gives every tag and every UDT's members, a step at a time over a connection of its own: for a
window that must not stop. `bulk_list` is the same and waits. It is not checked against the change markers, as
nothing is read by these numbers: a list that is out of date only suggests a name that is gone.

Cancelling takes the answer that is on its way first, and then closes the connection in the PLC. Left at once,
a PLC keeps it for minutes.
