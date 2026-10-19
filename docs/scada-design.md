# 2D SCADA HMI — Requirements & Design

| | |
|---|---|
| **Status** | Draft — v1 scope locked in the areas marked LOCKED; open items tracked in §9 |
| **Scope of this document** | The visual HMI slice of the SCADA stack: project model, tags, graphics, editor, native runtimes, CLI |
| **Not in this document** | Historian, reporting, alarm engine, the wider SCADA product |
| **Audience** | Implementers of `hmi-library`, `hmi-editor`, `hmi-runtime-*`, `hmi-cli` |
| **Last revised** | 2026-09-01 |

## How to read this document

- **§5 Requirements** are the contract. Each has a stable ID and a level:
  - **MUST** — required for v1. Building something that violates it is a bug.
  - **SHOULD** — wanted in v1, may slip a milestone.
  - **DEFERRED** — explicitly not v1. Recorded so the v1 design leaves the door open, not so it gets built.
- **§6 Design decisions** are the *why*. Requirements cite them; do not re-argue a decision without changing its entry.
- **§7 Non-goals** are closed. If you are about to build one of them, you are off-course.
- **§9 Open questions** are the only things genuinely undecided.

IDs are stable. Never renumber; retire an ID by marking it *Withdrawn* and leaving it in place.

---

## 1. Purpose and character of the project

A personal SCADA stack, built because it is now tractable to build one. It is **not** entering the market as a competitor.

The success test for every design choice: *someone reads the code and thinks "wow, that's easier than I thought I could build this."*

Priority order when choices conflict — **simplicity, then lightweight, then performance.** Simplicity wins ties.

Product identity: this is a **control-room HMI**, not an application platform. Manual encoding consoles, scan-gun wizards, flight-sortation engines, and similar station applications are separate native apps that may talk to the tag bus; they are not a reason to grow the graphic runtime (see D-11, §7).

---

## 2. Glossary

| Term | Meaning |
|---|---|
| **Project** | A folder on disk holding metadata, screens, tags, and graphics packages. The unit of authoring and deployment. |
| **Screen** | One displayable page. One file in the project folder. |
| **Tag** | A named, typed data point with a value and quality. Project-global, referenced by ID. |
| **Connection** | A configured, pluggable data source (OPC, SQL, TCP, …). The only thing that talks to field devices. |
| **Connector** | The implementation behind a connection; advertises which tags it can serve. |
| **Graphics library** | Working name for the collection of drawable object kinds. Better name pending (Q-08). |
| **Label** | Static or tag-bound displayed text. Not editable by the operator. |
| **Text box / input field** | Operator-editable field. Typed: string, integer, float. |
| **Shape** | Rectangle, circle, or custom path. |
| **Template** | Reusable composite (conveyor, motor, control station) placed on a screen and still linked to its definition. |
| **Package** | A folder of related graphics shared by copying the folder. |
| **Command station** | A runtime install permitted to write outbound values. |
| **View station** | A runtime install permitted to observe and navigate only. |
| **Tag ID** | A `uint32_t` assigned when a tag is created and never reused. What screens store and what the wire carries (R-TAG-11). |
| **Module** | One concern inside `hmi-library`, one source file. The list and the dependency direction are in §4. |

---

## 3. Architecture overview

```
                    ┌──────────────────┐
   authoring ──────▶│    hmi-editor    │──┐
                    └──────────────────┘  │
                    ┌──────────────────┐  │   copy project folder
   scripted /  ────▶│     hmi-cli      │──┤   (D-05)
   test loop        └──────────────────┘  │
                                          ▼
                                  ┌───────────────┐
                                  │ project folder│
                                  └───────────────┘
                                          │  loaded by
                    ┌──────────────────┐  │
                    │hmi-runtime-client│◀─┘   evaluates bindings,
                    └────────┬─────────┘      owns all visual logic
                             │ raw tag values over TCP (D-08)
                    ┌────────▼─────────┐
                    │hmi-runtime-server│      thin: streams values only
                    └────────┬─────────┘
                             │
                    ┌────────▼─────────┐
                    │   connections    │  OPC · SQLite · SQL · raw TCP
                    └──────────────────┘
                             │
                        field devices
```

All four executables link the same `hmi-library`. The library holds the project model, tag model, expression evaluation, and the play/run path — so the editor's preview and the runtime's execution are the same code (R-EDT-04).

---

## 4. Repository layout

Mega-repo for the whole SCADA stack; each folder under the repo is one project.

**Naming convention:** folders `lowercase-kebab-case`, files `lowercase_snake_case`.

| Project | Role | In v1 |
|---|---|---|
| `hmi-library` | Shared types, logic, project model. The majority of the code. Consumed by every other project. | Yes |
| `hmi-editor` | Desktop HMI editor. | Yes |
| `hmi-runtime-client` | Native client runtime. | Yes |
| `hmi-runtime-server` | Native server runtime. | Yes |
| `hmi-cli` | Command-line tool and closed-loop test harness. | Yes |

**`hmi-library` modules.** The library is the majority of the code (D-15), so its internal split belongs here rather than being discovered file by file. Dependency direction is downward only: a module never calls one listed above it.

| Module | Holds | Depends on |
|---|---|---|
| `hmi_project` | Project folder, metadata, load and save orchestration | everything below |
| `hmi_screen` | Screens and the graphic objects on them | `hmi_expr`, `hmi_toml` |
| `hmi_tag` | Global tag list, IDs, values, quality | `hmi_toml` |
| `hmi_expr` | Binding and expression parse and evaluate (Q-04) | `hmi_tag` |
| `hmi_play` | The tick: evaluate bindings, advance animation (R-EDT-04) | `hmi_screen`, `hmi_tag`, `hmi_expr` |
| `hmi_toml` | TOML read, and canonical write, over tomlc17 | — |
| `hmi_net` | Tag protocol codec and client (R-NET-04) | `hmi_tag` |
| `hmi_connection` | Connector interface, and one `connection_<name>` module per connector (D-28) | `hmi_tag` |

