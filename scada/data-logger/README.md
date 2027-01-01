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
datalogger add-alarm line.datalog Press OilTemperature above 80 --deadband 5 --severity high --message "Oil is hot"
datalogger add-alarm line.datalog Press Pump1.Motor.Faulted true
datalogger run       line.datalog
```

- A tag can be a plain tag, a member, an array element, or a **whole UDT or array**: then every member is
  logged by itself, as `Pump1.Motor.Speed`. Nested ones too. The PLC is asked what is in them.
- `tags.txt` has one name per line. `datalogger browse line.datalog Press > tags.txt` makes one of every tag
  in the PLC, UDTs too; delete what you don't want.
- Capitals don't matter in names, as in the PLC.
- A deadband or alarm goes by name, so it can be set on a member. A deadband on `Pump1` is for every REAL
  under it. If one does nothing, a wrong name for example, `run` and `status` say so.
- Stop it with Ctrl+C. Settings can only be changed while it is stopped. Two loggers can't use one file.
- **One program per tag**: two loggers may read one PLC, but give each its own tags.

Looking at it, also while it runs:

```
datalogger status  line.datalog      which PLCs answer, and which tags can't be read
datalogger values  line.datalog      the last value of everything
datalogger history line.datalog Press Pump1.Motor.Speed --last 100
datalogger alarms  line.datalog      add --on for those still on
```

`datalogger` alone lists every command. Messages also go to `line.datalog.log`.

## What to expect of the file

- Only changes are written. "bad" means the value was not known: the PLC was away, the tag is gone, or the
  logger was off. It is a gap, not a zero.
- Values reach the file within a quarter of a second. Killed or crashed, the logger loses at most that.
- If the file can't be written, polling goes on and the values wait in memory, up to a million of them.
- **It grows without end, unless told otherwise.** `datalogger keep line.datalog 90` keeps 90 days and
  `keep line.datalog forever` everything. If that would delete something, it says how much and wants `--yes`.
  The logger does the deleting while it runs. The last value of a tag always stays, however old.
- **The file does not get smaller**: the room is used again. It settles at about the days kept times the
  growth a day in the table below: 10,000 tags like those there, for 90 days, come to some 170 GB. To get room
  back after shortening the time, stop the logger and run SQLite's `VACUUM` on the file.
- To read it with something else, use the view `history` and the table `points`: `docs/datalogger-design.md` D11.

## What it costs

Measured 2027-01-01, release build (i7-13650HX, SSD), with other programs running.

**The program on a new file.** One simulated PLC on the same computer, whole numbers (DINT) read every second,
a tenth of them changing each time. 45 seconds each, after 15 to settle.

| Tags | CPU, of one core | Memory | First read of all | Rows a second | Longest pass | File growth a day |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1,000 | 0.1 % | 8 MB | 19 ms | 100 | 3 ms | 0.2 GB |
| 10,000 | 0.3 % | 21 MB | 41 ms | 1,000 | 16 ms | 1.9 GB |
| 30,000 | 0.6 % | 49 MB | 89 ms | 3,000 | 19 ms | 5.8 GB |

**The logger on a big file.** 30,000 values, 3,000 rows a second, without a PLC. Twenty minutes of logging run
through as fast as it goes; the last ten are measured.

| Rows in the file | Size | Start | A write, usual / longest | Written to disk a day | Last 100 of one value |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 3 million | 0.1 GB | 0.1 s | 1.7 / 44 ms | 60 GB | 62 ms |
| 30 million | 0.7 GB | 0.2 s | 2.4 / 39 ms | 140 GB | 60 ms |

**Deleting.** The same file of 30 million rows, all but the last of each value too old, with 3,000 new ones a
second meanwhile: gone after 24 minutes of logging. A pass took 4 ms, one step of deleting 17 ms at the most,
and one pass in 5,996 over 50 ms (0.18 s). The file stayed at 0.65 GB, and ten minutes of new values went
into the room that was freed.

- The longest pass is a write to disk. Nothing is read from a PLC meanwhile.
- Memory grows for the first ten minutes at most, by some 8 bytes for every row logged in that time.
- A tenth of 30,000 tags changing every second is a lot; real files should grow slower.
- How fast a real PLC answers decides the first read and how many tags fit in a second. The simulator says
  nothing about that.

## Tests

| | |
| --- | --- |
| `bin\data-logger-tests.exe` | The logic and the file, without a PLC. Ten seconds. |
| `bin\data-logger-e2e.exe` | The real program against six simulated PLCs, two and a half minutes. It is killed, stopped and restarted on the way, then every row is compared with the simulator's own journal. |
| `bin\data-logger-e2e.exe measure 10000 45` | The first table above: so many tags, for so many seconds. |
| `bin\data-logger-tests.exe big 30` | The second: a file with so many million rows. Needs 1 GB of disk in `obj\`. With `delete` after it, the deleting. |

Run them from this folder. `bin\data-logger-sim.exe` is the six PLCs by themselves, to try the logger on:
127.0.8.1 to 127.0.8.6. What each does is at the top of `src/sim/sim_main.cpp`.

## Building

`build.bat [debug|release]`, after `library\build.bat` in the same configuration.
