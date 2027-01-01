# ABB AC500 panel guide

Short answers for standing at the panel. The app shows this same file on its Guide page. Letters
and numbers in brackets are manual pages: A = 3ADR010583 PLC Automation, H = 3ADR010278 hardware,
S = 3ADR025091M0212 safety. `docs/downloaded.md` in the repo says where to get them.

## What each module is

| Module | What it does |
| --- | --- |
| PM5630 | The normal CPU. Has the screen, the buttons and the only SD card slot. |
| SM560-S | The safety CPU. Runs the safety program. Gets it through the normal CPU (S 43). |
| CM589 | PROFINET connection. Another PLC is in charge and this rack answers it. |
| DX581-S | Safety inputs and outputs: E-stops, doors, contactors. |
| CD522 | Reads encoders. Also has pulse outputs and ordinary inputs and outputs. |

Yellow modules are safety. Gray ones are not.

## How to read the dials

- Two dials make one number. The top one (`x10H`) is the first digit, the bottom one (`x01H`) the second.
- Each goes 0 to 9, then A to F. Top on F and bottom on E is FE.
- Take a photo before turning anything.
- The three modules use their dials for different things. The same number means nothing in common.

## Dials on the SM560-S (safety CPU)

Read when it powers up (S 40).

| Top | Bottom | What it does |
| --- | --- | --- |
| 0 to E | any | Normal. The safety program can read this number, so it must be what the project expects. |
| F | 0 to B | Reserved by ABB. Don't use. |
| F | C | Deletes everything: program, user data, password, power dip setting. |
| F | D | Deletes the user data only. |
| F | E | Deletes the safety program. Used before loading a new one from an SD card. |
| F | F | Starts without loading the program, but keeps it. |

Deleting is finished only after one more power cycle. Put the dials back afterwards, or it deletes
again at the next power-up.

## Dials on the CM589 (PROFINET)

They set its PROFINET name, which the other PLC looks for. Read only at power-up (H 283).

| Top | Bottom | What it does |
| --- | --- | --- |
| 0 | 0 | The name can be set over the network with a PROFINET tool (H 286). |
| Anything else | Anything else | The default name ends in the dial number: 0 and 1 give cm589-pnio-01 (A 1710). |

A wrong number means the other PLC can't find it. Its IP address comes from the other PLC.

## Dials on the DX581-S (safety I/O)

- They are its safety address (PROFIsafe, F_Dest_Add). No special codes.
- They must equal the address in the project, and no two safety modules may share one (S 143).
- If they don't match, both ERR lights stay on (S 30).
- The right number is in the project or the drawings. Don't guess.

## Loading from an SD card

1. Power off. Put the card in the PM5630.
2. Power on. RUN and ERR flash in turn while it loads. Don't cut the power now.
3. Wait for `done`. `FAIL` means it didn't work: SDCARD.RDY on the card says why.
4. Power off, take the card out, power on (A 1600).

If a good program was loaded, it starts at that power-up. Make sure the machine is safe first.

## Loading a new safety program

The safety CPU ignores the program on the card if it already has one (S 44). Get approval from
whoever is responsible for the safety system, and check that the card really has the program.

1. Write down the SM560-S dial positions.
2. Power off. Set the dials to F and E. Power on and let it start.
3. Power off. Put the dials back. Put the card in.
4. Power on and load as above. Leave the power off at least 2 seconds each time (S 30).
5. Test the safety functions before using the machine.

It can't take new firmware and a new program from one card in one go (S 44). New safety firmware
means validating the safety functions again (S 43).

## Buttons on the PM5630

| Button | What it does |
| --- | --- |
| VAL | Then arrows: time, date, battery, `d` display version, `C` CPU firmware version, CPU type (A 4975). |
| DIAG | Shows how many errors. Down arrow for each one, then DIAG again for its number, then down arrow for d1 to d4 (A 4976). OK clears it, so write it down first. |
| CFG | IP addresses and startup mode (A 4978). |
| RUN | Starts and stops the program (A 4974). |
| ESC | Leaves without saving. |

- If the arrows do nothing in VAL, press VAL again for the next value.
- If VAL steps through `Mod 00`, 01, 02, the startup mode menu is open. Press ESC to leave it, not OK, which saves the number on the screen. Then press VAL again.
- If ESC does nothing either, power off for 5 seconds and on again without touching a button. Make sure the machine is safe first.
- Any button turns on the orange backlight for 20 seconds (A 4974). It can shine through RUN and ERR and make them look orange when they are off.

## What the screen says

