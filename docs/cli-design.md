# PLC Toolbox — CLI Design

`plc.exe`, the one-shot command tool.

Section numbers are shared across the design docs, so a reference like §5.4 always means one place: §1–4, §9, §13 `overview.md` · §5, §8, §11, §12 `library-design.md` · §6 `cli-design.md` · §7 `gui-design.md` · §10 `decisions.md`. `[proto §n]` is `protocol-ethernet-ip.md`.

---

## 6. Design — CLI

Milestone 2. The CLI is a thin shell over the library and the library's first serious test
harness. Every command is one invocation that does one thing, prints a result, and exits.
Not a resident service, not a TUI, not a REPL.

Gaps found here get fixed in the **library**, not worked around in the CLI. If a command
cannot be written in a dozen obvious lines over the library API, the library is missing
something. That rule is what produced the auto-stop parameter (§5.7): the CLI was awkward
because the library had no way to run for a while and stop, not because the CLI needed
cleverness of its own.

### 6.1 Invocation

```
plc <command> <project> [args...]
```

Command word first, project path always second. `version` and `help` are the only commands
that take no project. Project files are named `*.plcproj` by convention — the CLI enforces
nothing and opens whatever path it is handed, but that is the extension the docs use and
the one the GUI's save dialog will default to (§7). The file is an ordinary SQLite database
underneath; the extension only keeps other tools from assuming it is theirs.

**There is no flag grammar.** Arguments are positional, in a fixed order, and every command
has exactly one form. That settles the deferred "exact CLI flag grammar" item: the answer is
that there mostly isn't one. Where an argument is genuinely optional it is trailing and
positional (`run`'s duration, `history`'s window).

**Things are named, never indexed.** Array indices are a load-time artifact that shifts on
every add and delete (§5.9); a human typing one is a footgun. The command line takes
`<plc> <group> <tag>` as separate name arguments — separate rather than a `PLC/Group/Tag`
path, because tag names already contain `.` and `[]` and a separator invites escaping rules
nobody wants.

**Exit codes:** `0` success. `1` error — the message goes to stderr as
`error: <plc_last_error()>`. `2` ran fine but found problems, used only by `health`. That
last one mirrors the library rather than inventing a CLI convention: `plc_health_check`
already returns `-1` for "could not check" and a count for "checked, found faults", and
collapsing those into one exit code would throw the distinction away at the last step.

Output is plain aligned text on stdout. No JSON, no `--quiet`, no color.

### 6.2 Command set

Seventeen commands. Each is a thin wrapper over one library call.

| Command | Arguments | Library call |
| --- | --- | --- |
| `version` | — | `plc_version`, `plc_sqlite_version` |
| `help` | `[command]` | — |
| `create` | `<project>` | `project_create` — overwrites without asking |
| `info` | `<project>` | `project_open`, counts, schema version, `tag_values` row count |
| `list` | `<project>` | the whole tree: PLC, indented groups, indented tags |
| `add-plc` | `<project> <name> <protocol> <address>` | `project_add_plc` |
| `add-group` | `<project> <plc> <name> <period_ms>` | `project_add_group` |
| `add-tag` | `<project> <plc> <group> <name> <type>` | `project_add_tag` |
| `del-plc` | `<project> <plc>` | `project_delete_plc` |
| `del-group` | `<project> <plc> <group>` | `project_delete_group` |
| `del-tag` | `<project> <plc> <group> <tag>` | `project_delete_tag` |
| `browse` | `<project> <plc>` | the protocol's `browse` — prints, adds nothing |
| `read` | `<project>` | `plc_read_all` — one-shot, every tag, nothing stored |
| `health` | `<project>` | `plc_health_check` — per-item report, problem count, exit 2 |
| `run` | `<project> [seconds]` | a bounded engine run (§6.4) |
| `write` | `<project> <plc> <group> <tag> <value>` | queued through a bounded run (§6.5) |
| `history` | `<project> <plc> <group> <tag> [seconds]` | `project_history` |

`protocol` is `sim`, `abcip`, or `s7`. `type` is `bool`, `int`, `dint`, or `real`.
`del-plc` and `del-group` cascade, and deleting a tag takes its history with it (§5.9) — the
CLI does not ask first, same as `create` overwriting.

`browse` prints what the PLC reports and stops there. It does not add tags. Adding a browsed
tag is `add-tag` with the name copied across, and that is on purpose: a browse that silently
populated the configuration would be the one command in the set with a side effect nobody
asked for.

`read` prints every tag in the project. Filtering is what `grep` is for.

`read` and `health` never record; `run` and `write` do, because they run the engine. That
split is the one thing to keep straight about the command set.

### 6.3 Shape of the code

One file, `cli/src/main.cpp`. Dispatch is a plain table, the same shape as `g_protocols`:

```c
struct Command {
    const char *name;
    int         min_args, max_args;   // arguments after the command word
    const char *usage;
    int       (*fn)(int argc, char **argv);
};

static Command g_commands[];
```

`main` finds the command by linear scan, checks the argument count against the table, prints
`usage` if it does not fit, and calls `fn`. Each `fn` is a short function that opens the
project, does its one thing, prints, and closes. Roughly 600 lines all in.

