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

## S5. To be measured

With 5,000, 20,000 and 70,000 values, 1, 20 and 100 screens, one of them slow and one frozen: the service's
CPU, memory and longest pass, whether logging stays on time, the bytes sent, and how long a value takes from
the PLC to a screen.