What `hmi_play` hands back to an app — a draw list, a renderer it calls, or a scene the app walks — is the open seam in Q-16. The module list is a v1 working shape, not a frozen boundary.

**Not in the repo:**

- `hmi-web-runtime` — **killed** (D-01). No browser HMI, no JavaScript runtime.
- A small download website — a side project whose only job would be handing someone a preconfigured native client (and possibly project info / backups). Name TBD, existence TBD (Q-13). Not an HMI runtime, not in HMI scope.

---

## 5. Requirements

### 5.1 Platform, language, and build — `R-PLT`

| ID | Level | Requirement |
|---|---|---|
| **R-PLT-01** | MUST | Implementation language is C++ written in **Petzold C style**: blatant over clever, straightforward, easy to read. |
| **R-PLT-02** | MUST | Windows is the only supported platform for v1. The codebase is structured for multi-platform, but no other platform is validated. |
| **R-PLT-03** | MUST | Builds are driven by a **batch script that runs compile commands directly**. No CMake, no Ninja, no other build system. |
| **R-PLT-04** | MUST | Per-platform compilers: Windows → MSVC; Linux → GCC; Mac → Clang. Linux builds use a shell script; Mac is unspecified. |
| **R-PLT-05** | MUST | Third-party dependencies are avoided. A dependency is permitted only when explicitly accepted and named for that project. |
| **R-PLT-06** | MUST | Prefer a platform-specific implementation over a portable abstraction wrapper. |
| **R-PLT-07** | MUST | Editor and runtimes use a game-engine-style platform entry point (Godot-like). There is **no `main.cpp`**; entry lives in `platform_windows.cpp`, `platform_linux.cpp`, etc. |
| **R-PLT-08** | MUST | `hmi-library` has no platform entry point. It is a library. |
| **R-PLT-09** | MUST | Windowing on Windows is **raw Win32**. GLFW, SDL, and equivalent windowing abstractions are prohibited (see §7). |
| **R-PLT-10** | MUST | Input is keyboard and mouse only, read from the platform layer. No controller support. No SDL for input. |
| **R-PLT-11** | MUST | Editor and runtimes are built around a **tick/update loop with a renderer** — the HMI is game-like: many on-screen objects updating and animating. |
| **R-PLT-12** | DEFERRED | Linux windowing backend (Wayland vs X) and the Mac entry point are undecided (Q-06); the platform-layer split must not depend on the answer. |

### 5.2 The library — `R-LIB`

`hmi-library` is the product; the four executables are shells over it (D-15). The rest of §5 says what the stack does — this says how the library that implements it is shaped. Nothing here is discoverable from the other sections, and all of it constrains the first file anyone writes.

| ID | Level | Requirement |
|---|---|---|
| **R-LIB-01** | MUST | The library owns the project model, the tag model, file load and save, expression evaluation, and the play/run tick. An executable that grows model code of its own is the bug — windowing, input, and rasterization are the only things that belong in a shell. |
| **R-LIB-02** | MUST | The library ships as **one static library**, with its third-party code compiled into the same `.lib`. No DLL. The CRT links statically, so a deployment stays a folder copy with no redistributable to chase (R-DEP-01). |
| **R-LIB-03** | MUST | The library has **one public header**. No third-party header appears in it, and a consumer needs no third-party include paths. |
| **R-LIB-04** | MUST | The API is **free functions prefixed `hmi_`, operating on plain structs passed by pointer**. No classes carrying behaviour, no inheritance, no templates of our own authorship (R-PLT-01). |
| **R-LIB-05** | MUST | Data structures are plain structs whose members may be `std::vector` and `std::string` (D-17). Hand-rolled growth code and hand-rolled string handling are what is being avoided; hidden allocation is the accepted price. |
| **R-LIB-06** | MUST | **Errors are returned, never thrown** (D-18). A fallible function returns `bool` and fills a caller-supplied error struct. The library raises no exception of its own. |
| **R-LIB-07** | MUST | A load failure names **the file and the line**. R-PRJ-06 walks a folder and parses everything in it; "the project failed to load" is not an acceptable diagnostic. |
| **R-LIB-08** | MUST | Strings inside the library are **UTF-8** (D-21). Conversion to UTF-16 happens in the platform layer at the Win32 boundary and nowhere else. |
| **R-LIB-09** | MUST | The library **starts no threads** (D-22). Anything ongoing — a tag client draining a socket — is advanced by the app calling a library function from its tick. |
| **R-LIB-10** | MUST | The library is **headless-testable**: no window, no renderer, no platform entry point (R-PLT-08). Every feature in it can be driven from `hmi-cli` alone (R-CLI-02). |
| **R-LIB-11** | MUST | Third-party accepted for this project under R-PLT-05: **SQLite** and **tomlc17**. Nothing else without a new entry here and in D-23. |
| **R-LIB-12** | SHOULD | Every library feature lands together with the CLI verb or CLI-driven check that exercises it, so the closed loop of R-CLI-01 stays real rather than aspirational. |
| **R-LIB-15** | MUST | The play tick takes an **elapsed-time delta in seconds** supplied by the caller (D-26). The library reads no clock of its own. |
| **R-LIB-16** | MUST | Animation is a function of accumulated delta, never of a frame count, so timing does not change with refresh rate or frame rate. |
| **R-LIB-13** | MUST | Connectors are **modules inside the library**, behind one connector interface (D-28). `connection_<name>` (R-TAG-09) names a source file in this library, not a separate project. |
| **R-LIB-17** | SHOULD | A connector that would drag a heavy vendor SDK into every executable is the trigger to revisit D-28, not a reason to make an exception quietly. |
| **R-LIB-14** | DEFERRED | The shape of what `hmi_play` hands an app, and therefore whether a scene or draw module exists at all, waits on the renderer seam (Q-16). |

