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

- A screen that has not taken all of the last update when the next is due **is skipped** for that one. It then
  gets the newest. Nothing queues up.
- One that takes nothing for 10 seconds is dropped, and may connect again. **(our choice)**
- A screen's trouble never holds up the PLCs, the logging or another screen.

## S3. First version **(our choice)**

- **It only sends.** Writing to the PLC from a screen comes later: who may do it has to be settled first.
- **Off until turned on:** `serve <file> <port>|off [--address <ip>]`. It has no password, so it belongs on a
  network that is trusted. The README says so.
- At most 200 screens.

## S4. The messages **(our choice)**

Little-endian. Each begins with its size in bytes (4) and its kind (1).

| Kind | From | What |
| --- | --- | --- |
| hello | screen | "PTBX" and the version of this protocol |
| refused | service | why, as text: another version, too many screens |
| list | service | the run's random number, the list's number, every PLC's name, every value's PLC, name and type, every alarm's texts and severity, the severities with their colours |
| update | service | the run's number, the list's number, the time; each PLC's state; the number of values, then status (1) and value (8, or length and text) of each, in the order of the list; the number of active alarms, then the number of each and when it began |

- An update that goes by another list, or has another count, is not used. The service sends the new list
  first whenever it changes: a program change in the PLC, for example.
- No update for 3 seconds: the screen says that it lost the connection, and shows nothing as if it were live.
- Everything from the network is taken as hostile, on both sides.

## S5. Two designs, to be compared

The owner wants numbers before choosing, and may drop either.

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

## S6. The pretend screens

`screen-sim.exe`: any number of screens in one program. Each does what a real one would: connects, takes the
list, checks every update (right list, right count, none older than the last), and applies all values. Some
can be made slow or frozen. It draws nothing.

**On a second computer** it is started once and then waits: `screen-sim --wait <address>`. It connects to
the computer under test, which tells it what to run and gets the results back. So nobody has to go to the
second computer between tests, only the computer under test needs a hole in its firewall, and no program but
this one runs for somebody else. It takes only the commands of this test, nothing else.

## S7. What is measured

5, 20 and 50 screens (most sites have about 5; 20 is a lot; 50 is overkill), with 5,000, 20,000 and 70,000
values, a tenth of them changing every second. For each design:

- the delay from the moment a value changes in the simulated PLC to the moment a screen has it: usual and
  worst. Between two computers only with their clocks compared first, over the same connection;
- processor, memory and longest pass of each program, and whether logging stays on time;
- bytes a second, and updates skipped;
- one slow and one frozen screen: does anybody else notice;
- the service stopped and started again: how long until every screen is right.

First on one computer, then over a real network between two.
