# Data Logger — Design

The first part of the SCADA: a program that polls PLCs, writes what changed to a SQLite file, and raises
alarms. Settled with the owner on 2027-01-01 unless marked **(our choice)**; those were left to us and
can change. Other routes are in D10.

Sections are numbered D1, D2... so they do not clash with the shared § numbers.

## D1. What it is

`scada/data-logger/`, built as `datalogger.exe`. A command line for now: it runs and polls until stopped.
A Windows service later. C-style C++, one loop, no threads, no C++ async.

It gets values and says what changed and what is an alarm. It draws nothing and never writes to a PLC.

**One program per tag** is a guideline, not enforced: several loggers may use one PLC if each has its own
tags.

## D2. Configuration

PLCs, groups and tags, as in Suii. A group has a poll rate; one second is the normal one. Kept in the same
SQLite file as the values, one file per logger, in a schema of its own (not a `.plcproj`).
**(our choice)**

Made on the command line, while no logger runs on the file: create, add a PLC, a group, a tag, an alarm, list,
remove. Tags also come from a text file, one name per line, because nobody types ten thousand; `browse`
prints such a list, UDTs too. A tag for every member is the expected way to set up, and as quick as a tag for
the whole UDT: the library reads members of one UDT together.

Names are compared as a PLC does, which takes no notice of case: `PUMP1` and `Pump1` are one tag. The log
keeps the PLC's spelling.

A tag is a name in the PLC: a plain tag, an array element, a member, or a whole UDT or array of them.

Alarms come from a list too: a table with name, condition, severity, title and description, as Excel writes it. A real
project has some 70,000. The list is loaded whole or not at all, every wrong line is told of with its number,
and a name that has an alarm already changes that one, so that a corrected list can be loaded again. An alarm
that is no longer in the list stays.

## D3. The loop

Every tick, for every PLC: send what is due, wait for nothing, take whatever answers have come in. Compare
in memory. Four times a second, write what changed in one transaction. Sleep until an answer arrives or
something is due.

If the file can't be written (locked, disk full) the changes wait in memory and are tried again every
second, with the times they happened at. After a million of them they are given up, and a gap says so.

A second logger on the same file is refused: each holds a lock file that Windows removes when the program
ends, however it ends.

One connection per PLC. The logger measures how long a round of reading takes against the rate asked for,
and says plainly when a PLC cannot keep up.

## D4. Reading by ID, and knowing when the PLC changed

Tags are read by the number the PLC gives each one (the symbol instance), not by name: about 330 in a
message instead of 142 (`protocol-ethernet-ip.md` §16.2).

- **At every connect** the logger lists the PLC's tags, and the UDT definitions it needs.
- **In every message of reads**, the first thing asked for is the PLC's own change markers (class `0xAC`,
  attributes 1, 2, 3, 4 and 10; §5.6). Different from last time, or "download in progress": that message's
  values are thrown away and everything is looked up again. No PLC code is needed.
- Numbers and definitions are kept in memory only, never in the database: Rockwell says to look them up
  again after every reconnect.
- A PLC too old for this (before v21), or one that refuses the markers, is read by name.

## D5. UDTs **(our choice)**

**The PLC is asked for the definition, and every member is logged as a tag of its own.**

- Add `Pump1` and the logger reads the whole UDT in one piece, takes it apart with the PLC's definition,
  and logs `Pump1.Speed`, `Pump1.Motor.Running` and so on. Nobody types in a table of members.
- **Nested UDTs are no special case**: a member that is a UDT has a definition too, and is taken apart the
  same way. Arrays inside UDTs as well, up to a limit that is reported when it is hit.
- Only members that changed are written. Each can have its own deadband and alarms.
- After a program change the definitions are read again. Members are matched by name: a new one starts
  being logged, one that is gone goes bad and keeps its history.
- A UDT larger than a message is read in pieces, so its members can be from slightly different moments.
- STRING is a UDT inside the PLC, but is logged as one text value.