### 5.3 Project model — `R-PRJ`

| ID | Level | Requirement |
|---|---|---|
| **R-PRJ-01** | MUST | A project is a **folder**, not a single file (D-02). |
| **R-PRJ-02** | MUST | Each screen is its own file within the project folder. |
| **R-PRJ-03** | MUST | The project folder contains project metadata (name, description). |
| **R-PRJ-04** | MUST | The project folder contains one **global tags file**. Tags are not stored per screen (D-03). |
| **R-PRJ-05** | MUST | The project folder contains a graphics library / packages folder. |
| **R-PRJ-06** | MUST | Loading a project = walk the folder and parse each file. No index, no database, no build step. |
| **R-PRJ-07** | MUST | Sharing, import, and export are **file and folder copies**. If import/export menus are ever added, they are only "copy file to chosen path" / "copy file from chosen path". |
| **R-PRJ-08** | SHOULD | The on-disk contents above are a working shape, not a frozen schema; the schema may evolve within v1. |
| **R-PRJ-09** | DEFERRED | Packing a project to a single file remains possible later as a regret-fix. Do not build it now. |
| **R-PRJ-10** | MUST | The project metadata file carries a **single `schema` integer** covering the whole project (D-24). Screens, the tags file, and package files are not stamped individually. A file with no `schema` key reads as `1`. |
| **R-PRJ-11** | MUST | A project whose `schema` is **newer than the build** is refused with a message that says so, and is never partially read. One that is older is upgraded in memory on load, and the current number is written on the next save. |

### 5.4 Tags and data — `R-TAG`

| ID | Level | Requirement |
|---|---|---|
| **R-TAG-01** | MUST | The HMI owns **tags as a first-class concept**, independent of any data source. |
| **R-TAG-02** | MUST | Tags are a single central/global list per project — one source of truth. |
| **R-TAG-03** | MUST | Screens reference tags **by ID**. |
| **R-TAG-04** | MUST | One tag referenced from many screens is the normal, supported case. |
| **R-TAG-05** | MUST | A tag may originate from any source, not only a PLC address (e.g. network-switch status). |
| **R-TAG-06** | MUST | Connectors **advertise which tags they can serve**; tags are not defined by the connector's addressing scheme. |
| **R-TAG-07** | MUST | The editor and the runtimes **never talk directly to a PLC**. They talk to connections only (D-07). |
| **R-TAG-08** | SHOULD | Connection types planned, not all built upfront: OPC, SQLite, SQL Server / generic SQL, raw TCP. Near-term targets are SQLite, SQL Server (or similar), and raw TCP. |
| **R-TAG-09** | MUST | Vendor-specific connections follow a `connection_<name>` pattern. This names a source file inside `hmi-library` (R-LIB-13, D-28), not a separate project. |
| **R-TAG-10** | DEFERRED | How connections are configured on a project is undecided (Q-10). |
| **R-TAG-11** | MUST | A tag ID is a **`uint32_t` assigned when the tag is created**, written into the tags file, and **never reused** after a delete (D-19). |
| **R-TAG-12** | MUST | A reference to an ID that no tag holds is a **load error naming the referencing file** (R-LIB-07). It never silently resolves to a different tag. |
| **R-TAG-13** | MUST | Renaming a tag changes no ID and touches no screen file. |
| **R-TAG-14** | MUST | In-memory tag value types for v1: **bool, 64-bit integer, double, string** — the set R-GFX-05 and R-CFG-04 already imply. How these are encoded on the wire stays open (Q-11). |
| **R-TAG-15** | MUST | Every tag value carries a **quality** beside it (R-NET-04). Quality is **two states — good or bad** (D-27). A value that has never been received is bad. |
| **R-TAG-16** | MUST | Quality occupies a **whole byte** on the wire and in memory even though v1 defines two values, so the set can widen later without moving a field (D-27). |

### 5.5 Wire protocol and server — `R-NET`

| ID | Level | Requirement |
|---|---|---|
| **R-NET-01** | MUST | The server's only job is to stream **raw tag values**. It performs no visual evaluation (D-06). |
| **R-NET-02** | MUST | The client evaluates all visual decisions — color, animation, position, visibility. |
| **R-NET-03** | MUST | Transport is **raw TCP**, so every app in the stack can speak the same protocol and be troubleshot remotely without touching an operator screen. |
| **R-NET-04** | MUST | The hot path carries **tag ID + value + quality**, never tag names. |
| **R-NET-05** | SHOULD | A startup synchronization exchange maps tag names to IDs. |
| **R-NET-06** | DEFERRED | Poll vs push vs poll-with-sequence is undecided (Q-03). Prior experience: poll + change token fought desync and needed a periodic full refresh — a chosen design must state how it avoids that. |
| **R-NET-07** | — | *Sizing reference, not a requirement:* 2,000 tags × ~32 bytes ≈ 64 KB for a full sweep. On-change updates are therefore a CPU win more than a bandwidth win. |
| **R-NET-08** | DEFERRED | Quality codes and value-type encoding on the wire are undecided (Q-11). |

### 5.6 Deployment — `R-DEP`

| ID | Level | Requirement |
|---|---|---|
| **R-DEP-01** | MUST | Deployment is **folder-first copy-around**: author in the editor, copy the folder to the machine running the HMI, open it on start. |
| **R-DEP-02** | MUST | Updating a deployment means copying the new folder, or the changed files, over the old one. |
| **R-DEP-03** | MUST | There is exactly **one project load path**. A future server-fetch of a project folder must be a thin layer over the same format — do not build a second loader (D-05). |
| **R-DEP-04** | — | Assumption: most installs are one or two machines. Fleet auto-sync is the exception, not the design center. |
| **R-DEP-05** | DEFERRED | Live multi-user project serving. |

