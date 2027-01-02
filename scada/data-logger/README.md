# data-logger

Polls PLCs, writes what changed to a SQLite file, and raises alarms. A command line that runs until
stopped. It only reads: it never writes to a PLC. Design: `docs/datalogger-design.md`.

## Use

```
datalogger create line.datalog
datalogger add-plc   line.datalog Press 192.168.1.10
datalogger add-group line.datalog Press normal 1000
datalogger add-tag   line.datalog Press normal Pump1
datalogger add-tag   line.datalog Press normal OilTemperature --deadband 0.5
datalogger add-tags  line.datalog Press normal tags.txt
datalogger add-alarm line.datalog Press OilTemperature above 80 --deadband 5 --severity high --title "Oil is hot"
datalogger add-alarm line.datalog Press Pump1.Motor.Faulted true
datalogger run       line.datalog
```

- A tag can be a plain tag, a member, an array element, or a **whole UDT or array**: then every member is
  taken by itself, as `Pump1.Motor.Speed`. Nested ones too. The PLC is asked what is in them. **A tag for every
  member** works as well and costs nothing extra: tens of thousands of them load and start in under half a second.
- `tags.txt` has one name per line. `datalogger browse line.datalog Press > tags.txt` makes one of every tag
  in the PLC, UDTs too; delete what you don't want.
- Capitals don't matter in names, as in the PLC.
- What is set for a name also goes for everything under it: a deadband on `Pump1` is for every REAL in it. If a
  deadband or alarm does nothing, a wrong name for example, `run` and `status` say so.
- Stop it with Ctrl+C. Settings can only be changed while it is stopped. Two loggers can't use one file.
- **One program per tag**: two loggers may read one PLC, but give each its own tags.

**Alarms packed into DINTs.** An alarm goes on a bit as Studio writes it, `Faults[12].3`. Add the whole array once,
and hang as many alarms on its bits as you like, from a list:

```
datalogger add-tag    line.datalog Press normal Faults
datalogger add-alarms line.datalog Press alarms.csv
```

```
name,condition,severity,title,description
Faults[0].0,true,High,Emergency stop,Release the button at the infeed
Faults[0].1,true,Medium,"Guard open, north side",
Faults[12].3,false,Low,Air pressure not ready,
OilTemperature,above 80,High,Oil is hot,
```

Any format Excel saves as text will do. If a line is wrong, nothing is loaded and every wrong line is told of.
Correct the list and load it again: names that are there already are changed, not doubled. An alarm you took out of
the list stays until `remove line.datalog alarm <number>`; `list` shows the numbers. `severities` lists the
severities, `set-severity` adds or changes one.

**Looking at it**, also while it runs:

```
datalogger status  line.datalog      which PLCs answer, which tags can't be read, how many alarms are on
datalogger values  line.datalog      how everything is now
datalogger history line.datalog Press Pump1.Motor.Speed --last 100
datalogger alarms  line.datalog      those that are on; --history for those that are over
datalogger count   line.datalog Press Parts "2027-01-31 06:00" "2027-01-31 14:00"
```

`count` is for counters: how far one went up in that time, over resets too, and over the highest number of an
INT or DINT. Shifts next to each other add up to the whole. **A drop is taken for a reset**, so it is not for a counter
that also counts down. `datalogger` alone lists every command. Messages also go to `line.datalog.log`; at 5 MB that
becomes `line.datalog.log.old` and a new one begins.

## Screens

```
datalogger serve     line.datalog 47110 --address 192.168.1.5
datalogger save-live line.datalog 60
```

- `serve` opens a port while the logger runs, and sends everything to every screen once a second, when a round of
  reading is done. Without `--address` only this computer can connect. **There is no password**: whoever reaches the
  port sees every value. `serve line.datalog off` closes it.
- `save-live` is how often the file gets how everything is **now**, in seconds. Without a port that is at once. With
  one it is every 60 s, and at a clean stop, as the screens don't read the file: that wears an SSD far less. The
  history and the alarms are written at once in any case.

One of two ways, being compared: `docs/scada-service-design.md`.

## What to expect of the file

- **Now and over time are apart.** The table `tag_values_live` has one row for each value, as it is now: that is
  for screens. The view `tag_values` has the history. `docs/datalogger-design.md` has the tables (D11) and the
  query a screen should use (D7).
- **Every value has a history, for 30 days.** But not one with an on/off alarm on it, since the alarm's own record
  says when; `list` shows which. `set-history` turns it on or off by hand.
- `keep line.datalog 90` keeps values 90 days, `keep line.datalog alarms 365` alarms a year, and
  `keep line.datalog Press Pump1.Total forever` one value for ever. If that would delete something, it says how much
  and wants `--yes`. The logger does the deleting while it runs. The last value from before the limit always stays.
- **The file does not get smaller**: the room is used again. It settles at about the days kept times the growth a
  day in the table below: 10,000 tags like those there come to some 60 GB in 30 days. To get room back after
  shortening the time, stop the logger and run SQLite's `VACUUM` on the file.
