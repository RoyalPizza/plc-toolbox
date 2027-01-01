# Station

A test app for the library: a one-job operator station, the way a real one would be written. It is
hard-coded for its flow, has one thread, and never waits for the network (`library/src/live.hpp`).

- **Enable / Disable**, top right: whether an operator is there. It starts disabled.
- The PLC gives a number. Zero means there is none.
- Disabled, the number shows and nothing can be done about it.
- Enabled, it shows with a **Clear** button. With no number it says it is waiting on data.
- A **heartbeat** runs for as long as the app does, enabled or not.

## Running

1. `bin\station-plc.exe` is a simulated PLC for it, on 127.0.0.25.
2. `bin\station.exe`. The first run writes `station.ini` beside the exe, set to the simulated PLC.
3. For a real one, put its address and the name of the tag in `station.ini`.

`station.log` beside the exe has every press, every number and every lost connection.

## The PLC side

A UDT, and a controller tag of it called `Station`:

| Member | Type | Written by |
| --- | --- | --- |
| `Enabled` | BOOL | The app. The PLC may turn it off; the screen follows. |
| `Heartbeat` | BOOL | The app: on, off, on, every 3 seconds. |
| `Number` | DINT | The PLC. 0 is no number. |
| `Clear` | BOOL | The app sets it, the PLC resets it. |

In a periodic or continuous task, as structured text. `BeatTimer` is a `FBD_TIMER`, the rest are
ordinary tags:

```
// The app is there for as long as its heartbeat keeps changing.
BeatChanged := Station.Heartbeat XOR LastBeat;
LastBeat := Station.Heartbeat;
BeatTimer.PRE := 10000;
BeatTimer.TimerEnable := NOT BeatChanged;
TONR(BeatTimer);
StationAlive := NOT BeatTimer.DN;
IF NOT StationAlive THEN
    Station.Enabled := 0;
END_IF;

// The operator is done with the number.
IF Station.Clear THEN
    Station.Number := 0;
    Station.Clear := 0;
END_IF;
```

Zero `Number` before resetting `Clear`, as above: the app takes `Clear` going off as done.

The app writes `Enabled` half a second after its first heartbeat, so that this program has seen the
heartbeat and lets `Enabled` stand.

### One thing a BOOL cannot do

`Clear` does not say which number it means: the PLC clears whatever it holds when the write arrives.
The app narrows that down. It holds the button for a second after a new number, reads the number once
more right before writing, and sends nothing while `Clear` is still on. What is left is one round trip,
a few milliseconds.

A `ClearNumber` DINT instead of `Clear` would close it: the app writes the number it means, and the PLC
clears only if that is the number it has. Worth it if clearing the wrong one matters.

## Checks

`build.bat` builds all three and runs `bin\station-tests.exe`: the whole flow against the simulated
PLC, in one process. To look at the window without touching it:

```
bin\station.exe --enable 1000 --clear 4000 --screenshot out.bmp --delay 4200
```
