# feed

Sends every live value and every active alarm of a service to its screens, once a second, over TCP. Design,
messages and numbers: [docs/scada-service-design.md](../../docs/scada-service-design.md).

`src/feed.hpp` is the service's side, `src/screen.hpp` a screen's. Neither waits for anything. The data
logger uses it when it is given a port: `datalogger serve`.

**There is no password.** Whoever reaches the port sees every value. It belongs on a network that is trusted.

## Trying it

```
build.bat release
bin\feed-stand-in --values 100000
bin\screen-sim 127.0.0.1 --screens 20 --slow 1 --frozen 1 --seconds 15
```

`feed-stand-in` is a service with made-up values, a tenth of them changing every second. `screen-sim` is as many
screens as you like; it checks every update and says how late they came.

## Measuring

`bin\feed-bench` does all the sizes in a few minutes, on this computer alone.

`bin\serve-bench` does it with the real programs, from simulated PLCs (`feed-plcs`) through the data logger to
pretend screens: a quarter of an hour for everything, or `--values 100000 --screens 20`. `--trouble` has slow and
frozen screens, and kills the logger. Build `data-logger` first, and run it from this folder.

With a second computer for the screens:

1. On the computer under test, let ports 47110 and 47111 in through the firewall, then
   `feed-bench --remote <its own address>`, or `serve-bench` with the same.
2. On the other: `screen-sim --wait <address of the computer under test>`. Once; it waits for every test that
   follows, and compares the two clocks before each.

`screen-sim --wait` takes only the orders of this test, and connects to no other computer than the one given.

## Tests

`build.bat` runs `feed-tests`. `build.bat asan` does so with AddressSanitizer.

`bin\serve-tests` takes a good minute and needs `data-logger` built: the real logger with its simulator of six PLCs,
and one screen that must be told what the logger's file says.
