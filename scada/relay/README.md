# relay

Reads a data logger's file and sends everything in it to screens, once a second. It only reads, and the logger
does not know of it. Design: [docs/scada-service-design.md](../../docs/scada-service-design.md), S5.

**One of two ways, and only one will stay.** The other is the data logger's own port, `datalogger serve`, which
needs no program in between. The numbers of both are in S11 of the design.

```
datalogger save-live line.datalog 1
datalogger run       line.datalog
relay                line.datalog [--port 47110] [--address 127.0.0.1]
```

- It must run on the computer that has the file: SQLite's WAL mode does not work over a network share.
- When the logger stops or dies, the screens keep the last values and are told that none of them is live.
- **There is no password.** Without `--address` only this computer can connect.

## Build

`build.bat [debug|release]`, after `library`. `bin\relay-tests.exe`, run from this folder with `data-logger`
built, puts a screen on each of the two ways and compares everything they are told, for a good minute.