If the CLI grows a second source file, something has gone wrong.

### 6.4 `run` — the CLI drives the real loop

The CLI runs the **actual engine**, not a special one-shot imitation of it:

```c
if (engine_start(&project, seconds * 1000) < 0) { ... }
while (project.running)
    engine_tick(&project);
engine_stop(&project);
```

Three lines, no signal handler, guaranteed to terminate, because the auto-stop budget
(§5.7) is the library's job rather than the CLI's. Default duration 5 seconds. It prints the
connected count at start and a row count at stop.

This is deliberately **not** the CLI having its own engine. Everything behaves exactly as it
will under the GUI's record button: real connections, change detection, the per-tick
transaction, the restart snapshot, the 5 s reconnect retry. Milestone 2 therefore exercises
the half of the library that owns every row a chart will replay, instead of leaving it
untouched until milestone 3.

It is still one invocation that does one thing and exits. The operator waits five seconds.

`engine_stop` is called explicitly even though auto-stop has already run, so the path is the
same whether the loop ended on its own or the caller broke out early.

### 6.5 `write`, and the write gap

§3.1 requires writing a tag. Writes are queued and drained by the tick loop (§5.7), and with
`run` the CLI has a tick loop, so **there is no write gap left to close** and no second write
path in the library. `write` is `run` with a write queued into it:

```c
engine_start(&project, 1000);
engine_write_tag(&project, tag_index, value);
while (project.running)
    engine_tick(&project);
engine_stop(&project);
```

The engine is running when the write is queued, so `engine_write_tag`'s existing contract
(§10, task 7) holds unchanged. The first tick drains the queue and the rest poll, over a
one-second budget.

**The read-back does not really work against the simulator, and that is left alone.** The
command prints what the tag reads afterwards, but the simulator moves a tag one poll in four
(§5.5), so across a second of polling the printed value is usually the simulator's own rather
than the one just written — hand-testing a 100 ms group had it disagree roughly nine times in
ten. A read-back that disagrees is the simulator being dumb on purpose and says nothing about
the write.

Chasing a tighter window would be tuning the CLI against a device that randomises its own
tags, which is not worth doing and would not transfer. What a useful write confirmation looks
like is a question for the first real protocol, where a read-back means something. Until
then the line is informational and the design does not pretend otherwise. Open, and listed
in §10.

The GUI writes through exactly this call while recording. Milestone 2 therefore tests the
GUI's write path, which a separate stopped-only one-shot would have left untested until
milestone 3. That was the reason for choosing the queue over a `plc_write_once`.

Note that `write` records rows, because a run records. That is the honest consequence of
having one write path, and a written value showing up in the history is arguably what you
want anyway.

### 6.6 Library additions milestone 2 needs

Small. All of them exist because the CLI has to turn text into library types — which the GUI
will need too, so they belong in the library rather than in `main.cpp`.

```c
// engine.h -- section 5.7. Changes an existing signature; 0 means no budget.
int engine_start(Project *p, int auto_stop_ms);

// plc.cpp -- text to type, the inverses of the existing plc_*_name helpers
int         plc_type_from_name    (const char *name);   // -1 if unknown
const char *plc_protocol_name     (int protocol);
int         plc_protocol_from_name(const char *name);   // -1 if unknown
int         plc_value_parse       (int type, const char *text, Value *out);

// project.cpp -- name to index, since indices are never typed by a human
int project_find_plc  (Project *p, const char *name);
int project_find_group(Project *p, int plc_index, const char *name);
int project_find_tag  (Project *p, int group_index, const char *name);
```

The only behavioural change in that list is the auto-stop parameter.

Building it added two more, both because a command could not be written over the library as
it stood — which is the rule at the top of this section doing its job:

```c
int plc_browse      (Project *p, int plc_index, char names[][MAX_NAME],
                     unsigned char *types, int max);   // engine.cpp, section 5.8
int project_value_count(Project *p);                   // rows in tag_values
```

`browse` had no library call at all; the alternative was the CLI reaching into `g_protocols`
and connecting a device by hand, which is not a thin shell. `project_value_count` is what
`info` and `run` print, and the CLI does not link sqlite directly — nor should it need to.

### 6.7 What the CLI will surface

Three known-open items (§10) become visible the moment the CLI is driven by hand, and
milestone 2 is where they get decided with real behaviour in front of us:

- A write dropped because its device is down is reported only through the error buffer,
  which the caller has no reason to be reading. `write` is the command that makes this
  concrete, and it is the same path the GUI will use.
- Tags on a device that never connected log nothing at all — `run` against a project whose
  PLC is unreachable produces an empty `history` rather than a visibly bad one.
- A pending group has no poll timeout. The simulator always answers, so `run` cannot provoke
  it; it stays open for the first real protocol.

### 6.8 Not in the CLI

No REPL, no interactive prompts, no config file, no environment variables, no `--json`, no
chart CRUD (that is milestone 3, with the GUI that consumes it), no recording daemon, and no
Ctrl-C handling — every command terminates on its own.
