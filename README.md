# clusterhud

> **Work in progress.** Not released, not yet run on a real head unit or in a car. The API, the wire protocol and the file layout may still change without notice. Do not install it on a car from here.

A service for BMW, MINI and Toyota head units (NBT Evo, QNX 6.5, ARMv7) that lets apps draw into the instrument cluster and the head-up display. Apps link a small plain-C library (`libclusterhud`) and hand over what they want shown: turn-by-turn guidance data and the drawings (polygons and text lines) they make for the unit, pictures or video. The service draws nothing of its own: it fits the app's drawing to the unit (box, point limits, colours, text coding), paces the calls and decides who is shown where. One service process per head unit owns every output and decides who is shown where (BMW's own navigation always wins, then urgency, then the user's order). It talks to the car through transport back ends, and cars are described by family profiles, so an app never needs to know the car: it asks `chs_caps()` what it will get.

MIT licence. Design: `docs/ARCHITECTURE.md`.

## Status - read this first

**Nothing here has run on a real head unit or in a car yet.** What exists and how it is checked:

- client library, service core, arbiter, profiles, maneuver tables: unit and end-to-end tests on a computer, against the `null` back end;
- MOST back end (`most-hudterm`): tests against a scripted fake cluster; its call lists encode what nbtevo-carplay-advanced 1.5.2 sends, byte for byte. Its DSI link (`link_dsi.c`) compiles for the target but has never talked to a real DSI library;
- fitting and text coding (`src/render`) and the drawing helper library (`src/draw`): tests, and parity with 1.5.2's text bytes;
- SOME/IP guidance back end (`someip-ric`): tests against a fake cluster built from HMIEmu captures, not a real cluster;
- target build: `./build.sh` compiles and links and the aeabi check passes; the unit's own `libc.so.3` was not consulted (see the unverified imports the script prints).

Picture-in-picture (`someip-pip`): tests against a fake cluster and a fake QNX Screen library; on the head unit its frames go to a Screen window on the second display, never tried in a car (`docs/PIP_MODELS.md` sections 6 and 10). Not there yet: a real H.264 decoder (`src/render/h264_stub.c` refuses video), an installer, the app adapters. Figures in `docs/FAMILIES.md` carry their source (car / emu / fw / ref / ?); many come from emulation, not from cars.

## Build and test on a computer

```
make                 # out/host/clusterhud-svc, libclusterhud.a, libclusterhud-draw.a (the helpers), the tools
make test            # builds, then runs tests/run.sh (every tests/*/run.sh, 8 suites)
sh tests/e2e/run.sh  # one suite: the whole stack on the null back end
make clean           # removes $(OUT)
```

Sources are found by directory wildcards: a new file in a package's directory needs no Makefile edit. The service never links `src/draw`: that is the app-side helper library (`libclusterhud-draw.a`, `include/clusterhud_draw.h`); `demo_nav`, `demo_gauge`, `render_preview` and `most_trace` link it.

Real back ends are compiled in with `WITH`:

```
make WITH="most ric"                       # real back ends instead of null
make WITH=most NULL=1                      # ... and keep null in the list as well
make WITH=most NULL=1 OUT=out/host-most    # build into another directory, out/host stays untouched
```

Changing `WITH` or `NULL` rebuilds every object (a stamp file records the configuration).

## Run the service on a computer

With the `null` back end the service draws nothing and writes every call it would make to `$CHS_SHM_DIR/clusterhud-null.log`:

```
export CHS_PORT=42999 CHS_SHM_DIR=/tmp/chs CLUSTERHUD_HOME=/tmp/chs-home; mkdir -p $CHS_SHM_DIR
CHS_NULL_FAMILY=bmw-6wb out/host/clusterhud-svc &
out/host/chs_caps                                    # what this "car" has
out/host/demo_nav --loops 2 &  out/host/demo_gauge --run-s 10
cat $CHS_SHM_DIR/clusterhud-null.log
```

