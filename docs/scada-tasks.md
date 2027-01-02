# SCADA — where it is, and what is next

Kept short on purpose. Last changed 2027-01-01, evening. Details are in the documents named here.

## Done

| What | Where |
| --- | --- |
| **Data logger**: reads PLCs, logs changes, 30 days of history, alarms (single bits of a DINT too), a status for every value | `scada/data-logger`, on `main` |
| **PLC test kit 0.2.0**: data logger, speed test, station, probe | GitHub releases |
| **Two ways to feed the HMI screens**, built and measured | branch `scada-service`, not on `main` |

None of it has been on a real PLC yet. The screens have not been tried over a real network.

## The owner decides

**How do the HMI screens get their values?** Every screen gets every value, once a second, in both.

- **Design 1:** the screens connect to the data logger, which has the values in memory.
- **Design 2:** a second service reads them from the SQLite file, and the screens connect to that.

Measured with the real programs and simulated PLCs, all on one laptop, no network. A tenth of the values
changing every second:

| 100,000 tags | 5 screens | 20 screens | 50 screens |
| --- | --- | --- | --- |
| Design 1: usual delay, processor | 0.53 s, 2.7 % | 0.53 s, 3.3 % | 0.54 s, 4.5 % |
| Design 2: usual delay, processor | 0.54 s, 5.1 % | 0.55 s, 5.7 % | 0.56 s, 6.9 % |

| 100,000 tags | Design 1 | Design 2 |
| --- | --- | --- |
| Worst delay | 1.1 s | 1.1 s |
| Memory | 224 MB | 263 MB |
| Written to the disk a day | 62 GB | about 200 GB |
| Programs | 1 | 2 |

Processor is of one core, all programs of the design together. About half a second of the delay is the wait for
the next reading of the PLC. No screen showed a wrong value.

**Recommended: design 1.** Both are fast enough; it is one program and wears the disk a third as much.

## Next, in this order

1. **Monday:** try the test kit on a real PLC. The steps are in `handoff.md` and in the kit.
2. **Choose design 1 or 2.** Then that one goes to `main`. Nothing is merged before.
3. **Talk through the HMI:** screens, colours, buttons that write to a PLC, the editor.
4. **An app to set up the data logger** (`backlog.md` item 8).

## Loose ends on the branch `scada-service`

It is checked out at `D:\royal-git\plc-toolbox-service`.

- Four changed files there are not committed and not tested (`scada/feed/src`: `screen.cpp`, `screen.hpp`,
  `sim/pretend.cpp`, `tests/feed_tests.cpp`).
- One test failed once in four runs on another computer: a screen getting a new list of tags while it runs
  (`test_list_changes`). Cause not known.
- Killing each program, and slow or frozen screens, were tried with made-up values only, not with the real
  logger.
