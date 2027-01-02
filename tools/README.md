# Tools

Suii, and small, specific programs, one folder each. Each has its own README, build script and version.

| Tool | Program | What it is for | Talks to | Changes anything? |
| --- | --- | --- | --- | --- |
| [`suii`](suii/gui/README.md) | `suii.exe`, and [`suii-cli.exe`](suii/cli/README.md) without a window | Records PLC tags and trends them on a chart. | Allen-Bradley PLCs | Only writes a tag when told to |
| [`abb-plc`](abb-plc/README.md) | `ac500-card.exe` | Shows what an ABB AC500 SD card would load and what is wrong with it, and finds the PLC on the network. | SD card, PROFINET, ARP | No |
| [`enet-tool`](enet-tool/README.md) | `plc_enet_tool.exe`, `plc_enet_tool_cli.exe` | Finds EtherNet/IP devices and gives them an address (BOOTP/DHCP). | EtherNet/IP devices | Yes: IP addresses and the BOOTP/DHCP setting |
| [`enip-scan`](enip-scan/README.md) | `enip-scan.exe` | EtherNet/IP diagnostics: port errors, ring state, connection counters, POINT I/O racks. Saves CSV. | EtherNet/IP devices, Rockwell PLCs | Only resets counters, when asked |
| [`profinet-tool`](profinet-tool/README.md) | `profinet-tool.exe` | Finds PROFINET devices, shows what is wrong with them, reads their ports, and gives one a name or an address. | PROFINET devices | Yes: a device's name or IP address, after you confirm it |

## Adding one

1. Make `tools/<name>/` with `src/`, `build.bat`, `README.md` and a `.10x` workspace. Build output goes
   in `bin/` and `obj/`.
2. Add a line to the table above, and a call in the root `build.bat`.