Environment: `CHS_PORT` (UDP port), `CHS_SHM_DIR` (instead of `/dev/shmem`), `CLUSTERHUD_HOME` (prefs, kept state), `CHS_NULL_FAMILY` (default `mini-f5x-hud`), `CHS_NULL_FACTORY`, `CHS_NULL_NOT_ALLOWED`, `CHS_NULL_OFF`, `CHS_NULL_MEASURE`, `CHS_NULL_DRAW_POLYS` (refuse drawings of more polygons: tests the refusal with its limit). With `CHS_NULL_FAMILY=g30-high` (a SOME/IP-like unit) the log shows `show_guidance` and drawings are refused. While it runs, a file `clusterhud-null-factory` (`cluster`, `hud`, `both`) in `$CHS_SHM_DIR` plays BMW's own output and `clusterhud-null-off` makes a display unavailable. `clusterhud-null-night` (`day`, `night`) sets day / night (`chs_caps.night`, `CHS_EV_CAPS_CHANGED`); each `show_drawing` line ends with the tones (`tones=R…C…E…X…`, and for up to 16 polygons `each=` the tone and the palette index it is drawn in now, `o` for an outline). The service writes its process id to `$CHS_SHM_DIR/clusterhud-pid`; `kill -TERM` clears what it shows and ends it. Tests never use the default port or `/dev/shmem`.

Demos: `demo_nav` plays a scripted route: guidance data, and a `chsd_guidance()` drawing where the unit takes drawings; `demo_gauge` sends a `chsd_widgets()` drawing. Other tools: `chs_caps`, `chs_clear`, `most_trace <family> <maneuver>` (the MOST calls for one maneuver), `most_clear`, `ric_send`, `ric_clear`, `render_preview` (SVG pictures of what the helpers make and what the service's fitting does to them).

## Build for the head unit

```
./build.sh              # NBT Evo (the default): plugin/libclusterhud.so, plugin/libclusterhud-svc.so and plugin/libclusterhud-draw.a
./build.sh entrynav2    # EntryNav2 / Entry Evo, from the same sources (TARGET=entrynav2 ./build.sh likewise) -> plugin/entrynav2/
./build.sh all          # both head units
RIC=0 ./build.sh        # without the SOME/IP guidance back end (MOST=0, PIP=0 likewise)
```

The same tree builds both head units (clusters and HUDs are shared between the cars; the head unit's own link is the low level that differs): what is per head unit is the script's table and the `CHS_LINUX` sections (`docs/BUILD_RULES.md`, `docs/ENTRYNAV2.md`). An EntryNav2 build links against a copy of the unit's root file system when `ENTRY_ROOTFS` points at one, otherwise against stand-ins and a verified import list.

Needs one pinned upstream LLVM (`toolchain.txt`, the same as nbtevo-carplay-advanced: clang with the ARM target (`-target armv7-none-eabi`, freestanding), `ld.lld`, `llvm-objdump`; macOS `brew install llvm lld`; `LLVM=<prefix>` picks it); the script stops with a message when one is missing or of another version. There are no system headers: target code includes `src/port/chs_port.h`. After linking, the script checks that no `__aeabi_*` helper is undefined and lists every undefined symbol of both libraries (the drawing helpers need `__aeabi_memcpy4`, which an app linking them gets from `src/port/chs_aeabi.c`), marking the ones no shipped plugin of nbtevo-carplay-advanced imports (look those up in the unit's `libc.so.3` before shipping). On the unit the service starts as `LD_PRELOAD=libclusterhud-svc.so /bin/cat`. Rules: `docs/BUILD_RULES.md`.

## Directory map

| Path | What |
|---|---|
| `include/clusterhud.h` | the public interface of the library |
| `src/proto` | wire structs shared by client and service |
| `src/client` | the client library |
| `src/svc` | service core (IPC, sessions, arbiter, prefs, state) |
| `src/render` | fitting a drawing to a unit (`fit.c`), text codings, compressed pictures |
| `src/draw` | the app-side helper library: standard arrows and gauges as drawings (`clusterhud_draw.h`) |
| `src/backend` | back end interface and list; `most_hudterm`, `someip_ric`, `null` |
| `src/profile`, `src/maneuver` | per-family data (checked against `docs/FAMILIES.md` by `tools/check_profiles.py`), phone maneuver tables |
| `src/port` | the few libc declarations and the `__aeabi_mem*` copies for the target |
| `tools` | demos, `chs_caps`, `chs_clear`, MOST and SOME/IP helpers |
| `tests` | `run.sh` runs every `tests/*/run.sh` |

## Documents

- `docs/ARCHITECTURE.md` - parts, content model, priority rule, switches
- `docs/PROTOCOL.md` - the datagrams between a library and the service
- `docs/FAMILIES.md` - what each car family can show, and where each figure comes from
- `docs/BUILD_RULES.md` - the two builds and the rules for code that goes to the unit
- `docs/SOURCES.md` - where code may come from
- `NOTICE` - findings of other projects used with permission