## D6. What is written: now, and over time

Settled by the owner on 2027-01-01.

**`tag_values_live`** is how everything is now: one row for each value, written over in place. This is what a
screen polls.

- It has the value, its status (D7), when the value last changed and when the status did.
- Every change shows, however small: no deadband here.
- A value stays when the PLC goes away. The status says that it is old, and `changed` from when it is.
- A value has its row as soon as it is known, with status 0 until it is first read.

**The history** is every change, with its time. Read it through the view `tag_values`.

- Every value has one, but for a value with an **on/off alarm** on it, a bool or the bits of an integer: the
  alarm's own record says when. One with a limit alarm (above, below, outside) keeps its history. The logger
  works this out by itself and `list` shows which have none and why. It can be set by hand, on or off.
- When the last such alarm is removed the history begins again. What was logged before stays.
- **Deadband**: optional, REAL only, off by default. A change smaller than it is not logged. Compared with the
  last value *logged*, so a slow drift still shows up.
- A change of status is logged like a change of value, without a value.
- **Time in which nobody looked is a gap** with status 6: the logger was off, the computer slept, or the program
  was held up for five seconds or more. Otherwise a flat line would claim something nobody saw.
  A clean stop writes it at once. After a kill the next start does, from when the logger was last alive.

**Written in two steps, on purpose.** A value first goes to the end of a small table, `tag_values_recent`. An
hour later a point's rows are moved together into `tag_values_history`, which is kept in order of point and
time. Writing straight into that one meant a 4 KB page for every 20-byte row: about 2 TB a day at 3,000 rows a
second, enough to wear out an SSD. One value's history is still read in one piece. The move is a little with
every write, so nothing stands still for it. An hour and not ten minutes, because that writes a third less in all;
four hours save nothing more and make reading slower (numbers in `scada/data-logger/README.md`).

**What writing over in place costs.** With 30,000 values the live table is about 1 MB, and as soon as a tenth of
them change most of its pages do. So it is written whole every second: some 90 to 110 GB a day, more than
all the rest. It makes no difference whether a tenth change or all of them (86 GB), so small wobbles of analog values cost
nothing extra there. Values that arrive spread over the second cost up to four times that, one write for each
quarter.

**Or only once in a while.** When the logger feeds the screens itself (`serve`, `docs/scada-service-design.md`),
nobody needs the live table every second. It is then written every 60 seconds and at a clean stop, or as often as
`save-live` says; the history and the alarms as always. After a kill it is that much behind, until the next start
reads the PLCs: the history has everything, and no gap or change is lost by it. **(our choice)**

**How long it is kept** is a setting in the file:

- Values 30 days and alarms that are over 30 days in a new file. A tag, or any name below a UDT or array, can
  have a number of days of its own, or for ever. The longest name wins, as with deadbands.
- The running logger deletes what is older: once through everything every six hours, 5,000 rows at a time
  after a write, so that no pass gets long.
- Of every point the newest row before the limit stays, however old, so that what held at the limit is known.
  The same for the states of a PLC, which go by the setting for values.
- The command that sets it deletes nothing itself. When a shorter time would cost something, it says how much and
  wants `--yes`. A file from version 2 keeps the setting it had.
- The limit goes by the computer's clock. One that is set years ahead while the logger runs deletes too much.

**Counters** are logged as they are: no table of their own and no differences. The report works it out:

- Up adds the difference.
- One that runs over its highest number goes on from there: a drop from above 0 to below 0, by the size of a SINT,
  INT, DINT or LINT. Any other drop is a reset, which adds the new value.
- A span starts from the last good value before it, however old. So shifts next to each other add up to the whole,
  and what was made while nobody looked counts when the next value comes.
- A REAL total keeps its fraction. Without any value up to the end of the span nothing is known, which is not 0:
  `known` is 0 then.

`datalogger count` does this:

