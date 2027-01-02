# Backlog

What the owner asked for, in the order it came in, and who is on it. Ideas land here first. Once one
is settled it moves to its design doc and `tasks.md`, and its entry here goes.

Status: **idea** (talk first), **ready** (clear enough to build), **building**, **review** (built, the
owner has not seen it), **done**.

| # | What | Status |
| --- | --- | --- |
| 1 | Library usable without the database, and writes that do not wait | review |
| 2 | Station test app | review |
| 3 | Speed test for the real PLC (Monday 2027-01-04) | review |
| 4 | Bulk reading for the data logger: tens of thousands of tags, UDTs (`library/src/bulk.hpp`) | review |
| 6 | Virtual PLC in C++, and a simulator for each app | review |
| 5a | Data logger, with its own simulator of six PLCs (`datalogger-design.md`) | review |
| 7 | Alarms on the bits of packed DINTs, and loading thousands of alarms from a list | review |
| 9 | Members of one UDT added one by one are read as one | done |
| 10 | A status code for every tag and value, in place of good/bad | review |
| 11 | Alarm names, descriptions, and severities with colors | review |
| 12 | Live and historical data kept apart | review |
| 13 | Counters, from the history | review |
| 15 | The service reads the wear of its own SSD and raises an alarm | idea |
| 8 | An app to set up the data logger | idea |
| 14 | How the SCADA's programs fit together: one service, and screens that talk to it | feeding the screens: done. The rest: design talk |
| 5 | SCADA: screens, colours, editor, runtime | idea, the owner will explain |

## 1. The library under an app

- The library gives the protocol, with as little in between as possible. What a value means belongs to
  whoever uses it.
- **App style:** a few tags, "this changed" events, writes that report back. No thread per request and
  no waiting: the screen must not freeze on the network.
- **Bulk style** (item 4): constant polling of a great many tags, for services.
- An app that records nothing must not carry SQLite.

## 2. Station test app

A single-purpose operator station, to prove the app style. Real ones are like a baggage station at an
airport: hard-coded for one flow.

- Top right: an **Enable / Disable** button. Enabled means an operator is there. Written to the PLC.
- **Heartbeat** from the moment the app runs, enabled or not. The app only writes: true, false, true,
  every 3 to 5 seconds. The PLC decides the app is gone when it has not changed for a while. No
  handshake, so no timer trouble in the PLC.
- The PLC gives a **DINT**. Zero means there is nothing.
  - Disabled: the number shows, and nothing can be done about it.
  - Enabled with no number: "waiting on data".
  - Enabled with a number: it shows, with a **Clear** button.
- **Clear** writes `.Clear` true. The PLC sets `.Clear` back to false and the number back to 0, and the
  screen follows.
- One UDT for all of it.

## 3. Speed test

Reads more and more tags from a real processor and reports the rate, one tag at a time and as whole
arrays. Never writes. Its numbers decide how item 4 is designed.

## 6. Virtual PLC

- **No simulator in Python.** Not one.
- The library holds a virtual PLC: a server that speaks the real Allen-Bradley protocol, so an app
  connects to it as to a processor.
- **No generic simulator and no settings file.** The library supports simulating; each simulator is a
  small C++ program written for one purpose, with the PLC's side of it in code: watch a heartbeat, set
  a bool back.
- One for each tool that talks to something, one for the station, and several for the SCADA, one per
  thing being tested. One program can run several PLCs: a data logger against six.
- The Python fakes are all gone.

Order of work:

1. The virtual PLC module in the library, tested with six in one program. *done*
2. Simulators for the speed test and the station. *done*
3. The library tests move onto it; `fake_logix.py` goes. *done*
4. `enip-scan` simulator: devices with port counters, ring state, connection counters and POINT I/O, and
   the adapter web pages. Its Python fakes go. *done*
5. `enet-tool` keeps its own C++ fake device: the library's serves tags, and this tool needs address
   setup. Its gaps are filled. *done*
6. `abb-plc`: `ac500-sim.exe`, with PROFINET and ARP frames over loopback in place of a network card.
   *done*
7. SCADA simulators, as its parts get designed.

## 5a. Data logger

Moved to `datalogger-design.md`, with the choices that were ours and the other routes.

## 7. Packed alarms

One of the owner's projects has about 70,000 alarms over three PLCs, most of them bits packed into DINTs.

- The logger reads the DINT once and takes the bits apart itself.
- An alarm is written as in Studio, `Faults[12].3`. In the file the bit has a column of its own, beside the
  name of the DINT, so that nothing has to parse names.
- Arrays: add `Faults` and the whole array is read in blocks; each element is a value of its own,
  `Faults[12]`.

## 8. An app to set up the data logger (design talk, nothing to build yet)

- Brings in tags from the PLC, and sets up groups, deadbands and alarms. Maybe from a CSV too, but mostly
  an app.
- **Types are not configuration.** The PLC is asked. An alarm that does not fit what the tag turns out to be
  (over 1,000, on a bool) does nothing and is reported. The owner likes this, as long as it does not get in
  the way of how things are stored.
- Proposed: the app gets each tag's type when it lists the PLC's tags, so it can offer only the alarms that
  fit. `tags` gets a column with the type last seen, filled in by the programs and never by hand, so that
  the app can show "UDT" without being connected.
- Open: setting up without a PLC at hand. A Studio export would have to give the tags and types.

## 9. Members read together (settled 2027-01-01)

