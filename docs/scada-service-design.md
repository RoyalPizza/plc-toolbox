# The service and its screens — Design

How the data logger sends live values and active alarms to screens. On the branch `scada-service`. Settled
with the owner on 2027-01-01 unless marked **(our choice)**. Where it comes from: `backlog.md` §14.

## S1. What it is

- The data logger opens **one TCP port**. Every screen connects to it. There is no server in between, and
  no database: the values are in the logger's memory.
- **It pushes.** A screen says hello once; from then on it gets everything, every second. It asks for
  nothing, whichever picture it is showing.
- **Everything:** all live values and all active alarms, the same bytes for every screen, packed once. No
  subscriptions, no "what changed", no update numbers.
- History and reports are not sent. Names and alarm texts go once, when connecting.
- A screen colours by tag values, never by alarms.

## S2. Never waiting for a screen

The port runs in the logger's own loop, in a file of its own, with no thread.

- A screen that is still taking an update when the next is ready goes on with the one it has. When it is done
  it gets the newest there is by then, at once; what came between **is skipped**. Nothing queues up.
- One that takes nothing for 10 seconds is dropped, and may connect again. So is one that needs over a minute
  for one message, says no hello within 10 seconds, or sends anything after it. **(our choice)**
- One pass of the loop sends at most 4 MB, and the screens take turns at going first. So fifty screens that
  connect at once to 300,000 names do not hold anything up.
- A screen's trouble never holds up the PLCs, the logging or another screen.

## S3. First version **(our choice)**

- **It only sends.** Writing to the PLC from a screen comes later: who may do it has to be settled first.
- **Off until turned on:** `serve <file> <port>|off [--address <ip>]`. It has no password, so it belongs on a
  network that is trusted. The README says so.
- At most 200 screens.

## S4. The messages **(our choice)**

Little-endian. Each begins with its size in bytes (4) and its kind (1). To the byte: `scada/feed/src/messages.hpp`.

| Kind | From | What |
| --- | --- | --- |
| hello | screen | "PTBX" and the version of this protocol |
| refused | service | why, as text: another version, too many screens |
| list | service | the run's random number, the list's number, every PLC's name, every value's PLC, name and type, every alarm's PLC, tag, message and severity, the severities with their colours |
| update | service | the run's number, the list's number, the time; each PLC's state, mode and error; the number of values, then status (1) and value (8, or length and text) of each, in the order of the list; the number of active alarms, then the number of each and when it began |

- An update that goes by another list, or has another count, is not used. The service sends the new list
  first whenever it changes: a program change in the PLC, for example.
- No update for 3 seconds: the screen says that it lost the connection, and shows nothing as if it were live.
- Nothing at all for 10 seconds: it closes the connection and connects again. A service whose computer died or
  whose cable was pulled never says goodbye. Bytes of a large message on a slow link count as something.
- The logger's port is taken or not there yet when it starts: it logs, and tries the port again every 5 seconds.
- The relay (S5) finds a round older than 3.5 seconds when it starts: nothing is live, and it says to turn on
  `save-live`.
- **Known:** an update that took over 3 seconds to arrive, on a very slow link, is shown as live.
- Everything from the network is taken as hostile, on both sides.

## S5. Two designs, to be compared

Both are built; the numbers are in S11. The owner chooses, and the other goes.

- **1, direct:** screens connect to the data logger (S1 to S4).
- **2, a service in between:** a small program of its own reads the logger's SQLite file, keeps the values in
  memory, and sends the same messages to the screens. It is the only reason for which such a program would be
  worth it, perhaps with OPC on top later. No OPC in this test.

Both speak S4, so the same pretend screens test both, and the code that feeds screens is one file used by
both programs.

**The delay of design 2.** Read once a second, written once a second and sent once a second, each at its own
moment, a value can be two seconds late or more. So nothing runs on a clock of its own: the logger writes when
a round of reading is done, the service in between looks every few milliseconds whether the file changed
(`PRAGMA data_version`, which costs next to nothing and needs no pipe), and reads and sends at once. **(our
choice)** Design 1 sends when a round is done as well. What is left of the delay is measured.

**When a round is done. (our choice)** Every PLC with the same rate begins its round at the same moment, on whole
multiples of the rate. When all have answered, that is the moment, once a second. A PLC that is away is not
waited for, and one that is slow for half a second at most: its values then come with the next update.

**How they are built**

| | 1, direct | 2, a service in between |
| --- | --- | --- |
| Turned on by | `datalogger serve <file> <port>` | `datalogger save-live <file> 1`, and `relay <file>` |
| Code | `scada/data-logger/src/serve.cpp` | `scada/relay/src/main.cpp`, and the marks in `serve.cpp` |
| How things are now is saved | every 60 s and at a clean stop, `save-live` | every second, it is how the values get across |
| The logger dies | the connections close at once, and every screen knows | the relay sees no sign of life for 3.5 s, and tells the screens that nothing is live |
| The service dies | the same: it is the logger | the connections close, logging goes on |

- In design 1 the screens come first and the file after, in the next pass of the loop.
- In design 2 the logger writes `live_round` in `meta` when a round is whole in the file, and `live_list`, which
  changes whenever there are other values. The relay reads only whole rounds, each in one view of the file.
- In design 2 the relay can also be on for a logger that has a port: both can run at once, and the test does that.

## S6. The pretend screens

`screen-sim.exe`: any number of screens in one program. Each does what a real one would: connects, takes the
list, checks every update (right list, right count, none older than the last), and applies all values. Some
can be made slow or frozen. It draws nothing.

**On a second computer** it is started once and then waits: `screen-sim --wait <address>`. It connects to
the computer under test, which tells it what to run and gets the results back. So nobody has to go to the
second computer between tests, only the computer under test needs a hole in its firewall, and no program but
this one runs for somebody else. It takes only the commands of this test, nothing else.

