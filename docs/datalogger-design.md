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

Made on the command line, while no logger runs on the file: create, add a PLC, a group, a tag, an alarm, list, remove. Tags also come from a
text file, one name per line, because nobody types ten thousand; `browse` prints such a list, UDTs too.

Names are compared as a PLC does, which takes no notice of case: `PUMP1` and `Pump1` are one tag. The log
keeps the PLC's spelling.

A tag is a name in the PLC: a plain tag, an array element, a member, or a whole UDT or array of them.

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

## D6. What is written

- **A value, only when it changed** from the last one logged. Time in UTC milliseconds, quality, value.
- **Deadband**: optional, REAL only, off by default. A change smaller than it is not logged. Compared with
  the last value *logged*, so a slow drift still shows up.
- **Written twice, on purpose.** A value first goes to the end of a plain table, `recent_values`. Ten minutes
  later a point's rows are moved together into `point_values`, which is kept in order of point and time.
  Writing straight into that one meant a 4 KB page for every 20-byte row: about 2 TB a day at 3,000 rows a
  second, enough to wear out an SSD. This way it is about 140 GB, and one tag's history
  is still read in one piece. The move is a little with every write, so nothing stands still for it.
- **At startup** the last value of every tag is read from the database.
- **Time the logger was off is a gap**, as in Suii: on starting, each tag gets a bad row at the moment the
  logger was last known to run. Otherwise a flat line would claim something nobody saw. The same goes for
  any five seconds in which the loop did not get to look: the computer slept, or the program was held up.
  **(our choice)**

**How long values are kept** is a setting of the logger, kept in its file (the owner's decision,
2027-01-01): a number of days for the whole file, or for ever, which is the default.

- The running logger deletes what is older: once through everything every six hours, 5,000 rows at a time
  after a write, so that no pass gets long.
- Of every point the newest row before the limit stays, however old. Without it nobody could say what held
  at the limit, and a tag that has not changed for a year would have no value at all.
- Alarms that ended before the limit go, and the states of a PLC but for the one that held then. An alarm
  that is on stays.
- The command that sets it deletes nothing itself. When a shorter time would cost something, it says how
  much and wants `--yes`.
- The limit goes by the computer's clock. One that is set years ahead while the logger runs deletes too much.

## D7. Quality, and the state of a PLC

- PLC not reachable: every tag on it goes bad, once, and the PLC keeps its error text.
- PLC in program mode: it still answers, so values stay good, and the PLC carries a warning.
  **(our choice)** The values are what is in the PLC; marking them bad would put a hole in every trend.
- A tag that is missing or refused is bad by itself and says why.
- Every change of a PLC's state is kept with its time.

## D8. Alarms

On a tag or a UDT member:

| Kind | Alarm when |
| --- | --- |
| bool | true (the default), or false if set so |
| above / below | the number is over / under a limit |
| outside | the number leaves a range |

Preferred: the PLC decides, and sets a bool.

- A tag can have several, which is how "high" and "very high" are done.
- Each has a message and a severity: low, medium, high.
- Optional, off by default, because nearly every SCADA has them and a noisy value is unusable without: a
  **deadband** (how far back it must come before the alarm ends) and a **delay** (how long it must last
  before it counts).
- Recorded as one row per alarm: when it began, the value then, when it ended.
- Bad quality neither begins nor ends an alarm: nobody knows. A delay starts over after it.
- On startup, an alarm that is still on carries on as the same alarm. One that ended while the logger was
  off, or while the value was bad, ends when that is seen, and is marked so.
- Removing an alarm keeps what it recorded.
- An alarm that is on ends, marked as not seen, when its tag is removed or its member is gone from the PLC:
  nothing could ever end it.
- **An alarm or deadband that does nothing says so**, in the log and in `status`: its name matches nothing
  that is logged, it is on a whole UDT, or the value is of a kind that can't do it.
- A delay runs by a clock that nobody can set.

## D9. Not in the first version

- Acknowledging alarms. That is an operator's action, so it comes with the screens.
- Keeping some tags longer than others, or a summary of what is deleted.
- A Windows service, reports, counters, other databases, writing to PLCs.
- More than one connection per PLC.

## D10. Other routes

