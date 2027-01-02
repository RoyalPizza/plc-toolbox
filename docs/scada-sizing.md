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

## Disk

| | |
| --- | --- |
| M | About 22 bytes a logged change. 10,000 tags, a tenth changing every second: 1.9 GB a day |
| C | The same for 30 days: 57 GB. An SSD |

**Wear.** An SSD is rated for so many terabytes written (TBW): about 150 to 600 for cheap and ordinary ones,
far more for server ones. Look at that number before buying. SQLite writes whole blocks of 4 KB, so what is
written is far more than what is kept:

| | |
| --- | --- |
| M | The live table, 30,000 tags, rewritten every second: about 90 GB a day, whether a tenth or all of them change |
| M | History of 3,000 changes a second on a file of 30 million rows: about 42 GB a day, as it is sorted by tag once an hour (121 when sorted every ten minutes) |
| ? | The same with the live table saved once a minute |

The drive itself knows how worn it is (percentage used, spare left); CrystalDiskInfo shows it.

## To find out

- Does it need Windows Server? Nothing technical known that does. The licence of desktop Windows has rules
  about how many devices may connect: look them up.
- The smallest PC that is enough. Measured on a fast one only.