## S7. What is measured

5, 20 and 50 screens (most sites have about 5; 20 is a lot; 50 is overkill), with 20,000, 50,000, **100,000**
and 300,000 values, a tenth of them changing every second. 100,000 is the one that counts. For each design:

- the delay from the moment a value changes in the simulated PLC to the moment a screen has it: usual and
  worst. Between two computers only with their clocks compared first, over the same connection;
- processor, memory and longest pass of each program, and whether logging stays on time;
- bytes a second, and updates skipped;
- one slow and one frozen screen: does anybody else notice;
- the service stopped and started again: how long until every screen is right.

`scada-compare.exe` does it, with the real programs. Every value of its simulated PLCs is the time at which it
last changed, so the delay of every single change is counted, from the PLC to the screen.

First on one computer, then over a real network between two.

At 9 bytes a value, 100,000 values to 50 screens are 45 MB a second, and 300,000 are 135: more than gigabit
carries. Updates are skipped then, and nothing else may suffer.

## S8. The files

`scada/feed/`, a folder of its own, because both designs use it:

| | |
| --- | --- |
| `src/feed.hpp`, `.cpp` | The service's side: the port, the screens, packing. Knows nothing of SQLite, PLCs or the logger |
| `src/messages.hpp`, `.cpp` | The bytes of S4, for both sides |
| `src/screen.hpp`, `.cpp` | A screen's side: connects, takes the list and the updates, checks them. The real screens will use it too |
| `src/sim/` | `screen-sim`, `feed-stand-in` (a service with made-up values) and `feed-bench`, which conducts them; `feed-plcs` (simulated PLCs) and `scada-compare`, which conducts the real programs |
| `src/tests/` | `feed-tests` |

A program that serves screens compiles `feed.cpp` and `messages.cpp` itself. `library/src/net.hpp` gained a
send that does not wait and a sleep on any number of sockets.

## S9. Using it in a program

1. `feed_create`, `feed_listen`, and `feed_set_list` with the PLCs, tags, severities and alarms. `feed_set_list`
   again whenever any of that changes.
2. When a round of reading is done: `feed_update` with plain arrays, one value for each tag of the list in its
   order, one state for each PLC, and the active alarms by their number in the list. It copies what it needs.
3. Every pass of the loop: `feed_tick`. It never waits. When it returns true it has more to do, so do not sleep.
4. To sleep: `feed_watch` adds its sockets to the program's own, and `net_watch` wakes when one of them has
   something.

`feed_update` refuses a round that does not fit the list, so a list that changed in the PLC must be given first.

## S10. First numbers, 2027-01-01

With the stand-in, whose values change in the moment they are sent: this is the feed alone, no PLC and no
logger. One computer (i7-13650HX), loopback, release build, 5 seconds each. Delay: from the change to a screen
having looked at every value. All pretend screens share one thread, so the last of 50 waits for the other 49;
fifty real ones do not.

| Screens | Values | Core | Memory | Longest pass | MB/s | Skipped | Delay usual | worst | All right after |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 5 | 20,000 | 0.1 % | 8 MB | 1.0 ms | 0.9 | 0 | 0.8 ms | 1 ms | 11 ms |
| 20 | 20,000 | 0.3 % | 9 MB | 2.8 ms | 3.6 | 0 | 4 ms | 8 ms | 32 ms |
| 50 | 20,000 | 0.5 % | 8 MB | 4.2 ms | 9 | 0 | 7 ms | 18 ms | 94 ms |
| 5 | 50,000 | 0.2 % | 13 MB | 1.5 ms | 2.3 | 0 | 2 ms | 6 ms | 50 ms |
| 20 | 50,000 | 0.2 % | 13 MB | 1.8 ms | 9 | 0 | 5 ms | 13 ms | 110 ms |
| 50 | 50,000 | 0.6 % | 13 MB | 2.0 ms | 23 | 0 | 12 ms | 33 ms | 210 ms |
| 5 | **100,000** | 0.2 % | 22 MB | 1.5 ms | 4.5 | 0 | 4 ms | 7 ms | 50 ms |
| 20 | **100,000** | 0.5 % | 22 MB | 1.8 ms | 18 | 0 | 12 ms | 26 ms | 236 ms |
| 50 | **100,000** | 1.1 % | 22 MB | 1.6 ms | 45 | 0 | 28 ms | 56 ms | 493 ms |
| 5 | 300,000 | 0.5 % | 55 MB | 3.3 ms | 14 | 0 | 11 ms | 23 ms | 173 ms |
| 20 | 300,000 | 1.5 % | 58 MB | 2.5 ms | 56 | 2 | 37 ms | 163 ms | 678 ms |
| 50 | 300,000 | 3.5 % | 58 MB | 3.5 ms | 139 | 37 | 87 ms | 199 ms | 1.7 s |

"Core" is the service's own work, in percent of one core. What Windows does for the network outside the program
is not in it.

- **A pretend gigabit** (all screens together take at most 112 MB a second). 50 screens with 100,000 values:
  each still gets one a second, 0.4 s late usually and 0.7 at worst, as 45 MB need that long. With 300,000:
  352 updates skipped in 15 s, those that arrive are 1.9 s late usually and 2.6 at worst, and every one is right.
  The service's longest pass stays under 3 ms.
- **One slow and one frozen screen** beside 20 good ones, 100,000 values: the slow one got 6 updates in 25 s,
  the frozen one was dropped, the others lost nothing.
- **Started again:** 20 screens with 100,000 values are right 0.2 s after the service starts, when their next
  knock comes soon. They knock once a second.

The two designs with the real programs: S11. A real network is not measured yet.
