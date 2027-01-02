# Sizing a site — notes

Facts for a guide that is still to be written: **one page**, for somebody setting up the SCADA who wants to
know what to buy and how to connect it. No details on that page; a data sheet behind it has them. This file
is the raw material for both.

**M** measured, **C** calculated, **?** to find out. All of it on simulated PLCs so far, 2027-01-01, on one
computer (i7-13650HX).

## The page, roughly

- **Up to a few thousand tags and a handful of screens:** any recent PC, any network.
- **Tens of thousands of tags, or ten screens and more:** a PC that stays on and does nothing else, connected
  with gigabit. The screens can stay on 10/100.
- **More than that:** see the data sheet.

## The service and the PLCs

| | |
| --- | --- |
| M | 30,000 tags of one PLC every second: 1 % of a processor core, 50 MB of memory |
| M | 100 PLCs with 1,000 tags each: 8 %, 146 MB. 30 PLCs with 10,000 each: 15 %, 403 MB |
| C | At 5 ms an answer, a PLC hands over 10,000 tags in about 0.15 s. At 20 ms, 30,000 take longer than a second |
| ? | How fast a real PLC answers |

## The service and the screens

Every screen gets every value and the active alarms once a second.

| | |
| --- | --- |
| M | Sending 100,000 values to 50 screens: 1 % of a core, 22 MB of memory, 45 MB a second |
| M | 300,000 values to 50 screens: 4 % of a core, 58 MB, 139 MB a second. More than gigabit carries |
| M | That over a pretend gigabit: updates are skipped and come 2 to 2.6 s late, all of them right |
| M | 100,000 to 50 over a pretend gigabit: every second, 0.4 to 0.7 s late |
| C | 9 bytes a number. 20,000 values to 20 screens: 3.6 MB a second out of the service |
| C | 70,000 alarms packed into DINTs: 20 KB. As separate bools: 630 KB. Pack them |
| ? | Over a real network, and how fast a screen draws thousands of things |

## Networks

Speeds are in bits: divide by 8 for bytes.

| Port | At most | Plan for |
| --- | --- | --- |
| 10/100 | 12 MB/s | 5 MB/s |
| Gigabit | 120 MB/s | 50 MB/s |

- That is for each physical port and each direction, shared by all connections through it.
- The cable to watch is the service's, as it carries all screens together. The cable between two switches is
  next. A screen's own carries only its share: 0.18 MB/s for 20,000 values.
- So: a switch with a gigabit port for the service, 10/100 for the rest.
- Two network ports in the service's computer keep the PLCs apart from the office.
- Wi-Fi and VPN are slower and unsteady.

## The data logger, by size

Measured 2027-01-02: every tag read once a second, half whole numbers and half REALs, logged around the clock,
live values saved once a minute (design 1). Of two full hours the second counts, so moving the rows into the
history is in it, and deleting what is over 30 days old. Made with `data-logger-tests size` and `month`, which
run the logger's own code without PLCs.

| Tags | Change each second | File of 30 days | Memory | Written a day | Read a day | Last 100 of one value |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 20,000 | 1 % | 13 GB | 78 MB | 19 GB | 16 GB | 0.03 s |
| 20,000 | 10 % | 124 GB | 152 MB | 50 GB | 42 GB | 0.3 s |
| 50,000 | 1 % | 32 GB | 131 MB | 48 GB | 42 GB | 0.07 s |
| 50,000 | 10 % | 310 GB | 313 MB | 131 GB | 109 GB | 0.7 s |
| 100,000 | 1 % | 65 GB | 221 MB | 104 GB | 89 GB | 0.1 s |
| 100,000 | 10 % | 620 GB | 579 MB | 278 GB | 228 GB | 1.4 s |
| 300,000 | 1 % | 194 GB | 586 MB | 491 GB | 365 GB | 0.4 s |
| 300,000 | 10 % | 1.9 TB | 2.0 GB | 894 GB | 17 TB | 7 s |

**The whole program**, reading simulated PLCs of 10,000 tags each and feeding 5 screens, a tenth changing each second. Runs
of 20 seconds, so without the hourly moving and deleting:

| Tags | CPU, of one core | Memory at the start | After an hour (C) | Worst delay to a screen |
| ---: | ---: | ---: | ---: | ---: |
| 20,000 | 0.7 % | 52 MB | 160 MB | 1.0 s |
| 50,000 | 1.4 % | 117 MB | 330 MB | 1.0 s |
| 100,000 | 2.9 % | 227 MB | 610 MB | 1.1 s |
| 300,000 | 9.2 % | 699 MB | 2.2 GB | 1.1 s |

Moving and deleting add at most 0.5, 1.3, 3 and 28 % of a core: that is all of the logger's own work over the full hour
of the first table.

- **What counts is how many values change, not how many there are.** A change takes 24 to 25 bytes: measured on a
  file of 30 days with 26 million rows, and multiplied up to the sizes above. Texts take more.
- **About 30,000 changes a second is the end.** The last row only just keeps up. Reading its history is slow, and it
  reads the file all day long.
- Memory grows for the first hour, as the numbers of the rows not yet moved are kept.
- Saving the live values once a second instead of once a minute, as without screens, writes 62 GB a day more
  with 20,000 tags, 185 with 50,000, 418 with 100,000 and 1,700 with 300,000.
- Steady change day and night is a harsh case. What a real site does is not known yet.

**Wear.** An SSD is rated for so many terabytes written (TBW): about 150 to 600 for cheap and ordinary ones, far
more for server ones. Look at that number before buying. With 600 TBW: 100,000 tags at 10 % take 6 years, 300,000
at 10 % under 2. Up to 100,000 an ordinary good one will do; for 300,000 a server SSD. Reading wears nothing.

The drive itself knows how worn it is (percentage used, spare left); CrystalDiskInfo shows it.

## To find out

- Does it need Windows Server? Nothing technical known that does. The licence of desktop Windows has rules
  about how many devices may connect: look them up.
- The smallest PC that is enough. Measured on a fast one only.