### 5.7 Graphics and screens — `R-GFX`

| ID | Level | Requirement |
|---|---|---|
| **R-GFX-01** | MUST | Coordinates are **pixels, Godot-style**: position and size in pixels. |
| **R-GFX-02** | MUST | **No rotation** on graphic objects. |
| **R-GFX-03** | SHOULD | Scale is discouraged; resize via font size or width/height instead. Whether scale exists at all is open (Q-07). |
| **R-GFX-04** | MUST | Properties common to graphic objects: position, size, and fill/line color where relevant. |
| **R-GFX-05** | MUST | v1 object kinds: **label**, **text box / input field** (string, integer, float), **button**, **shape** (rectangle, circle, custom path), **template**. |
| **R-GFX-06** | MUST | A **package** is a folder of related graphics (e.g. a VHS package with conveyors, a process-plant package with valves, a defaults package with rectangle/square). Sharing a package is copying the folder. |
| **R-GFX-07** | MUST | Do **not** split every primitive into its own file merely to please git. Granularity: primitives may share files inside the defaults package; each custom template gets its own file inside its package. |
| **R-GFX-08** | SHOULD | Custom shapes are authored with line/curve tools; closing a loop enables fill. **SVG is the default storage format** unless a better one is chosen (Q-05). |
| **R-GFX-09** | SHOULD | Built-in shapes may simply be pre-provided shapes in the defaults package rather than special-cased code. |
| **R-GFX-10** | MUST | A **template instance stays linked to its template definition**. |
| **R-GFX-11** | MUST | A template may expose **custom properties** (e.g. conveyor name). The user fills them per instance in the inspector, and the template binds child objects to them (R-CFG-05). |
| **R-GFX-12** | SHOULD | An **image** object kind is wanted; details undefined. |
| **R-GFX-13** | DEFERRED | An input number-spinner control (Q-09). |
| **R-GFX-15** | MUST | A screen declares its **authored canvas size in pixels**. The runtime scales the whole scene by a **single uniform factor** to fit the window and letterboxes the leftover axis (D-25). Layout is identical on every monitor. |
| **R-GFX-16** | MUST | The uniform fit factor is a **viewport transform applied once**, not a scale property on objects. It has no bearing on Q-07, which is about per-object scale. |
| **R-GFX-14** | DEFERRED | Charts. If a package wants a chart template later, it is **configured** in the inspector (which tags, what time range) — never defined by a script. Building a trending product is a non-goal (§7). |

### 5.8 Configuration and expressions — `R-CFG` — **LOCKED for v1**

| ID | Level | Requirement |
|---|---|---|
| **R-CFG-01** | MUST | **v1 is configuration only. No scripting engine ships in v1** (D-09). |
| **R-CFG-02** | MUST | Graphic object properties live in **data — TOML preferred** — on disk, per object/screen as appropriate. |
| **R-CFG-03** | MUST | C++ owns the tick, the bindings, and the render. |
| **R-CFG-04** | MUST | Bindings and expressions are **typed text** in the TOML (and later in an inspector field). Users type `if`, `and`/`or`, tag references, and basic math. UI-only configuration with no typed expressions is rejected (§7). |
| **R-CFG-05** | MUST | v1 configuration must cover the 99% cases: **show a value**; **change color, position, and similar visual properties**; **navigate to a screen**; **show a popup**; **bind a template custom property to a child label** via an explicit property reference — not `$`-substitution stuffed into arbitrary strings. |
| **R-CFG-06** | MUST | The TOML file is the **single source of truth**. Any inspector is a second *view* of that file, never a second source of truth. |
| **R-CFG-07** | SHOULD | The v1 editor may present configuration as a plain text window on the TOML file. |
| **R-CFG-08** | DEFERRED | Exact expression grammar — `if`/`and`/`or`, operator set, tag references, template property references (Q-04). |
| **R-CFG-09** | MUST | A reserved field such as `on_change_script` is a **known schema field that v1 parses, holds, writes back, and never executes**. It cannot be an unknown key, because the writer discards those (R-CFG-11). |
| **R-CFG-10** | MUST | Saving **regenerates the file from the in-memory model** in canonical form (D-20). Comments do not survive a save. |
| **R-CFG-11** | MUST | Keys the schema does not define are **not preserved**. Therefore: anything that must survive a save is a field in the model. There is no passthrough of unrecognized data. |
| **R-CFG-12** | SHOULD | Canonical means a stable key order and stable formatting, so that re-saving an unchanged screen produces a byte-identical file and git shows nothing. This is what keeps R-CFG-10 from churning every diff. |

**V2 scripting door — do not build now.** If scripting is ever added, these constraints hold (D-10):

- TOML still owns properties. Scripts never become the object model.
- Configuration points at a **Lua file path**, never a large inline string — files diff, strings do not.
- The editor may scaffold a script with empty callbacks (`on_click`, `on_change`, …) for the user to fill in.
- Scripts are pure-ish compute: **read tags, write tags**. No return-value type system, no "Lua owns the widget" — C++ already knows how to flush a tag to the PLC.
- Lua would be an explicit third-party accept under R-PLT-05, since it compiles into the binary.

### 5.9 Editor — `R-EDT`

| ID | Level | Requirement |
|---|---|---|
| **R-EDT-01** | MUST | The editor opens a project folder, draws static objects on screens, and saves. |
| **R-EDT-02** | MUST | The editor uses the same `hmi-library` project APIs as the CLI and runtimes — no editor-private project model. |
| **R-EDT-03** | MUST | The editor provides a **play/test mode** that runs the graphics. |
| **R-EDT-04** | MUST | The play/run path is implemented **in `hmi-library`** and shared with the runtime. |
| **R-EDT-05** | DEFERRED | Form-based inspector as a view over TOML — when, not whether (Q-12). |
| **R-EDT-06** | DEFERRED | Editor chrome and renderer details (Q-12). |

