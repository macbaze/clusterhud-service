# Sources and licence rule

clusterhud is MIT. Code may come from three places only:

1. Written for this project.
2. Moved from **nbtevo-carplay-advanced** (the maintainer's checkout), files listed as "may move" below – they are the maintainer's own work.
3. `hudglyphs.h` there, generated from Mapbox directions icons (ISC): keep its notice, never edit or reformat it; regenerate with `tools/hud_glyphs.py`.

nbtevo-carplay-advanced as a whole is published under PolyForm Noncommercial, and its files carry that SPDX line. The maintainer wrote them and moves them here under MIT. What decides whether a file may move is not that line but whether it holds NBT-AAD material: a "Required Notice: … NBT-AAD" line, or a place in the list below.

**Never copy, port or paraphrase** code from NBT-AAD (Sq00ky/Supra-iDrive6-Android-Auto, PolyForm Noncommercial) or from files that are ports of it. In nbtevo-carplay-advanced those are: `src/kombi.h`, `src/kombitemplate.h`, `src/rgkombi.cpp`, `src/cprestart.h`, the KOMBI part of `src/probe.cpp`, and on branches `src/pip*.h`, `src/pipplayer.*`, `src/pipdecoder.h`, `src/pipscreen.h`, `src/pipapi.h`. They may be run to compare behaviour on the wire; their text is not a source. The SOME/IP back ends are written from the protocol documents named below.

**Exception, decided by the maintainer for package G (0.5.10):** NBT-AAD's car-verified *observed values* (the picture-in-picture resource size and flags, the type-7 maneuver's field layout, the metadata row's bytes and the Screen window's title, format and z-order) may be read as a reference and written into `docs/PIP_MODELS.md` as facts. The code, its structure, names and comments are not read for copying: `src/backend/someip_pip/` is written here from those facts and the firmware.

## May move, by package

| Package | Starts from (nbtevo-carplay-advanced unless said) |
|---|---|
| A client | nothing; `PROTOCOL.md` |
| B core | nothing; `ARCHITECTURE.md`, `PROTOCOL.md` |
| C arbiter | nothing; `ARCHITECTURE.md` "Priority rule". Behaviour reference for the factory rules: `src/hud.h` `navSeen` (:325), `coverStep` (:2267) |
| D MOST back end | `src/hud.h` (DSI client :70-574, `send` :952, `call` :1089, `setText` :1282, `polygon` :1387, detection :2047-2253, worker :2293), `src/hudhandles.h`, `src/probe.cpp` (clear path), `src/rghud.cpp` (runtime stand-ins). Branches `claude/altscreen-showui`, `release-2.0.0`: test channel v2 and `hud_tx`, C05 calls |
| E fitting (`src/render`) and drawing helper (`src/draw`, holds `hudglyphs.h`) | `src/hudshapes.h`, `src/hudglyphs.h`, text helpers of `src/hud.h` (`splitDist` :1632, `romanSyllable` :1180, `textRefused` :1235), colours (`fxColour` :1656, `hudFill` :1083); branch `claude/altscreen-showui`: `src/hudvideo.h` (`hvRle16`, `HvQuant`), `src/h264sw.cpp`, `third_party/openh264` (BSD-2); `tools/hud_c05.py` on branch `claude/f54-c05-16bit` |
| F SOME/IP guidance | cluster firmware (B006 stub, deserialisers, HMI aggregators), own experiments; written up in `docs/RIC_MODELS.md`. `HMIEmu: docs/SOMEIP.md` sections 1–4 and `MINIHU: docs/CLUSTER_SOMEIP_IDS.md` for service ids. Not HMIEmu's external writer or `docs/SOMEIP.md` section 5 |
| G picture-in-picture | cluster firmware (display sink stub, frame metadata reader) and head-unit firmware, own experiments; written up in `docs/PIP_MODELS.md`. Not HMIEmu's `pip_frames.py` / `pip_template.py` or `docs/SOMEIP.md` section 5, which record NBT-AAD's findings |
| H profiles, tables | `FAMILIES.md`; `docs/HUD_COLOURS.md` and `tools/hud_colours.py`; iAP2 maneuver numbers from `src/rghook.c` and `src/hudshapes.h` `shapeOf` (:483); Android Auto maneuver numbers from the public protocol definition (NavigationStatus), not from NBT-AAD |
| I build, tests, tools | `build.sh` and `out/stubs` handling |
| J adapters | `src/rghook.c`, `src/rgview.h`, `src/cpm.cpp` |

## Git

A package commits nothing; the maintainer reviews and commits.
