# scada

A 2D SCADA HMI: draw screens, bind them to tags, and run them. Not a market product, and not
the historian or alarm parts of a SCADA package.

**Status:** design only. The design doc is a draft, and each project below is a
compiling stub (about 20 lines each).

| Project | What it will be |
| --- | --- |
| `hmi-library` | Shared code: project model, tags, expressions, the play/run path. Most of the code goes here. |
| `hmi-editor` | Desktop editor for screens and projects. |
| `hmi-cli` | Command-line tool. Can build a whole project without the editor, and is the test harness. |
| `hmi-runtime-server` | Thin. Reads tag values from connections and streams them over TCP. |
| `hmi-runtime-client` | Loads a project, draws screens, evaluates bindings from the server's values. |

All four executables link `hmi-library`.

## Build

```
scada\build.bat [debug|release|clean]
```

`hmi-library` builds first, then the four executables. Each project also has its own
`build.bat`. Output goes to each project's `bin\`: `<name>.exe` for release,
`<name>_debug.exe` for debug.

Needs the submodules (`git submodule update --init --recursive`): `hmi-editor` uses Dear
ImGui's **docking** branch, and `hmi-library` uses tomlc17.

`build_config.bat` finds MSVC and sets the flags. It is the scada copy of the root
`setup_msvc.bat`; they are to be merged (`docs/overview.md` §13.3).

## Docs

Design: `docs/scada-design.md`.