### 5.10 CLI — `R-CLI`

| ID | Level | Requirement |
|---|---|---|
| **R-CLI-01** | MUST | The CLI is the **closed-loop test harness** for the library. |
| **R-CLI-02** | MUST | It must be possible to **build and manipulate an entire project using `hmi-library` + `hmi-cli` alone**, with no editor and no runtime. |
| **R-CLI-03** | MUST | Project editing and manipulation features are built against library + CLI **first**; the editor and runtimes then call the same APIs. |
| **R-CLI-04** | MUST | v1 CLI verbs at minimum: create a project, dump it, list its contents. |

### 5.11 Station roles — `R-ROL` — not designed this pass

| ID | Level | Requirement |
|---|---|---|
| **R-ROL-01** | DEFERRED | Access control is **role-based per station**, typically baked in at install — not a per-person account on the plant floor. |
| **R-ROL-02** | DEFERRED | Two roles at minimum: **command station** (may write) and **view station** (may not). |
| **R-ROL-03** | DEFERRED | Writes to the PLC / outbound values are gated by role. |
| **R-ROL-04** | DEFERRED | Navigation between screens remains permitted on a view station. |
| **R-ROL-05** | DEFERRED | The finer split — local-only tag tweaks vs actual outbound writes — is unresolved. |
| **R-ROL-06** | DEFERRED | Pre-downloading a client already stamped with a role. |
| **R-ROL-07** | — | *Context:* remote web control was a safety smell (a Tennessee plant with a Florida vendor watching graphics; the web path had to hard-disable writes). Killing the web runtime removes that entire class of problem. Remote VPN + native client + role is a later product question. |

### 5.12 Alarms — `R-ALM`

| ID | Level | Requirement |
|---|---|---|
| **R-ALM-01** | DEFERRED | The library may eventually need an alarm concept. Undecided, out of scope for the visual pass (Q-02). |

### 5.13 Mobile — `R-MOB`

| ID | Level | Requirement |
|---|---|---|
| **R-MOB-01** | DEFERRED | A tablet-native runtime (APK / sideload) is a maybe-later (Q-14). |
| **R-MOB-02** | — | Phone screens are **not a target** (§7). |

---

## 6. Design decisions

Each entry is closed unless reopened here explicitly.

**D-01 — No web runtime.**
*Decision:* Native client and native server only. No browser HMI, no JavaScript runtime.
*Consequence:* **No design decision may be made to accommodate a browser.** Server-evaluates-and-sends-resolved-scene is off the table (D-06 follows from this). The remote-write safety problem in R-ROL-07 disappears.

**D-02 — A project is a folder.**
*Decision:* Folder of files, replacing an earlier lean toward a single project file.
*Rationale:* Source control — the industry is moving there and one fat file diffs badly. One file per screen is the big git win. Sharing a screen or graphics package becomes a copy. Multi-user hurts less: two people editing two screens are two files, not one file version control has to splice.
*Escape hatch:* Packing to a single file later remains possible (R-PRJ-09).

**D-03 — Tags are global, referenced by ID.**
*Rationale:* Per-screen tag databases were rejected — shadow tags, rename pain, backend dedup, and it is atypical for SCADA. One tag on many screens is the normal case.

**D-04 — Naming: label vs text box.**
*Decision:* "Label" for display text, "text box / input field" for operator entry. Adopted for now; revisit only with a reason.

**D-05 — One load path, forever.**
*Decision:* Folder-on-disk is the only way a project is loaded. A future server fetch is a thin layer that lands a folder and hands it to the same loader.
*Rationale:* Two load paths is the classic place where the two formats drift apart.

**D-06 — Smart clients, thin data server.**
*Decision:* The server streams raw tag values; the client owns every visual decision.
*Rationale:* Follows from D-01 — with no browser to feed a resolved scene, there is no reason for the server to know what a color is. Keeps the server small and troubleshootable.

**D-07 — Tags first-class, connectors pluggable.**
*Decision:* Editor and runtime address tags; only connections address devices.
*Rationale:* Tags come from anywhere — a PLC, a database, a network switch. Binding the HMI to PLC addressing would exclude the rest.

**D-08 — Raw TCP as the stack's common bus.**
*Rationale:* Every app in the stack can speak it, including future station apps, which makes remote troubleshooting possible without touching an operator screen.

**D-09 — v1 is configuration-only. LOCKED.**
*Decision:* TOML data model, C++ evaluates bindings and expressions, no Lua in v1.
*Rationale:* Simplicity first (§1). The 99% list in R-CFG-05 is what a control-room HMI actually needs, and it does not need a VM.
*Also rejected here:* UI-only configuration with no typed expressions — people need to type `if`, and/or, tag refs, and math.

**D-10 — The V2 scripting door is deliberately narrow.**
*Decision:* If scripting ever ships, it obeys the constraints listed under §5.8.
*Rejected future:* Lua runs first every frame and C++ merely paints whatever Lua left in memory. That is a different product; it is parked, not planned.

**D-11 — Control-room HMI, not an app platform.**
*Rationale:* Ignition-as-app-platform is a real commercial pattern, and this hobby project is not that product. Manual encoding consoles, scan-gun wizards, sortation engines, and BSD/PGD application flows are separate native apps on the tag bus.

**D-12 — Pixel positioning, no rotation, scale discouraged.**
*Rationale:* Simplicity in the renderer and predictability in the editor. Resizing text is a font-size change, not a transform.

**D-13 — Package-level file granularity.**
*Decision:* A package is a folder; primitives may share a file; custom templates get their own file.
*Rationale:* Git friendliness is a goal, but not to the point of thousands of two-line files.

