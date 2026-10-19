# Handoff — 2026-10-19

State of the repo after the move to `D:\royal-git\plc-toolbox`, and what is open. Read this,
then `CLAUDE.md`, then `docs/tasks.md`. Delete this file once its items are dealt with.

## What happened

- `plc-toolbox` became the one repo for every PLC app (`docs/overview.md` §13). Two other
  repos were copied in without history: `scada-toolbox` → `scada/`, `plc-enet-tool` →
  `enet-tool/`.
- The whole thing was then moved, without history, from `D:\local-git\plc-toolbox` into a
  fresh clone of `https://github.com/RoyalPizza/plc-toolbox` (private, branch `main`).
- Docs are all in the root `docs/`. The old single `design.md` was split into
  `overview.md`, `library-design.md`, `cli-design.md`, `gui-design.md` and `decisions.md`.
  Section numbers were kept as-is, so they are unique across the docs.
- Other people's documents (Rockwell manuals, ODVA specs, RFCs, OpENer, Wireshark, Npcap,
  IEEE OUI) live in the git-ignored `docs/downloaded/`, fetched by `docs/download.ps1`
  and indexed in `docs/downloaded.md`.
- Every build puts only executables in `bin/`. `.obj`, `.lib`, `.pdb` and `.ilk` go in
  `obj/`, so `library\obj\plc.lib` is where the library lands.
- One root `.gitignore` and a `.gitattributes` (LF, `.bat` CRLF). Five submodules
  re-added at their original pinned commits. Each product has a `README.md`.
- A full debug and release build passes in the new checkout.

## Not done yet

- **Nothing is committed.** `.gitmodules` and the five submodules are staged, and
  everything else is untracked. The first commit and push wait for the human to ask.
  `CLAUDE.md` bans AI co-author lines and attribution.
- **Delete the old copies when ready.** After the first commit is pushed and checked:
  - `D:\local-git\plc-toolbox`: the old checkout this was moved from. Everything in it is
    here now. **Delete it.**
  - `D:\local-git\scada-toolbox` and `D:\local-git\plc-enet-tool` are fully covered by
    `scada/` and `enet-tool/`; only their git history (1 and 14 commits) is lost. Neither
    has a remote. **Delete both.**
  - `D:\local-git\datalogger` was retired, not moved: it uses libplctag and CMake, both
    banned here. It has no commits. Delete it only if the human confirms.
- `plc-toolbox.10x` (the 10x editor workspace) was deleted in the old checkout by
  something outside the session, so it was not carried over. `enet-tool/PLC-Enet-Tool.10x`
  was carried over. Recreate the root one if wanted.

## Open questions for the human

- **dev-standards.** `D:\royal-git\dev-standards\cpp\cpp.md` is the general C++ standard.
  This repo differs from it: include guards instead of `#pragma once`, `g_` globals,
  C++17 instead of C++20, no `/WX`, and `.pdb` in `obj/` instead of `bin/` (that last one
  by the human's explicit rule). `CLAUDE.md` says the existing code wins until the human
  decides.
- **Protocol name mismatch.** `docs/cli-design.md` §6.2 calls the Allen-Bradley protocol
  `abcip`; `plc.exe` accepts `ab-cip`. One of them needs changing.
- **Three ways to find MSVC.** `setup_msvc.bat`, `scada/build_config.bat`, and inline code
  in `enet-tool/build.bat` (`docs/overview.md` §13.3). They should become one.

## Next work

`docs/tasks.md` task 13, in order:

- 13b. Design the library split: a communications part every app links, and a project
  part (engine, SQLite) only trend and SCADA link. Design only. **STOP for human review.**
- 13c. Do the split.
- 13d. New tag tool app: connect, browse, read, write. Like ascomm.
- 13e. One copy of EtherNet/IP: `enet-tool` uses the library's CIP code. **STOP before
  deleting either copy.**
- 13f. SCADA gets its tag values through the library.

Still open from before: testing Allen-Bradley against a real processor
(`docs/library-design.md` §12.13), and Siemens S7 (task 11).

## Neighbors, for context

- `D:\local-git\stercom-can` (renamed from `plc-can`): CAN tool for Stercom chargers.
  Another AI session owns it. Not part of this repo.
- `D:\local-git\soft-plc` (renamed from `plckit`): soft PLC toolkit (IEC 61131-3). Separate
  on purpose. Its binaries were renamed to `softplc*.exe` to avoid colliding with `plc.exe`.
- `D:\local-git\plc-ai`, `D:\local-git\plc-siemens-drive`: notes and project files. Not
  apps.
