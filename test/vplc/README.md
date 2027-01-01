# vplc tests

Tests of the library's virtual PLC (`library/src/vplc.hpp`). `build.bat` builds and runs them; build
`library` first. `build.bat asan` runs them with AddressSanitizer.

- Packets made by hand: sessions, connections, reads, writes, every refusal.
- UDTs: the structures in Rockwell's 1756-PM020D, checked against the bytes it prints for their values
  and their definition. Nested ones, arrays of them, strings, every plain type.
- Tags by symbol instance, the change markers (class `0xAC`), run, program and faulted.
- A program download: the instance numbers are dealt out anew, and an old one reads another tag.
- Hostile packets: 100,000 damaged ones. `bin\vplc-tests.exe <rounds> <seed>` for more.
- 30,000 tags, and what they cost.
- Six virtual PLCs in one program, read by the library's own driver, and found over UDP.

Uses 127.0.0.41 to 127.0.0.46 and 127.0.0.50.

What is a guess about a real processor, because no document we have says it:

- Which change marker moves for what. Here adding a tag, changing a type and a download each move
  different ones, so a client has to look at all five.
- The structure handle's value. It is a checksum of the layout, as on a real one, but not the same sum.
- The identity's status word for program mode and faulted (`0x3070`, `0x3450`).
- The answer of firmware before version 21 to an instance number (`05`).
- Symbol attributes 7 and 8, the element size and the array's length. They are in
  `docs/protocol-ethernet-ip.md` but not in PM020.