**D-14 — Discuss one feature bucket per session where possible.**
The three buckets are: (1) tagging/data, (2) visual/graphics, (3) runtime interaction — where the project lives, how clients get it, sync, multi-user, deployment, station roles.

**D-15 — The library is the product.**
*Decision:* `hmi-library` holds the project model, tags, expressions, load and save, and the play tick. `hmi-editor`, `hmi-cli`, and the two runtimes are shells that supply a window, input, and pixels.
*Rationale:* §4 already calls it "the majority of the code" and R-EDT-04 already puts the play path there. Saying it as a rule makes the shells' job falsifiable — if an executable grows model code, that is the bug, and there is now a line to point at.

**D-16 — One static library, one public header.**
*Decision:* SQLite and tomlc17 compile into `hmi_library.lib`. The public header names no third-party type.
*Rationale:* A consumer links one file and needs no include paths, and swapping a dependency never touches four projects. The CRT links statically for the same reason deployment is a folder copy (R-DEP-01): nothing to install on the target machine.

**D-17 — C-style API over standard containers.**
*Decision:* Free functions, plain structs, no inheritance and no templates of our own — but `std::vector` and `std::string` do the allocating.
*Rationale:* R-PLT-01's "Petzold style" is about how the code *reads*, not about refusing the standard library. An arena with fixed-cap char arrays would be more literally C, and it buys speed at the price of hand-writing every growth path and every string routine — and §1 ranks simplicity above performance. Revisit only if the tick is measurably allocating.
*Rejected:* arena plus fixed-cap arrays; and the hybrid that arenas the hot path while `std::` holds the rest, because it makes every new file start with "which half am I in?"

**D-18 — Errors are returned, not thrown.**
*Decision:* A fallible function returns `bool` and fills a caller-supplied error struct. The library throws nothing of its own.
*Rationale:* Loading is the main failure surface, and it is a reporting problem rather than a control-flow one. The CLI wants to print `screens/main.toml:14: unknown key` and carry on to the next file, which is awkward to express as an unwind. `/EHsc` stays on for the standard library's sake; that is not an invitation.

**D-19 — Tag IDs are stable and never reused.**
*Decision:* `uint32_t` assigned at creation, stored in the tags file, never handed out again after a delete. Screens store the number and the wire carries it unchanged (R-NET-04).
*Rationale:* The alternatives fail *quietly*, which is the worst property a SCADA screen can have. An array index silently repoints every later reference when a tag is deleted — the screen shows the wrong value and nothing reports it. A name hash breaks every reference on a rename and collides in silence. A stable ID makes a dangling reference loud (R-TAG-12) and makes renaming free, which is the ergonomic that actually matters: tags get renamed constantly and deleted rarely.

**D-20 — The TOML writer regenerates; the model is the schema.**
*Decision:* Saving prints the in-memory model in canonical form. Comments do not survive. Keys the schema does not define do not survive.
*Rationale:* The alternative is tracking the byte span of every value and splicing edits in place — a position-preserving layer written on top of tomlc17, which reports values and not positions. That is a real body of code standing between here and M1, bought to protect comments in files that the inspector will eventually be the normal way to edit (Q-12).
*Consequence:* R-CFG-09's reserved field cannot ride along as an unknown key. It becomes a known field that is parsed, held, written back, and never executed — which keeps the D-10 scripting door open without a passthrough mechanism. R-CFG-12 also matters more than it looks: canonical output is what stops a save from churning the diff.
*Accepted cost:* a hand-written comment in a screen file is lost the first time the editor saves that screen. If that turns painful, the fix is to reopen D-20, not to bolt a passthrough bag onto the writer.

**D-21 — UTF-8 inside, UTF-16 at the boundary.**
*Decision:* Every string in the library is UTF-8. The platform layer converts for Win32 calls.
*Rationale:* TOML is UTF-8 by specification, so the file format has already decided it. Converting once at the edge keeps encoding out of the model, and keeps a future Linux port (R-PLT-02) from being a string rewrite.

**D-22 — The library owns no threads.**
*Decision:* Nothing in the library starts a thread. Ongoing work is advanced by the app calling into it from its tick.
*Rationale:* Simplicity first (§1), and it is what keeps the library headless-testable from the CLI (R-LIB-10), where there is no tick and no frame at all. The pressure will arrive at M4 with the tag client; the intended answer there is a socket the app drains each frame, not a thread the library hides (Q-17).

**D-28 — Connectors live in the library.**
*Decision:* a connector is a module in `hmi-library` behind one interface, named `connection_<name>` (R-TAG-09).
*Rationale:* it is what the build already does — SQLite is vendored into `hmi_library.lib` today — and it is the only arrangement that keeps R-LIB-10 true, because `hmi-cli` can then drive a real connector headlessly with no server and no window. Splitting connectors into their own projects would quarantine vendor SDKs nicely, but it buys that with a build.bat per connector and a CLI that has to link them all back in to test them. Putting them in `hmi-runtime-server` alone is the tightest reading of D-06's thin server, but it lands real logic inside an executable, which is precisely what D-15 says a shell must not hold.
*Accepted cost:* every executable links every connector, including the editor, which will never open a database. At SQLite's size that is a non-issue; at an OPC SDK's size it may not be.
*Revisit when:* a connector needs a vendor SDK large enough that the editor's build feels it (R-LIB-17). That is the signal to split, and splitting later is a build change rather than a design change — the interface is the same either way.