- **One row per member.** Whoever sets up the logger adds plain tags and does not think about UDTs. Each can
  have its own alarms and settings, and only the ones wanted are added.
- The logger sees which of them are in the same UDT and reads that UDT once. One member of a big UDT is
  still read by itself, when that is cheaper.
- Members are matched by name with the PLC's definition, never by order. Where each one sits is worked out
  once, when connecting, and again when the PLC's change markers say that the program changed.

## 10. Status codes

A small, fixed set of numbers: 0 never read, 1 good, 2 PLC offline, 3 not found, 4 refused, 5 can't be used,
6 logger was off. On every logged value, and on every tag as its status now with the error text beside it.

To find out on a real PLC: what a tag with External Access None looks like. Probably just not found.

## 11. Alarms, as the owner described them

- The logger makes the alarms itself. A second service reading the database for that would be silly.
- **No alarm begins unless the tag's status is good.** A lost connection gives bad status, never an alarm.
- An alarm has a name, a description and a severity; a severity has a color. Plain tables, few joins.
- Never two active at once. Active and past ones are in two tables, see 12.

## 12. Live and historical data

- **Live data is one row per tag, overwritten.** It does not grow. Screens read it every second or so.
- **Historical data is slow, for reports.** Everything has a history, 30 days by default; a tag can keep its
  own longer. `tag_values_live` and `tag_values_history`.
- **Except what is only there for alarms:** a bool, or a DINT of packed bits. Their history is the alarm: when
  it was set and when it cleared.
- **Alarms:** the active ones in one table, the cleared ones in another. An alarm moves at the moment it
  clears, so it is always in exactly one of them and a screen never has to merge the two. The owner also
  thought of moving them at midnight; this way there is no job that can be missed.
- A year of data is another matter, to be thought about when it comes up.

## 13. Counters

- No table for counters and no stored deltas: the raw values are in the history, and a report works it out.
- Last minus first is wrong when the counter was reset in between, so the report goes through the changes:
  up adds the difference, a drop is a reset and adds the new value.
- If reports over many counters and months turn out slow: hourly totals, then.
- Open: does any counter count down on purpose? For those only a drop to zero would be a reset.

## 14. How the SCADA's programs fit together (design talk)

**Settled 2027-01-02: the screens connect to the data logger** (`scada-service-design.md`). Built.

Agreed so far:

- **Live values do not go through a database.** The data logger has them in memory; screens get them from it
  over TCP. SQLite keeps the setup, the history and the alarms.
- **Writes go the same way:** screen to service to PLC, and the result back. A screen has no code for PLCs.
- **No separate SCADA server.** `hmi-runtime-server` in `scada-design.md` would fall away.
- When the service is gone, a screen says that it lost the connection to the server.

Proposed, the owner has not answered yet:

- The service does only what must never stop or needs the PLC: PLCs, live values, alarms, history, writes.
  The editor, the setup app and reports are programs of their own.
- The service also hands out the screens: one folder with a version; clients keep a copy.
- Dedicated stations talk to the PLC directly with the library, and do not depend on the service.
- OPC later, for other people's software only. A database server later, for history and reports.

Size, from the owner: a screen can show a whole conveyor layout, so thousands of tags, not a couple of
hundred. Count on 5,000 tags a screen and 20 screens.

**Colours** (design talk). Two ways, and both are needed: the PLC sends a number for the state, or the
screen works it out from bools. Proposed: one ordered list of rules for each *type* of thing, the first
that fits wins; each conveyor only says which one it is. A thing whose status is not good is shown as
unknown, never in its last colour.

**Keeping screens in step.** The owner has had screens go out of sync because of missed updates, and asked
whether simply sending everything would do. Measured 2027-01-01 on one computer, no real network, a tenth of
the tags changing, once a second:

| Screens x tags each | Everything: service, traffic | Changes only |
| --- | --- | --- |
| 20 x 5,000 | 0.5 ms, 0.9 MB/s | 0.4 ms, 0.1 MB/s |
| 100 x 5,000 | 2.7 ms, 4.5 MB/s | 1.7 ms, 0.6 MB/s |
| 20 x 70,000 | 7 ms, 12.6 MB/s | 4 ms, 1.7 MB/s |

So: **a screen gets all its values every second.** A missed one is right again a second later, and a new
screen, a lost connection and a restart need nothing special. Only if a network is too slow for it (100
megabit with every tag on every screen, a VPN): send what changed since a number the screen gives, each
change taking the next number.
Times are 64-bit milliseconds in UTC, for people to read, never for keeping in step.

**What is sent** (design talk; the owner's preference). Every screen gets *all* values and all active alarms,
every second, whatever it is showing, like an immediate mode UI. So every screen gets the same bytes, packed
once, and there are no subscriptions. On connecting it gets the list of tags with their types, once; after
that only value and status (9 bytes for a number), in the order of the list. Each message says which list it
goes by and how many values it has; a screen that finds a difference asks for the list again. History and
reports are asked for separately.

Recommended for a site: gigabit at the service's computer, and two network ports, one for the PLCs and one for
the screens.

Decided: **everything, every second, no update numbers.** They would only be there because things are skipped.
Packed alarm DINTs are sent like any other value, so a screen can colour by a state number from the PLC or by
bits, and a site can mix both. Names and alarm texts go once, on connecting.

A one-page guide to sizing a site is wanted at the end. The facts for it are collected in `scada-sizing.md`.

Sizes for the benchmarks, from the owner: 20,000, 50,000, **100,000** and 300,000 tags, with 5, 20 and 50
screens.