```sql
WITH span AS (
  SELECT t, value FROM (SELECT t, value FROM tag_values
    WHERE point_id = :point AND status = 1 AND value IS NOT NULL AND t <= :from ORDER BY t DESC LIMIT 1)
  UNION ALL
  SELECT t, value FROM tag_values
    WHERE point_id = :point AND status = 1 AND value IS NOT NULL AND t > :from AND t <= :to),
steps AS (
  SELECT value, LAG(value) OVER (ORDER BY t) AS before FROM span)
SELECT COUNT(*) AS known, SUM(CASE
  WHEN before IS NULL THEN 0
  WHEN value >= before THEN value - before
  WHEN value >= 0 OR typeof(value) = 'real' THEN value
  WHEN before < 0 THEN 0
  WHEN before < 128 AND value >= -128 THEN value - before + 256
  WHEN before < 32768 AND value >= -32768 THEN value - before + 65536
  WHEN before < 2147483648 AND value >= -2147483648 THEN value - before + 4294967296
  ELSE (value + 9223372036854775807) + (9223372036854775807 - before) + 2 END) AS up
FROM steps;
```

Whether a counter may also count down is still open: this takes that for a reset.

## D7. Status, and the state of a PLC

Every value and every tag has a status. The numbers are fixed, and the table `status_codes` explains them in the
file itself.

| | | |
| ---: | --- | --- |
| 0 | never read | It was added, and no logger has tried yet. |
| 1 | good | Read from the PLC. |
| 2 | PLC offline | The PLC does not answer, which goes for all its values. Why is in `plc_states`. |
| 3 | not found | The PLC answers, and has nothing by this name. A tag with External Access None shows as this too. |
| 4 | refused | The PLC has it, but does not let it be read. |
| 5 | can't be used | It is of a kind or size that can't be logged. |
| 6 | logger was off | No logger ran, or it was held up, so nobody looked. |

- `tags` has the status of each tag as it was added, and the error text beside it.
- Statuses are written when they change. After a clean stop all are 6. **After a kill they still say good**, so a
  screen must also look whether the logger runs: it renews `runs.alive` every second. In one query:

```sql
SELECT c.name AS plc, p.name, v.value, v.changed,
       CASE WHEN (SELECT alive FROM runs ORDER BY id DESC LIMIT 1) < :now_ms - 5000 THEN 6 ELSE v.status END AS status
FROM tag_values_live v JOIN points p ON p.id = v.point_id JOIN plcs c ON c.id = p.plc_id
WHERE p.tag_id IS NOT NULL;
```

- With `serve` or `save-live` the table may be a minute old, and a screen that reads the file is the wrong way
  then: it should use the port.
- PLC in program mode: it still answers, so values stay good, and the PLC carries a warning.
  **(our choice)** The values are what is in the PLC; marking them bad would put a hole in every trend.
- Every change of a PLC's state is kept with its time.

## D8. Alarms

On a tag or a UDT member:

| Kind | Alarm when |
| --- | --- |
| bool | true (the default), or false if set so |
| above / below | the number is over / under a limit |
| outside | the number leaves a range |

Preferred: the PLC decides, and sets a bool.

- **A bit of an integer** is written as Studio does: `Faults.3`, `Faults[12].3`, `Pump1.Status.5`. Alarms are
  mostly packed like that, 32 to a DINT.
  - The integer is read once, and the logger takes the bits apart. It works for an integer that came in with an array or a UDT. A bit is looked at only when it
    changed, so 70,000 quiet alarms cost next to nothing.
  - True or false only. A bit the integer does not have is reported as other alarms that do nothing are.
  - The value kept with the alarm is the bit's.
  - A bit can also be logged as a tag of its own (`add-tag ... Faults.3`), and an alarm on it then works too.
  - An array of BOOL has no bits like this: `Flags[37]` is a value by itself.
- When many come on at once, the first 20 in a second are printed, the rest as a number. All are recorded.
- A tag can have several, which is how "high" and "very high" are done.
- Each has a **title**, short, which is what an alarm screen shows, and a **description**, which may be empty.
  Without a title it gets one from its tag and condition, which follows when the condition is changed.
