# plccheck

Tries the library against a real Allen-Bradley processor and says what works, before an app is blamed
for it. Every value is read two ways, **by number** as the data logger does and **by name** with a
decoder of its own, and the two are compared.

**It reads.** A guard looks at every message before a byte of it leaves the computer, and stops the program
if it is not a read. The exception is `--write`, which takes only tags whose names begin with `LT_W_`.

**On site, do not use `--write` until the owner has said yes to it.**

## On site, in this order

`192.168.1.10` stands for the PLC's address; with the processor in another slot it is `192.168.1.10/1/2`. Copy
`bin\plccheck.exe` (release build) to the laptop. Nothing to install.

Steps 1 to 5 can be done on a PLC that is running: they read, gently. They still take two of its connections,
and a little of its time for communication.

1. **Is it the right one?** `plccheck 192.168.1.10 --identify` asks what it is, and nothing else. Compare
   name, firmware and serial number.
2. **List.** `plccheck 192.168.1.10 --list` gets the list of tags and the definitions of the UDTs. No value is
   read, and the guard sees to that. It says how many there are of each kind and which kinds there are none of,
   and writes two files: `...-tags.txt` with everything, and `...-pick.txt` with a few small tags of each
   kind.
3. **Pick.** Open the pick file. Take out what should not be read, add what should be. One name to a line, `#`
   begins a comment.
4. **Poll.** `plccheck 192.168.1.10 --tags <pick file>` reads those and no others, each once a second, for 30
   seconds. `--seconds 300` goes on for longer, `--every 250` is four times as fast.
5. **Compare about five values** of the table it prints with Studio: one of each kind. Both ways of reading
   could be wrong together; this is the only check of that.
6. **Only for kinds that the PLC has none of:** add the test tags below, and run `plccheck 192.168.1.10` alone. It
   reads the tags that begin with `LT_` and nothing else. Adding tags changes the PLC's program, so
   ask first.
7. **Only if the PLC runs nothing:** the guided steps, and `test\plcspeed`. Neither is for a live PLC.

Send back the whole set of files of every run.

## The guided steps

```
plccheck 192.168.1.10 --guided --not-running-anything
```

Add `--tags <file>` to use picked tags. It tells you what to do, and sees by itself when it was done. What is not
done within three minutes (`--wait 600` for ten) is skipped.

1. **Key to PROG, and back to RUN.** Does the library say the same as the key?
2. **Download a changed program.** Before you begin, save a copy of the project with two changes: a new DINT
   `LT_Added`, and in `LT_Motor` a new member `Hours`, DINT, between `Speed` and `Starts`. Download that one
   when it asks. Nothing may be read from the wrong place afterwards. This is the one that matters most.
3. **Pull the network cable,** and put it back when it says so. No value may stay good meanwhile.

`--guided key`, `--guided download` and `--guided cable,key` do only those.

## The test tags

Make only the ones you need. What is missing is skipped.

In Studio, first two UDTs (Data Types, User-Defined), members in this order:

| `LT_Motor` | | `LT_Pump` | |
| --- | --- | --- | --- |
| `Running` | BOOL | `Enabled` | BOOL |
| `Faulted` | BOOL | `Mode` | SINT |
| `Speed` | REAL | `Level` | INT |
| `Starts` | DINT | `Total` | LINT |
| | | `Name` | STRING |
| | | `Motor` | `LT_Motor` |
| | | `Temps` | REAL[4] |
| | | `Flags` | BOOL[32] |

Then controller tags with **these** values, which plccheck knows:

| Tag | Type | Value |
| --- | --- | --- |
| `LT_Bool` | BOOL | 1 |
| `LT_Sint` | SINT | -5 |
| `LT_Int` | INT | -1234 |
| `LT_Dint` | DINT | 123456 |
| `LT_Lint` | LINT | 9000000000 |
| `LT_Real` | REAL | 12.5 |
| `LT_String` | STRING | Hello |
| `LT_Bools` | BOOL[64] | 1 at 0, 5 and 40, the rest 0 |
| `LT_Timer` | TIMER | PRE 5000 |
| `LT_Counter` | COUNTER | PRE 100 |

Controller tags with **any** values, all different, so that a mix-up shows:

| Tag | Type |
| --- | --- |
| `LT_Reals` | REAL[3,4] |
| `LT_Pump1` | `LT_Pump` |
| `LT_Pumps` | `LT_Pump[3]` |

And:

| Tag | Type | |
| --- | --- | --- |
| `LT_Prog` | DINT, a **program** tag in any program | 777 |
| `LT_Count` | DINT | a rung that adds 1 every second |
| `LT_Hidden` | DINT | External Access **None**. It is only noted what the PLC says |
| `SpeedTest` | DINT[10000] | zeros. For `plcspeed`; plccheck reads it only when picked |
| `LT_W_Bool`, `LT_W_Int`, `LT_W_Dint`, `LT_W_Real` | BOOL, INT, DINT, REAL | for writing, later |

## Writing, when the owner has said yes

```
plccheck 192.168.1.10 --not-running-anything --write LT_W_Dint
```

It reads the tag, writes another value, reads that back both ways, and puts the old value back: also after
Ctrl+C, and after a lost connection. The old value is on the screen and in the report before anything is sent. If
it can't be put back it says so in capitals, with the value. Ending it in Task Manager is the one thing it can't
make good.

## What it says

| | |
| --- | --- |
| PASS | It works, as far as this shows. |
| FAIL | Something is wrong, with the library or with what we think the PLC does. |
| NOT SUPPORTED | This PLC does not give it. Not a fault. |
| SKIPPED | There was no tag for it, or nobody did their part. |

Three files beside the program, named after the time, or in the folder after `--out`: `-report.txt` with the results
and under each what it is made of, `-bytes.txt` with every byte sent and received, and the two lists of
`--list`. **They hold real tag names, values and the address. They are for the owner only, and never go in the
public repo.** `bin/` is ignored by git.

Exit code: 0 nothing failed, 1 something did, 2 it did not run, 3 the guard stopped it.

## What is a guess

- **RUN and PROG.** Which bits of the status word mean what is not in a Rockwell manual. Compare with the key.
- **The index of a BOOL array.** The manual reads as if `Flags[1]` is the second word of 32, over the network.
  plccheck finds out.
- **The size of a BOOL array** in the list: words of 32, or BOOLs. It finds that out with `LT_Bools`.
- **External Access None.** The manual says such a tag is left out of the list. What the PLC says when it is asked
  for all the same is only noted. It looks the same as a tag that is not there.
- **Safety tags.** A GuardLogix lets others read them and not write them (1756-UM022). Nothing we have says how the
  list tells them from standard ones, so plccheck can't either. It keeps the raw attributes of every tag it
  reads; a known safety tag beside a known standard one could show it.
- **Add-On Instructions** are recognised by their members `EnableIn` and `EnableOut`. Only the lists use that.

It shares the connection and the spelling of names on the wire with the library, so a mistake there would not show
as a difference. It looks at values when a step is over and not at every moment of a download; logging with
`datalogger` meanwhile does.

## Without a PLC

`bin\plccheck-sim.exe` is four virtual PLCs with all these tags (`src/sim/plccheck_sim.cpp`): a healthy one on
127.0.0.41, whose key, download and cable are keys of the keyboard, and three with faults.

## Building

`build.bat release`, after `library`. It runs the tests: the real program against healthy and faulty virtual
PLCs on 127.0.0.45 to .49, and a program that tries to write without leave.