- "PLC offline", "not found" and so on mean that the value was not known. It is a gap, not a zero.
- Values reach the file within a quarter of a second. Killed or crashed, the logger loses at most that.
- If the file can't be written, polling goes on and the values wait in memory, up to a million of them.
- A file made by an earlier version is changed when it is first opened. The earlier version can't open it then.

## What it costs

Measured 2027-01-01, release build (i7-13650HX, SSD), with other programs running.

**The program on a new file.** One simulated PLC on the same computer, whole numbers (DINT) read every second,
a tenth of them changing each time. 30 seconds each, after 15 to settle.

| Tags | History | CPU, of one core | Memory | First read of all | Longest pass | File growth a day | Written to disk a day |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 10,000 | no | 0.2 % | 26 MB | 50 ms | 59 ms | 0 | 26 GB |
| 10,000 | yes | 1.1 % | 26 MB | 45 ms | 27 ms | 1.9 GB | 31 GB |
| 30,000 | no | 1.0 % | 63 MB | 131 ms | 78 ms | 0 | 88 GB |
| 30,000 | no, all change | 2.7 % | 63 MB | 138 ms | 50 ms | 0 | 86 GB |
| 30,000 | yes | 1.3 % | 64 MB | 109 ms | 30 ms | 5.8 GB | 101 GB |

**On a big file**, 30 million rows and 0.7 GB, 30,000 values and 3,000 changes a second, without a PLC. Two
hours of logging run through as fast as it goes; the second is measured. Here the changes come spread over the
second, in four parts, which is the worst case for the live table.

| | |
| --- | --- |
| Start | 0.2 s |
| A write, usual / longest | 7 / 640 ms; 19 of 14,400 over 100 ms (13 when sorted after ten minutes) |
| Written to disk a day | 405 GB |
| Memory | 205 MB |
| Start with an hour of new rows in it | 1.9 s |
| The last 100 of one value | 0.35 s |

**How long rows wait before they are sorted.** They are written in the order they come and sorted in later, a point's
together. The same file, everything read once a second and written in one piece. GB written to disk a day:

| Rows a second | Sorted after | Live table | New rows | Sorting | All | Memory | One history read |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 3,000 | 10 min | 108 | 22 | 99 | 229 | 125 MB | 0.08 s |
| 3,000 | **1 h** | 108 | 22 | 20 | **151** | 211 MB | 0.37 s |
| 3,000 | 4 h | 108 | 22 | 18 | 149 | 604 MB | 1.4 s |
| 5,000 | 10 min | 114 | 29 | 131 | 275 | 142 MB | 0.13 s |
| 5,000 | **1 h** | 114 | 29 | 41 | **184** | 325 MB | 0.60 s |
| 5,000 | 4 h | 114 | 29 | 38 | 181 | 967 MB | 2.2 s |

So it is an hour: a third less than with ten minutes, and four hours save nothing more. What it costs is the time to
read a history, as the new rows are searched from end to end. The live table is now most of what is written.

**70,176 alarms on bits**, 2,193 DINTs in three PLCs, every second:

| | |
| --- | --- |
| Loading the three lists | 0.3 s |
| CPU while nothing changes | 0.1 % of one core |
| Memory | 37 MB |
| 4,032 of them on in the same second | all recorded within 9 ms, longest pass 14 ms |
| `alarms` and `status` with those on | under 0.1 s |

**Deleting**, the same file, all but the last of each value too old, with 3,000 new ones a second meanwhile: gone
after 25 minutes of logging. A pass took 8 ms, one step of deleting 27 ms at the most, and 44 passes in 6,000 more
than 50 ms, the longest 0.24 s. The file stayed at 0.65 GB, and the next ten minutes went into the room that was freed.

**Counting** one counter that changes every second: 2 s over 30 days, 18 ms over a shift of 8 hours.

- The longest pass is a write to disk. Nothing is read from a PLC meanwhile.
- A tenth of 30,000 tags changing every second is a lot; real files should grow slower.
- How fast a real PLC answers decides the first read and how many tags fit in a second. The simulator says
  nothing about that.

## Tests

| | |
| --- | --- |
| `bin\data-logger-tests.exe` | The logic and the file, without a PLC. Ten seconds. |
| `bin\data-logger-e2e.exe` | The real program against six simulated PLCs, two and a half minutes. It is killed, stopped and restarted on the way, then every row is compared with the simulator's own journal. |
| `bin\data-logger-e2e.exe soak 150` | The same over hours, here two and a half: half of it in one run, then runs that are killed and stopped at random. More than two hours see the history sorted. |
| `bin\data-logger-e2e.exe measure 10000 45` | The first table above: so many tags, for so many seconds. |
| `bin\data-logger-e2e.exe alarms` | The 70,000 alarms, two minutes. |
| `bin\data-logger-tests.exe big 30` | The second: a file with so many million rows. Needs 1 GB of disk in `obj\`. With `delete` after it, the deleting. |

Run them from this folder. `bin\data-logger-sim.exe` is the six PLCs by themselves, to try the logger on:
127.0.8.1 to 127.0.8.6. What each does is at the top of `src/sim/sim_main.cpp`.

## Building

`build.bat [debug|release]`, after `library\build.bat` in the same configuration.