- Each has a **severity** from the table `alarm_severities`: Low, Medium and High to begin with, each with a
  color. They can be added, renamed and recolored; one that an alarm has can't be removed.
- Optional, off by default, because nearly every SCADA has them and a noisy value is unusable without: a
  **deadband** (how far back it must come before the alarm ends) and a **delay** (how long it must last
  before it counts).
- **`alarms_active` has those that are on, `alarm_history` those that are over.** An alarm moves from one to the other
  when it clears, in one transaction together with the value, so it is always in exactly one. A row in the history
  never changes. There is no nightly job.
- Both are flat: each row has its own copy of the PLC, tag, bit, title, description, severity and color from when it
  began. An alarm screen reads one table, and the past does not change with the alarm, nor go with it. The copies
  make an alarm some 140 bytes with its indexes, against 64 without: 0.14 GB for a million of them.
- No alarm begins without a good value, and none ends: nobody knows. A delay starts over after it.
- On startup, an alarm that is still on carries on as the same alarm. One that ended while the logger was
  off, or while the value was bad, ends when that is seen, and is marked so.
- Removing an alarm keeps what it recorded.
- Changing the condition of one that is on ends it, marked as not seen: it came on for another reason.
- An alarm that is on ends, marked as not seen, when its tag is removed or its member is gone from the PLC:
  nothing could ever end it.
- **An alarm or deadband that does nothing says so**, in the log and in `status`: its name matches nothing
  that is logged, it is on a whole UDT, or the value is of a kind that can't do it.
- A delay runs by a clock that nobody can set.

## D9. Not in the first version

- Acknowledging alarms. That is an operator's action, so it comes with the screens.
- A summary of what is deleted, such as an average for each hour.
- A Windows service, reports, counters, other databases, writing to PLCs.
- More than one connection per PLC.

## D10. Other routes

| Question | Chosen | Instead |
| --- | --- | --- |
| UDTs | Ask the PLC, log each member | **Store the raw bytes** and let the reader take them apart: fastest, but one changed bit stores the whole UDT again, nothing can be charted or alarmed without the definition, and old rows become unreadable when it changes. **A table of members typed in by hand**: works without asking the PLC, but is wrong the day somebody edits the UDT. **Flat UDTs only**: saves little, since nesting comes free once definitions are read. |
| Has the PLC changed? | Rockwell's change markers, in every message | **Look everything up on a timer**: wrong values in between. **A version tag in the PLC**: needs PLC code. **Read by name**: never wrong, less than half as many tags in a message. |
| Program mode | Good, with a warning on the PLC | Everything bad |
| Off time | A gap | Carry the last value across |
| Old values | Deleted by the logger after a set number of days, 30 by default, with others by name | **A file for each month**: deleting is instant, but every query has to look in several. **Shrinking the file** after deleting: needs as much room again and holds everything up. |
| Config and values | One file | Two files, so that values can be thrown away by themselves |
| Connections | One per PLC | A number per PLC, or more opened by itself when it cannot keep up |
| What a screen reads | A table of how things are now, written over in place | **The newest row of the history**: nothing extra to write, but then everything needs a history, and a screen has to search for it. |
| Alarms | Two tables, active and over, each row complete | **One table** with an index on those that are on: nothing to move, but a screen's table grows with the years. **Only the alarm's number** in each row: half the size, but the past changes with the alarm. |
| Counters | Logged as they are, worked out by the report | **Differences**, or a table of totals: quicker to add up, but wrong for good after one mistake. |
| Table layout | Recent rows apart, moved in bulk | **One table in order of point and time**: simplest, but wears out the disk. **One in order of time with an index**: the same, in the index. **One in order of time without**: cheap, but a tag's history is all over the file. **Writing once a minute**: loses a minute when killed. |
| Saving to disk | In the loop | A thread of its own for the database, if measuring shows that it holds up the polling |