| Question | Chosen | Instead |
| --- | --- | --- |
| UDTs | Ask the PLC, log each member | **Store the raw bytes** and let the reader take them apart: fastest, but one changed bit stores the whole UDT again, nothing can be charted or alarmed without the definition, and old rows become unreadable when it changes. **A table of members typed in by hand**: works without asking the PLC, but is wrong the day somebody edits the UDT. **Flat UDTs only**: saves little, since nesting comes free once definitions are read. |
| Has the PLC changed? | Rockwell's change markers, in every message | **Look everything up on a timer**: wrong values in between. **A version tag in the PLC**: needs PLC code. **Read by name**: never wrong, less than half as many tags in a message. |
| Program mode | Good, with a warning on the PLC | Everything bad |
| Off time | A gap | Carry the last value across |
| Old values | Deleted by the logger after a set number of days, for ever by default | **A file for each month**: deleting is instant, but every query has to look in several. **A time for each tag or group**: more to set up; can come later. **Shrinking the file** after deleting: needs as much room again and holds everything up. |
| Config and values | One file | Two files, so that values can be thrown away by themselves |
| Connections | One per PLC | A number per PLC, or more opened by itself when it cannot keep up |
| Table layout | Recent rows apart, moved in bulk | **One table in order of point and time**: simplest, but wears out the disk. **One in order of time with an index**: the same, in the index. **One in order of time without**: cheap, but a tag's history is all over the file. **Writing once a minute**: loses a minute when killed. |
| Saving to disk | In the loop | A thread of its own for the database, if measuring shows that it holds up the polling |

## D11. The file

SQLite in WAL mode, so that others can read it while the logger writes. Times are UTC, Unix milliseconds.

| Table | Holds |
| --- | --- |
| `meta` | `kind` = `datalogger`, `schema_version` = 2, `keep_days` (0 or missing: for ever). |
| `plcs` | name, address, and how busy its connection is in percent. |
| `groups` | PLC, name, `period_ms`. |
| `tags` | group, the name as it was added, and why it can't be read (empty when it can). |
| `deadbands` | PLC, name, amount, and `problem`: why it does nothing, or empty. For that name and everything under it; the longest name wins. |
| `alarms` | PLC, name, kind (0 true, 1 false, 2 above, 3 below, 4 outside), `low`, `high`, `deadband`, `delay_ms`, severity (0 low, 1 medium, 2 high), message, `problem`. `removed` ones are kept for their past. |
| `points` | What is logged: PLC, full name (`Pump1.Motor.Speed`), type (0 bool, 1 integer, 2 real, 3 string). One per value, not per tag. |
| `point_values` | `point_id`, `t`, `type`, `good`, `value`. Key `(point_id, t)`, without a rowid. |
| `recent_values` | The same with an `id` in the order written: the last ten to twenty minutes (D6). |
| `history` | A view of the two together. **Read this one.** |
| `alarm_events` | alarm, `began`, the value then, `ended` (null while on), `end_seen` (0: it had ended already when somebody looked). |
| `plc_states` | PLC, `t`, `up`, `mode` (0 unknown, 1 run, 2 program, 3 faulted), error. A row for every change. |
| `runs` | `started` and `alive` of every run. `alive` is renewed with every write, which is how the next run knows where its gap begins. |

- The live value of a point is its newest row in `history`. It holds until the next one.
- `good` = 0 has no value. `good` = 1 without one is a REAL that is not a number (NaN).
- A point is found again by PLC and name, so its history goes on through program changes, a tag removed and
  added again, or a member that changed its type: every row has the type it was logged with.
- Removing a tag or group keeps its history. Removing a PLC deletes everything from it.
- If the computer's clock is set back, a point's next rows follow its last one by a millisecond each until
  the clock has caught up. Times never run backwards.

## D12. How it is tested

`data-logger-tests.exe` has the decisions with made-up values and times, and the loop and the file with PLCs
that do what the test says. `data-logger-e2e.exe` runs the real program against `data-logger-sim.exe`, six
simulated PLCs, kills it, stops it, starts it again, and holds every row against the simulator's journal:
nothing wrong, missing or doubled, a gap wherever nobody looked and nowhere else. Numbers in
`scada/data-logger/README.md`. No real PLC yet.
