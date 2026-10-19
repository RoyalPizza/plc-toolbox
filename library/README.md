# library

The static library that does all the real work. The CLI and GUI are thin shells over it.

- **Protocols.** Talks to PLCs: the simulator (`sim`) and Allen-Bradley EtherNet/IP
  (`ab-cip`, CompactLogix and ControlLogix). Siemens S7 is next. Written here, no libplctag.
- **Project file.** One SQLite file per project holds the configuration (PLC → group → tag)
  and the logged values.
- **Engine.** A single-threaded tick loop. It polls each group when it is due, keeps one TCP
  connection per PLC, and writes a value row only when a value changes.

## Build

```
library\build.bat [debug|release]
```

Output: `library\obj\plc.lib`. It goes in `obj\`, not `bin\`: across the repo `bin\`
holds only executables. Build it before the CLI or GUI, or run the top-level
`build.bat`, which does everything in order.

## Files

| File | What it is |
| --- | --- |
| `src/plc.h` | Every shared type, enum, and limit. |
| `src/project.h` | Open, create, and edit a project file; query history. |
| `src/engine.h` | The polling loop: `engine_start`, `engine_tick`, `engine_stop`. |
| `src/protocol.h` | The protocol table, plain function pointers, one entry per protocol. |
| `src/sim.h` | The simulated PLC. |
| `src/abcip.h` | Allen-Bradley EtherNet/IP. |
| `src/net.h` | The thin socket layer. |
| `third-party/sqlite/` | SQLite amalgamation, compiled straight in. |

## Using it

```c
Project project;
if (project_open(&project, "line3.plcproj") < 0) { /* plc_last_error() says why */ }
if (engine_start(&project, 5000) < 0) { /* ... */ }
while (project.running)
    engine_tick(&project);
engine_stop(&project);
project_close(&project);
```

## Docs

- Design: `docs/library-design.md` (§5 library, §12 Allen-Bradley).
- Wire reference: `docs/protocol-ethernet-ip.md`.
- What was decided: `docs/decisions.md`.
