# PLC Toolbox

Small Windows programs for people who work on PLCs. Each folder is one of them, with its own README. Nothing to
install: unzip, and run the exe.

| Folder | What it does | Changes anything? | Tried on real hardware? |
| --- | --- | --- | --- |
| `suii` | **Suii** (推移): records Allen-Bradley tags and trends them on a chart. `suii-cli.exe` is the same without a window | Only a tag you write | An earlier version connected to a real PLC and read its tags. What came since, no |
| `data-logger` | Logs tens of thousands of tags to a SQLite file, with alarms, and feeds them to screens. Command line | No, it only reads | No |
| `enip-scan` | EtherNet/IP diagnostics: port errors, rings, connections, POINT I/O | Only counters you reset | Earlier versions, yes |
| `enet-tool` | Finds EtherNet/IP devices and gives them an address (BOOTP/DHCP) | **Yes: addresses** | No |
| `profinet-tool` | Finds PROFINET devices, shows what is wrong, reads their ports, and gives one its name or address | **Yes: what you set on a device** | No |
| `ac500-card` | What an ABB AC500 SD card would load, what is wrong with it, and where the PLC is on the network | No | No |
| `plc-check` | For a first try on an Allen-Bradley PLC: lists its tags, then reads some in two ways and compares them | No, unless told to, and then only tags named `LT_W_...` | No |
| `speed-test` | How fast an Allen-Bradley PLC hands over tags. Reads hard: not for a busy PLC | No | No |
| `station` | An example of an operator station, with the PLC code for it in its README | **Yes: its own UDT** | No |

- **Not tried on real hardware** means tested on simulated devices only. Start on something that isn't running.
- `profinet-tool` needs [Npcap](https://npcap.com), which Wireshark installs too. `ac500-card` and `enet-tool` find more with it.
- A program whose name ends in `-sim` is a simulator, to try the others without hardware. `station-plc.exe` is one too.
- Logs and reports are written beside the programs. They can hold the names and addresses of a site.

Source and design: https://github.com/RoyalPizza/plc-toolbox