| Screen | Meaning |
| --- | --- |
| StoP | Stopped. |
| run | The program is running. |
| Mod 00 | Startup mode: loads and runs the program at power-up. The normal setting (A 4971). |
| Mod 01 | Startup mode: does not run the program, stays stopped. Set in CFG, or by holding RUN at power-up. |
| uPdAtE | Waiting for firmware: it has none, or an update is running (A 4970). |
| done | Loading worked. |
| FAIL | Loading failed. |

`Mod` on the screen can also just mean the menu is open. To be sure, press ESC and look at the
screen after the next power-up.

To change the mode: CFG, arrows to `Mod`, OK, arrows to 00, OK, then power off and on.

## Finding or setting the IP address

- CFG, arrows to ETH1 or ETH2, OK, `StAtIC`, OK, then arrows. A1 to A4 are the address, N the mask, G the gateway.
- ESC leaves without changing anything.
- From the factory: ETH1 is 192.168.0.10, ETH2 is 192.168.1.10 (A 366).
- ETH1 and ETH2 must be in different subnets.
- The PLC has to be stopped to change it.

## Lights on the PM5630

| Light | Meaning |
| --- | --- |
| RUN on | The program is running (A 4973). |
| RUN and ERR in turn | Loading or updating. Don't cut the power. |
| RUN blinking slowly | Startup mode 01 was forced with the RUN button. |
| ERR on | There is an error. Press DIAG. |
| ERR blinking slowly | Loading from the card failed. |

## Lights on the SM560-S (safety CPU)

| Light | Meaning |
| --- | --- |
| DIAG yellow | Configuration error: often no program, or it doesn't match the normal CPU's (S 46, 31). |
| RUN green | Safety program running. |
| RUN yellow | Running in debug mode. Not safe. |
| RUN yellow blinking | Being updated. |
| RUN off | The safety program is not running. |
| I-ERR red | Internal fault, or a delete code on the dials. Stopped safely until a power cycle (S 40, 49). |
| E-ERR red | Set by the program itself. Its meaning is up to whoever wrote it. |

## Lights on the CM589 (PROFINET)

| Light | Meaning |
| --- | --- |
| RUN green | The module works (H 284). |
| STA1 red | System error. |
| STA2 red | No connection or no configuration: cable, name, or the other PLC. |
| STA2 red blinking | Connected, but no data. |
| STA2 off | All good. |

## Lights on the DX581-S (safety I/O)

| Light | Meaning |
| --- | --- |
| Input or output yellow | That channel is on (S 108). |
| Input or output red | Fault on that channel. |
| UP green | 24 V supply is there. |
| ERR1 and ERR2 on | Stopped safely. One cause is dials that don't match the project (S 30, 109). |
| ERR1 and ERR2 blinking in turn | Channels switched off after a fault, or waiting for a reset (S 109). |

## Lights on the CD522 (encoders)

| Light | Meaning |
| --- | --- |
| All CH-ERR on together | Its configuration isn't loaded, or an internal fault (H 879). Normal while the CPU isn't running its program. |
| One CH-ERR on | Serious fault in that group. |
| One CH-ERR blinking | Fault on one channel in that group, such as a short circuit. |
| UP green | 24 V supply is there. |
| 5V0, 5V1 green | Encoder supply on. Blinking: short circuit (H 878). |

## Firmware limits

- A CPU with a part number ending in R0378 needs firmware 3.6 or newer (H 233).
- From 3.4 or older, go to 3.5 with Automation Builder first, then to anything newer (A 1597).
- The CM589 needs CPU firmware 3.5, the CM589-PNIO-4 needs 3.6 (A 1708).

## What SDCARD.INI says

| Line | Meaning |
| --- | --- |
| FunctionOfCard=0 | The card does nothing (A 1605). |
| FunctionOfCard=1 | Loads the program. |
| FunctionOfCard=2 | Loads firmware. |
| FunctionOfCard=3 | Loads both. |
| FunctionOfCard=4, 5, 6 | Like 1, 2, 3, but restarts by itself and then goes back to 0. |
| Something=0 | Not loaded. |
| Something=11 | Always loaded. |
| Something=12 | Loaded if the version is different. |
| Something=13 | Loaded if the version is newer. |
| UserProgram | The normal program. |
| CouplerConfig1 | The program of the module in slot 1. For an SM560-S, the safety program. Not in ABB's manual. |

Firmware files need a `.sig` file next to them, and from 3.2 also `Version.txt` and
`Version.txt.sig` (A 1603). A program needs its `.crc`.

## Network ports

| Port | Use |
| --- | --- |
| TCP 11740 | Automation Builder (A 4995) |
| UDP 24576 | ABB netConfig, sets IP addresses |
| TCP 502 | Modbus |
| TCP 80, 443 | Web pages |
| TCP 4840 | OPC UA |
