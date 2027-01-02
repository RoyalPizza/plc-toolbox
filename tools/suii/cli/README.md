# suii-cli

`suii-cli.exe`, Suii without a window: the one-shot command tool. Every command opens the project, does one thing,
prints, and exits. It is a thin shell over the library, and the library's test harness.

## Build

```
tools\suii\cli\build.bat [debug|release]
```

Needs `library\obj\plc.lib` first. Output: `tools\suii\cli\bin\suii-cli.exe`.

## Usage

```
suii-cli <command> <project> [args...]
```

| Command | Arguments |
| --- | --- |
| `version` | |
| `help` | `[command]` |
| `create` | `<project>` (overwrites without asking) |
| `info` | `<project>` |
| `list` | `<project>` |
| `add-plc` | `<project> <name> <protocol> <address>` |
| `add-group` | `<project> <plc> <name> <period_ms>` |
| `add-tag` | `<project> <plc> <group> <name> <type>` |
| `del-plc` | `<project> <plc>` (deletes everything under it) |
| `del-group` | `<project> <plc> <group>` |
| `del-tag` | `<project> <plc> <group> <tag>` (and its history) |
| `browse` | `<project> <plc>` (prints, adds nothing) |
| `read` | `<project>` (reads every tag once, records nothing) |
| `health` | `<project>` |
| `run` | `<project> [seconds]` (polls and records) |
| `write` | `<project> <plc> <group> <tag> <value>` |
| `history` | `<project> <plc> <group> <tag> [seconds]` |

Protocols: `sim`, `abcip`, `s7`. Tag types: `bool`, `int`, `dint`, `real`.
Project files are named `*.plcproj` by convention.

`read` and `health` never record. `run` and `write` drive the engine, so they do.

Exit codes: `0` success, `1` error (message on stderr), `2` `health` ran but found problems.

## Example

```
suii-cli create test.plcproj
suii-cli add-plc test.plcproj sim1 sim local
suii-cli add-group test.plcproj sim1 fast 100
suii-cli add-tag test.plcproj sim1 fast Counter dint
suii-cli run test.plcproj 10
suii-cli history test.plcproj sim1 fast Counter
```

## Docs

Design: `docs/cli-design.md` (§6).
