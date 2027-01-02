# PROFINET Tool

A small Windows app that finds the PROFINET devices on a network and gives one a name, without TIA Portal. Not made
by PI or Siemens.

![Devices found, two of them with the same name](docs/screenshots/devices.png)

![Ports of every device, with errors and a cable whose ends contradict each other](docs/screenshots/ports.png)

## Features

- **Finds every device** on the network the PC is plugged into, whatever address it has: name, IP, mask, gateway, MAC,
  maker, type, role, IDs.
- **Says what is wrong:** no name, a name twice, an address twice, a name that isn't allowed.
- **Assigns a name.** It checks the name, asks the network whether somebody has it, sets it for good, and asks the
  device what it is called now. When the device refuses, it says why.
- **Assigns an IP address**, until the device's power goes off or for good, with the same care.
- **Compares with a list** of the devices that should be there: missing, unexpected, another type, a name twice.
- **Reads the ports, when asked:** link, speed, errors, and which cable goes where. Two ends that contradict each other
  are pointed out. Also order and serial numbers, versions, and the function and location somebody typed in.
- **Blinks** a device's light, to see which one it is.
- Filter, copy for Excel, save as CSV.

## Status

Has the version of the whole toolbox. **Tried on a simulator only, not on a real device yet.**

## Requirements

Windows 10 or 11, 64-bit, and [Npcap](https://npcap.com), which Wireshark installs too. Nothing else to install.

## Giving a device its name

1. Plug the PC into the same network as the device: the same switch, or the device itself. It doesn't work through a
   router. The PC's own address doesn't matter.
2. Choose the PC's network port at the top left, and press **Search**.
3. Find the device by its maker, its type and the MAC printed on it. **Blink** shows which one it is.
4. **Assign Name**, or a double click. Type the name exactly as it is in the controller's project, tick that it is the
   right device, and press **Set Name**.

The controller gives the device its IP address by itself, once the name is right.

**Another name for a device that is in use can stop its inputs and outputs.** Most refuse while a controller is
connected.

Some modules have switches for their name, such as ABB's CM589-PNIO. They may refuse one from the network, unless the
switches are set to allow it: see the module's manual.

## A list of what should be there

On the page **Expected**, load a text or CSV file with one device to a line: its name, and if you like a comma and its type.
Part of the type is enough. Lines that begin with `#` are left out.

```
name,type
plc-main,S7-1500
io-rack-1,ET 200SP
drive-7
```

From Excel, save it as *CSV UTF-8*.

## Ports, cables and serial numbers

The pages **Ports**, **Cables** and **Serial Numbers** fill when you press **Read All** or **Read Selected**. The tool then
asks each device at its IP address, over UDP, and only reads. So the device needs an address, and this PC one in the same
subnet. Not every device offers this; one that doesn't answer is shown as such.

Errors are counted since the device was switched on. Read twice, a while apart: only a number that grows is a problem
now.

If nothing answers, Windows' firewall may be the reason: some devices answer from another port than they were asked at.

## When something is odd

`profinet-tool-frames.txt`, beside the program, has every frame sent and received (Help, Show the Log of Frames). It
holds the names and addresses of the site: **don't put it in a public place.**

## Trying it without devices

Start `bin\profinet-sim.exe`, then `bin\profinet-tool.exe --simulator`. Seventeen made-up devices, on this PC only, most
of them with something wrong. `--many 200` adds more.

## Building

```
git clone --recurse-submodules https://github.com/RoyalPizza/plc-toolbox.git
cd plc-toolbox\tools\profinet-tool
build.bat release
bin\profinet-tests.exe
```

## Third-party

[Dear ImGui](https://github.com/ocornut/imgui), MIT.
