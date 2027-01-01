# plcspeed

Measures how fast an Allen-Bradley Logix processor hands over tags. It only reads: no write is in the
program, and it stops itself before sending any request that is not a read.

Reading this hard loads the processor's communications. Use a test PLC, not one that runs a line.

## Use

1. In Studio 5000, make one controller tag: `SpeedTest`, type `DINT[10000]`. The values do not matter.
2. Copy `bin\plcspeed.exe` (release build) to the PC. Nothing to install.
3. Run it. The address is the IP, then `/1/` and the processor's slot.

```
plcspeed 192.168.1.10/1/0 SpeedTest 10000
```

It takes about a minute and a half. Ctrl+C stops it after the request under way, and closes its
connections.

| Option | |
| --- | --- |
| `--seconds 10` | How long each line of the table runs. 3 by default. |
| `--connections 2` | The most connections to open. 8 by default. |
| `--check` | Also check that every element holds its own index. For the simulator, or an array filled that way. |

An array shorter than you said is used as it is.

## What it prints

| Column | Meaning |
| --- | --- |
| test | `tags`: each element read as a tag of its own, many to a packet. `by ID`: the same, by the numbers the PLC gives its tags, as the data logger reads. `blocks`: the array read in pieces as large as fit. |
| conns | Connections open at once, sharing the tags between them. |
| tags | How many are read in one sweep. |
| sweeps/s, tags/s | Whole rounds of all the tags per second, and tags per second. |
| requests | Packets asked and answered. |
| min, mid, max ms | Round trip of one packet: shortest, median, longest. |
| errors | Anything but 0 stops that line, with the reason under it. |

Above the table it says the firmware, the processor's status word and whether it gives its **change
markers**, which the data logger needs to notice a new program. Run it once with the key in RUN and once
in PROG, and keep both status words: how we read them is not from a Rockwell manual.

`by ID` starts a sweep at most every 10 ms. When that holds it back it says so, and how busy it was: at
20 % busy, five times the rate would have been possible.

At most 512 tags are asked for at a time, which leaves some packets part empty.

Every run is added to `plcspeed.csv` beside the exe. It holds no address and no tag name.

## Without a PLC

`bin\plcspeed-sim.exe` is four virtual PLCs on this computer: a healthy one and three with faults
(`src/sim/plcspeed_sim.cpp` says which). Then:

```
plcspeed 127.0.0.31 SpeedTest 10000 --check
```

That shows the program works. Its numbers say nothing about a real PLC, which is many times slower.

## Building

`build.bat release`. The build stops if the source names a write.
