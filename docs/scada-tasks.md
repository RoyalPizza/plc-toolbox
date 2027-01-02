# SCADA — where it is, and what is next

Kept short on purpose. Last changed 2027-01-02, morning. Details are in the documents named here.

## Done

| What | Where |
| --- | --- |
| **Data logger**: reads PLCs, logs changes, 30 days of history, alarms (single bits of a DINT too), a status for every value | `scada/data-logger`, on `main` |
| **PLC test kit 0.2.1**: data logger, speed test, station, probe | GitHub releases |
| **Feeding the HMI screens**: the data logger sends every value to every screen, once a second | `scada/feed` and `datalogger serve`, on `main` |

None of it has been on a real PLC yet. The screens have not been tried over a real network.

## Decided on 2027-01-02

**The screens connect to the data logger: design 1.** One program, and with 100,000 tags and 20 screens 0.53 s from the
PLC to the screen, 3.4 % of a processor core and about 280 GB written to the disk a day (`scada-sizing.md`). Design 2, a service in between, is in
`scada-design-2.md`, with how to change to it.

## Next, in this order

1. Try the test kit on a real PLC. The steps are in `handoff.md` and in the kit.
2. **Talk through the HMI:** screens, colours, buttons that write to a PLC, the editor.
3. **An app to set up the data logger** (`backlog.md` item 8).

## Not tried

- Anything on a real PLC.
- The screens over a real network, or on a second computer. `scada/feed/README.md` says how to measure that.

Killing the logger, and slow and frozen screens, were tried with the real programs: no change was lost, and no screen
showed a wrong value.