**D-27 — Quality is good or bad, and nothing else.**
*Decision:* two states. A tag value is trustworthy or it is not. Never-received, stale, and source-reported-fault all read as bad.
*Rationale:* simplicity first (§1). Two states is one branch in the renderer and one argument that never has to be had — every screen treats not-good identically, and there is no per-object question of which degraded state deserves which colour.
*Rejected:* a four-state good/stale/bad/unknown split; and OPC UA's 32-bit status codes, which are a large vocabulary to carry when OPC is one planned connection type of four (R-TAG-08) and the renderer would collapse them to a handful of visual states anyway.
*Accepted cost:* the screen cannot tell an operator *why* a value is untrustworthy. "The sensor failed", "the network hiccuped", and "we have never connected to this source" are one pixel. Diagnosing which one it is means reading logs or the connection state rather than the screen. That is a live trade, not an oversight — if it starts costing real troubleshooting time, D-27 is the entry to reopen.
*Door left open:* R-TAG-16 spends a full byte on a one-bit field precisely so widening the set later is a value change and not a wire-format change. Q-11 still owns the encoding.

**D-26 — The tick takes a delta; the library reads no clock.**
*Decision:* the app measures elapsed time and passes it in as seconds. Animation accumulates that delta. The library never calls a timing function itself.
*Rationale:* it makes timing correct by construction across refresh rates — a one-second blink is one second on 60Hz, on 144Hz, and on a station that is struggling — without the app having to own an accumulator and a catch-up loop the way a fixed step demands. It also keeps R-LIB-10 honest: `hmi-cli` has no frame loop at all, and a delta it chooses is what lets it drive and assert on animation headlessly. Absolute-time ticking would phase-lock every station's blink together, which is a nicety, but it puts a clock and a last-seen timestamp inside the library, against D-22's grain and harder to reset between CLI runs.
*Consequence:* the library holds no time state beyond what an animation accumulates, and a test can advance a screen by an hour in one call.

**D-25 — Fixed canvas, uniform fit, letterboxed.**
*Decision:* a screen declares the pixel size it was authored at. The runtime picks one scale factor, applies it to the whole scene, and puts bars on the axis that does not fill.
*Rationale:* control-room monitors are not uniform, and the two alternatives each give something away that matters more than the bars do. Stretching to fill turns circles into ellipses on any monitor whose aspect ratio differs from the authoring one — the drawing stops being what was drawn. Refusing to scale at all is the simplest renderer, but a screen authored at 1920 silently loses whatever sits past the right edge of a 1366 laptop, and losing a *control* off the edge of an operator screen is not a cosmetic failure.
*Note:* this is a viewport transform applied once per frame, not per-object scale. Q-07 — whether objects have a scale property at all — is untouched by it (R-GFX-16).

**D-24 — One schema number, carried by the project.**
*Decision:* project metadata carries `schema = N` for the whole project. Nothing else is stamped. Absent means `1`.
*Rationale:* R-PRJ-08 expects the on-disk shape to move during v1, and D-20's writer regenerates files from the model — so an old build opening a newer project does not merely misread it, it **saves the damage back**, because R-CFG-11 silently drops what it did not understand. The version number is what converts that from data loss into a refusal (R-PRJ-11). One number rather than one per file because a project is authored, copied, and deployed as a unit (R-DEP-01); per-file stamps buy independent rejection nobody has asked for, and let a project become internally inconsistent.
*Timing:* this is a line of TOML today and a permanent compatibility rule later. There is no cheaper moment than before the first project exists.

**D-23 — Third-party accepted for `hmi-library`: SQLite and tomlc17.**
*Decision:* Both are accepted under R-PLT-05 and vendored in-tree.
*Rationale:* TOML is the configuration format (R-CFG-02), and writing a TOML parser is not the interesting part of this project. SQLite is here for the SQLite connection type (R-TAG-08) and is a plausible first real connector at M4.
*Note:* this records the per-project answer Q-15 asks for, for this project only. `hmi-editor` vendors imgui and still has no such entry.

---

## 7. Non-goals and rejected approaches

Closed. Each line is a thing that will **not** be built, and why.

| Rejected | Reason |
|---|---|
| Browser HMI / web runtime / VNC-style web fallback | D-01. Also removes the remote-write safety problem (R-ROL-07). |
| Server evaluates logic and ships a resolved scene to JS | Dead with the web runtime; D-06. |
| Any design decision made to accommodate a browser | D-01 is absolute, not a default. |
| Single-file project as the primary format | D-02 — folder won. Pack-to-one-file survives only as a possible later regret-fix. |
| Per-screen tag databases | D-03 — shadow tags, rename pain, dedup. |
| GLFW / SDL as the window and input layer | R-PLT-06, R-PLT-09 — prefer platform-specific. |
| CMake / Ninja / any build system | R-PLT-03 — a batch script running compile commands is enough. |
| UI-only configuration with no typed expressions | D-09 — users must be able to type conditions and math. |
| Lua owning object state or running the frame | D-10 — parked as "design two". |
| A first-party trending / charting product | R-GFX-14 — configure a chart template if one is ever wanted. |
| Station apps (MEC, BSD, scan-gun wizards, sortation) inside the HMI runtime | D-11 — separate native apps on the tag bus. |
| Mobile phone as a target | R-MOB-02. Tablet is a maybe (Q-14). |
| Controller / gamepad input | R-PLT-10. |
| Comment- and layout-preserving TOML round-trip | D-20 — the writer regenerates; canonical output (R-CFG-12) is the mitigation. |
| A passthrough bag for unrecognized TOML keys | D-20 — anything that must survive a save is a field in the model (R-CFG-11). |
| Array-index or name-hash tag IDs | D-19 — both fail silently. IDs are stable and never reused. |
| Graded or OPC-style tag quality | D-27 — quality is good or bad; the byte is reserved in case that changes. |
| Exceptions as control flow inside the library | D-18 — fallible functions return `bool` and fill an error struct. |
| Threads owned by `hmi-library` | D-22 — the app drives the library from its tick. |
| Shipping `hmi-library` as a DLL | D-16 — one static lib, static CRT, folder-copy deployment. |

---

## 8. Delivery plan

