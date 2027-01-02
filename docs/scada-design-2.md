# Design 2: a service between the data logger and the screens

**Not used.** The owner chose design 1 on 2027-01-02: the screens connect to the data logger itself
(`scada-service-design.md`). Design 2 was built and measured as well, and worked. This is what it was, when it
would be worth changing to, and how to get it back.

## What it is

```
PLC -> data logger -> SQLite file -> relay -> screens
```

`relay.exe` is a small program of its own. It reads the logger's file, keeps the values in memory and sends them
to the screens once a second. It never writes, and the logger does not know of it. It sends the same messages as
design 1, with the same code (`scada/feed`), so a screen cannot tell which of the two it is connected to.

## How it works

- The logger writes how everything is now into `tag_values_live` every second (`datalogger save-live <file> 1`),
  when a round of reading is done. In design 1 once a minute is enough.
- It then sets two numbers in `meta`: `live_round`, when the round was whole in the file, and `live_list`, which
  changes when there are other tags.
- The relay asks every 5 ms whether the file changed (`PRAGMA data_version`, which costs next to nothing). It
  reads only whole rounds, each in one view of the file, and sends at once. No second clock, no added wait.
- No sign of life from the logger for 3.5 s: it tells the screens that nothing is live. The same for a round
  that is that old when it starts.
- It must run on the computer with the file: SQLite's WAL mode does not work over a network share.

## The two compared

100,000 values, a tenth changing every second, real programs, simulated PLCs, one laptop, no network.

| | Design 1 | Design 2 |
| --- | --- | --- |
| Programs | 1 | 2 |
| Usual delay, PLC to screen: 5, 20, 50 screens | 0.53, 0.53, 0.55 s | 0.55, 0.55, 0.56 s |
| Worst delay | 1.1 s | 1.1 s |
| Processor, of one core: 5, 20, 50 screens | 2.7, 3.4, 4.5 % | 5.1, 5.5, 6.9 % |
| Memory | 223 MB | 263 MB |
| Written to disk a day | 55 GB | 199 GB |
| Logger killed: screens know | at once; after 3 s if its computer died | after 3.5 s |
| The part that feeds the screens dies | it is the logger: logging stops as well | logging goes on |
| That part gets an update | restart the logger, a short gap in the history | logging goes on |

No wrong value and no lost change in either. Memory and disk are of short runs on a new file. Over full hours design 1
writes about 280 GB a day and design 2 about 700 (`scada-sizing.md`), as rows are also moved and deleted; the hour of new
rows that the logger keeps track of comes on top, in both.

In both the screens have nothing live while the logger is down. Design 2 does not help with that.

## When to change to it

- The part for the screens changes often, and a gap of seconds in the history for each update is too much.
- A program between the logger and others is wanted anyway, such as an OPC server.
- Feeding the screens turns out to disturb the logging. It did not in any test: slow, frozen and disconnecting
  screens, fifty at once.

It costs more writing to the disk. Look at the rating of the SSD first (`scada-sizing.md`).

## Getting it back

The tag **`scada-design-2`** is the last version with both designs, built and tested. Both could run at once on one
logger, and a test compared them.

1. `git checkout scada-design-2 -- scada/relay`
2. From the same tag, `store_mark_round` and `store_read_round` (`scada/data-logger/src/store.cpp`, `.hpp`), and the
   call of the first in `serve_after` (`src/serve.cpp`).
3. In `scada/build.bat`: `relay` after `feed`.
4. `datalogger save-live <file> 1`, `datalogger serve <file> off`, then `relay <file> --address <ip>`.

`relay-tests` comes with the folder. For measuring both, take `scada/feed/src/sim/compare.cpp` from the tag; here it
is `serve_bench.cpp`, without design 2. The screens need no change.