## D11. The file

SQLite in WAL mode, so that others can read it while the logger writes. Times are UTC, Unix milliseconds.

| Table | Holds |
| --- | --- |
| `meta` | `kind` = `datalogger`, `schema_version` = 3, `keep_days` and `keep_alarm_days` (0: for ever). When set: `serve_port`, `serve_address`, `live_seconds`. Written at the end of a round while `live_seconds` is above 0: `live_round`, when that was, and `live_list`, which changes when there are other values. |
| `plcs` | name, address, and how busy its connection is in percent. |
| `groups` | PLC, name, `period_ms`. |
| `tags` | group, the name as it was added, its `type` as last seen in the PLC (`DINT`, `DINT[200]`, a UDT's name; the logger fills it in), its `status`, and the `error` with it. |
| `points` | Every value: PLC, `tag_id` (null when no tag asks for it any more), full name (`Pump1.Motor.Speed`), type (0 bool, 1 integer, 2 real, 3 string), and whether a history is kept. |
| `tag_values_live` | `point_id`, `value`, `status`, `changed`, `status_changed`. |
| `tag_values` | **The history, as a view**: `point_id`, `t`, `type`, `status`, `value`. Of `tag_values_history`, key `(point_id, t)` without a rowid, and `tag_values_recent`, the last hour in the order written. |
| `status_codes` | The number, name and meaning of each status. |
| `deadbands` | PLC, name, amount, and `problem`: why it does nothing, or empty. For that name and everything under it; the longest name wins. |
| `history_names` | The same for what was set by hand: `history` (1, 0, or null) and `keep_days` (0 for ever, or null). |
| `alarm_severities` | name, color as `#RRGGBB`. |
| `alarms` | PLC, `tag`, `bit` (null, or which bit of that integer), kind (0 true, 1 false, 2 above, 3 below, 4 outside), `low`, `high`, `deadband`, `delay_ms`, `severity_id`, `title`, `description`, `problem`. |
| `alarms_active` | One row for each alarm that is on: `alarm_id`, `began`, the copies, and the value then. |
| `alarm_history` | Those that are over, with `ended` and `end_seen` (0: it had ended already when somebody looked). Indexed by `ended`, which finds all that were on since a time, and by alarm. |
| `plc_states` | PLC, `t`, `up`, `mode` (0 unknown, 1 run, 2 program, 3 faulted), error. A row for every change. |
| `runs` | `started` and `alive` of every run. `alive` is renewed with every write, which is how the next run knows where its gap begins. |

- A file of version 2 is changed to version 3 when it is first opened, and an older program can't open it after
  that. Bad values become 6 where no run covers their time, and 2 otherwise; messages become titles.
- A name that is set is kept in one form: `\Main.X` as `Program:Main.X`, `List[007]` as `List[7]`. Where a file has
  both, they become one when it is next opened: the longer time and the smaller deadband win.
- `status` = 1 without a value is a REAL that is not a number (NaN).
- A point is found again by PLC and name, so its history goes on through program changes, a tag removed and
  added again, or a member that changed its type: every row has the type it was logged with.
- Removing a tag or group keeps its history; values without one are removed with it. Removing a PLC deletes everything from it,
  in steps. If that is broken off, `meta` has `removing_plc`, and the next start or change of setup goes on with it.
- If the computer's clock is set back, a point's next rows follow its last one by a millisecond each until
  the clock has caught up. Times never run backwards.

## D12. How it is tested

`data-logger-tests.exe` has the decisions with made-up values and times, and the loop and the file with PLCs
that do what the test says. `data-logger-e2e.exe` runs the real program against `data-logger-sim.exe`, six
simulated PLCs, kills it, stops it, starts it again, and holds every row against the simulator's journal:
nothing wrong, missing or doubled, a gap wherever nobody looked and nowhere else. Numbers in
`scada/data-logger/README.md`. No real PLC yet.