Milestones are sequential. Each one's exit criteria are the requirements it satisfies.

**M1 — Project model and CLI.**
Project folder, screens, static objects, no tags. CLI can create, dump, and list.
*Exits:* R-PRJ-01…07, R-PRJ-10, R-PRJ-11, R-CLI-01…04, R-CFG-02, R-CFG-06, R-CFG-09…12, R-LIB-01…08, R-LIB-10…12.

**M2 — Editor as a dumb painter.**
Open a project, draw, save, render a static scene.
*Exits:* R-EDT-01, R-EDT-02, R-GFX-01…07, R-GFX-15, R-GFX-16, R-PLT-07…11.

**M3 — Tags and fake data.**
Tag model, a fake data source, one bound property, play mode.
*Exits:* R-TAG-01…06, R-TAG-11…15, R-CFG-01…05, R-EDT-03, R-EDT-04, R-LIB-15, R-LIB-16.

**M4 — One real connector.**
Pick one of SQLite / SQL Server / raw TCP and make it real end to end.
*Exits:* R-TAG-07, R-TAG-08, R-TAG-09, R-NET-01…05, R-DEP-01…03, R-LIB-09, R-LIB-13, R-LIB-17.

**M5 — Breadth.**
Templates with custom properties, custom paths, input fields, then the deferred set: alarms, station roles, download site.
*Exits:* R-GFX-08…12, and re-opens the deferred requirement blocks in scope order.

---

## 9. Open questions

| ID | Question | Blocks |
|---|---|---|
| **Q-01** | Product / mega-repo name. | Nothing technical |
| **Q-02** | Alarm model — whether the library carries the concept at all (R-ALM-01). | M5 |
| **Q-03** | Wire format specifics: poll vs push, sequence vs timestamp, startup tag-ID sync (R-NET-06). | M4 |
| **Q-04** | Expression grammar: `if`/and/or, operator set, tag refs, template property refs (R-CFG-08). | M3 |
| **Q-05** | Custom shape storage — SVG or something else (R-GFX-08). | M5 |
| **Q-06** | Linux windowing (Wayland vs X); Mac entry point (R-PLT-12). | Post-v1 |
| **Q-07** | Does scale exist at all (R-GFX-03)? | M2 |
| **Q-08** | Name for the graphics module / "graphics library". | Nothing technical |
| **Q-09** | Number-spinner input in v1 (R-GFX-13). | M5 |
| **Q-10** | How connections are configured on a project (R-TAG-10). | M4 |
| **Q-11** | Quality codes and value types on the wire (R-NET-08). | M4 |
| **Q-12** | When the inspector becomes a form view over TOML; renderer details and editor chrome (R-EDT-05, R-EDT-06). | M5 |
| **Q-13** | Whether the download site exists, and its name. | Out of scope |
| **Q-14** | Tablet native runtime (R-MOB-01). | Post-v1 |
| **Q-15** | Which third-party libraries each project accepts, if any (R-PLT-05). Answered for `hmi-library` (R-LIB-11, D-23); `hmi-editor` vendors imgui with no entry yet. Lua only if V2 scripting happens. | Per project |
| **Q-16** | Where the seam falls between the library's play tick and the apps' pixels: library emits a draw list, library calls a renderer interface, or each app walks the scene itself (R-LIB-14). As written, R-EDT-04 and R-PLT-11 overlap and the editor preview and the runtime could become two renderers that drift. | M2 |
| **Q-17** | How the tag client advances with no library-owned thread (D-22) — a socket drained per tick, and what happens to it when a tick runs long. | M4 |
| **Q-18** | *Answered.* Fixed authored canvas, uniform scale to fit, letterboxed (D-25, R-GFX-15, R-GFX-16). | Closed |
| **Q-19** | *Answered.* Caller-supplied delta in seconds; animation accumulates it; the library reads no clock (D-26, R-LIB-15, R-LIB-16). | Closed |
| **Q-20** | *Answered.* Two states, good or bad (D-27, R-TAG-15, R-TAG-16). Q-11 still owns how it is encoded on the wire. | Closed |
| **Q-21** | *Answered.* Project files carry a schema version stamp — one integer on the project, absent means 1 (D-24, R-PRJ-10, R-PRJ-11). | Closed |
| **Q-22** | *Answered.* Connectors are modules inside `hmi-library`; `connection_<name>` names a source file there (D-28, R-LIB-13, R-TAG-09). | Closed |

---

## 10. Change log

| Date | Change |
|---|---|
| 2026-09-01 | Filled in `hmi-library`, which had no requirements of its own despite being the majority of the code. Added §5.2 `R-LIB`; a module list and dependency direction in §4; tag identity and value types (R-TAG-11…15); the TOML save rule (R-CFG-10…12); decisions D-15…D-23; six non-goal rows; and open questions Q-16…Q-22. Q-21, Q-18, Q-19, Q-20 and Q-22 answered same day: one schema integer on the project (D-24, R-PRJ-10, R-PRJ-11), a fixed canvas scaled uniformly to fit (D-25, R-GFX-15, R-GFX-16), a delta-time play tick (D-26, R-LIB-15, R-LIB-16), two-state tag quality (D-27, R-TAG-15, R-TAG-16), and connectors as library modules (D-28, R-LIB-13, which also lifts R-TAG-09 from DEFERRED to MUST). **Level change:** R-CFG-09 moved DEFERRED → MUST and was restated — under D-20's regenerating writer, "ignored in v1" had no implementation, since ignoring a key on read means deleting it on the next save. **Renumbering:** inserting §5.2 shifted the former §5.2…§5.12 down to §5.3…§5.13. No requirement ID changed. |
| 2026-09-01 | Restructured voice-captured working notes into a requirements & design document. No decisions changed; content re-expressed as ID'd requirements, design decisions with rationale, non-goals, milestones, and open questions. |
