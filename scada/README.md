# scada

The SCADA: a data logger, and a 2D HMI to draw screens, bind them to tags, and run them. Not a market
product.

**Status:** the data logger works, on simulated PLCs so far. The HMI is design only: its design doc is
a draft, and each `hmi-` project below is a compiling stub (about 20 lines each).

| Project | What it will be |
| --- | --- |
| [`data-logger`](data-logger/README.md) | Polls PLCs, writes what changed to a SQLite file, raises alarms. Built on the repo's shared `library/`. |
| [`feed`](feed/README.md) | Live values and alarms from the service to its screens, and pretend screens to measure it with. |
| [`relay`](relay/README.md) | A program between the logger's file and the screens. To be compared with the logger's own port; one of the two goes. |
| `hmi-library` | Shared code: project model, tags, expressions, the play/run path. Most of the code goes here. |
| `hmi-editor` | Desktop editor for screens and projects. |
| `hmi-cli` | Command-line tool. Can build a whole project without the editor, and is the test harness. |
| `hmi-runtime-server` | Thin. Reads tag values from connections and streams them over TCP. |
| `hmi-runtime-client` | Loads a project, draws screens, evaluates bindings from the server's values. |

The four `hmi-` executables link `hmi-library`.

## Build

```
scada\build.bat [debug|release|clean]
```

`hmi-library` builds first, then the four `hmi-` executables, then `data-logger`, `feed` and `relay`. Each project also has its own
`build.bat`. Output goes to each project's `bin\`: `<name>.exe` for release,
`<name>_debug.exe` for debug.

Needs the submodules (`git submodule update --init --recursive`): `hmi-editor` uses Dear
ImGui's **docking** branch, and `hmi-library` uses tomlc17.

`build_config.bat` finds MSVC and sets the flags. It is the scada copy of the root
`setup_msvc.bat`; they are to be merged (`docs/overview.md` §13.3).

## Docs

Design: `docs/datalogger-design.md` for the data logger, `docs/scada-service-design.md` for the feed, `docs/scada-design.md` for the HMI.
