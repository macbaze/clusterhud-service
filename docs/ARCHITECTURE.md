# Architecture

clusterhud lets any app on a BMW/MINI/Toyota NBT Evo head unit show content in the instrument cluster and the head-up display, on every family, through one writer that decides who is shown where.

Contract files (changed only by the maintainer, never by a package): this file, `PROTOCOL.md`, `FAMILIES.md`, `BUILD_RULES.md`, `SOURCES.md`, `include/clusterhud.h`, `src/proto/chs_wire.h`, `src/backend/backend.h`, `src/svc/arbiter.h`.

## Why one writer

- A cluster accepts one MOST HUDTerminal client, one SOME/IP guidance session and one picture-in-picture producer at a time. Two apps writing produce flicker, stale arrows and, on some units, a frozen display.
- BMW's own navigation and warnings must always win, and the area must be rebuilt when they leave. Only a process that sees all output can do that.
- The apps cannot share C++ code: NBT-AAD's daemon uses the Dinkumware runtime, HMI plugins use GNU libstdc++ 4.4.2, mm-ipod preloads use no runtime at all.

## Parts

```
 app (any process)                      service process (one per head unit)
 ┌──────────────────┐   UDP 127.0.0.1   ┌───────────────────────────────────────┐
 │ libclusterhud.so │ ───────────────►  │ ipc ─ sessions ─ arbiter ─ prefs      │
 │  (plain C)       │ ◄───────────────  │        │                              │
 └──────────────────┘   /dev/shmem      │   fit (limits, text coding, RLE, H.264)│
drawings, bitmaps, video ─────────────► │        │                              │
                                        │   back ends: most-hudterm             │
 /dev/shmem/clusterhud-state ◄───────── │              someip-ric  someip-pip   │
   (readable by anyone)                 └───────────────────────────────────────┘
```

| Part | Directory | Notes |
|---|---|---|
| Client library `libclusterhud.so`, also `clusterhud_client.c` to compile in | `src/client` | C99, no threads, no blocking, no heap after `chs_open` |
| Wire structs | `src/proto` | shared by client and service |
| Service core | `src/svc` | `ipc.c`, `sessions.c`, `arbiter.c`, `prefs.c`, `state.c`, `core.c`, `main_host.c`, `main_preload.c` |
| Fitting | `src/render` | makes an app's drawing or picture acceptable to the unit (clip, point limits, text coding, compression); invents no picture |
| Drawing helper `libclusterhud-draw.a` | `src/draw`, `include/clusterhud_draw.h` | optional, linked into the **app**: standard arrows, lanes and gauges as a `chs_drawing` |
| Back ends | `src/backend/<name>` | one per transport, interface in `backend.h` |
| Profiles | `src/profile` | data per family, from `FAMILIES.md` |
| Maneuver tables | `src/maneuver` | iAP2 and Android Auto types → neutral maneuver |

The service is `libclusterhud-svc.so`, run on the unit as `LD_PRELOAD=libclusterhud-svc.so /bin/cat` (its constructor runs the service and never returns, `main_preload.c`), the pattern already used for helpers on these units; the same on EntryNav2 (Linux), where the client starts it with a double fork instead of `spawnle` (docs/ENTRYNAV2.md). On a computer it is the plain executable `clusterhud-svc`.

## Starting and stopping

- `chs_open()` sends HELLO to 127.0.0.1:42890. If nothing answers within 300 ms of later `chs_poll()` calls, the library spawns the service once from `$CLUSTERHUD_HOME` (default `/var/opt/hmi/data/rw/clusterhud`) and keeps sending HELLO. It never waits.
- The UDP port is the lock: a second service fails to bind and exits.
- The service exits when it has had no session for 60 s, after clearing what it drew. Switch `keep` makes it stay.
- If the service dies with content on screen, the marker left by `leave_marker()` lets `tools/chs_clear` (run by a watcher process the service starts at launch) clear the displays.
- Switch `standalone`: the service stays up for capability questions but owns nothing; apps that still carry their own writer may then use it.

## Content model

**The service receives drawings; it does not draw.** How an arrow, a gauge or an effect looks is the app's decision and the app's code. The service owns the bus, the limits of each unit, and the question of who is shown.

Two kinds of unit exist, and an app sends what the unit takes:

| Kind | App sends | MOST clusters/HUDs | SOME/IP clusters |
|---|---|---|---|
| Drawing | `struct chs_drawing`: polygons in the area's units, text lines by role, bar value | sent as HUDTerminal calls after fitting (clip, point limits, tone → colour, text coding, pacing) | not taken |
| Guidance data | `struct chs_guidance` | never drawn; used only to rank apps (near turn) | the unit draws its own arrow from the maneuver, lane, distance and road models |
| Bitmap | ARGB8888 picture | quantised and RLE-compressed to C05 | one frame into the picture-in-picture sink |
| Video | H.264 units or raw frames | decoded, shown as paced bitmaps (about one picture per 1–2 s) | picture-in-picture sink at the size it asks for |

An app that serves both kinds of car sends guidance data always and a drawing where `chs_area_caps.installed` has `CHS_KIND_DRAWING`. Apps without a renderer link the drawing helper, which turns a `chs_guidance` or a list of gauges into a `chs_drawing` on the app's side.

What "fitting" may do, and nothing more: move the drawing into the unit's coordinates; cut a polygon with too many points for the transmission type in use into several that cover the same pixels; split concave polygons for units that take only convex ones; rotate a polygon's first point off a straight edge (the MINI digital cluster stops on that); map a tone to the unit's day or night colour; encode text and fall back to another coding the unit accepts; pace the calls. Anything it cannot do without changing the picture is refused with the limit, never altered.

Effects are the app's: for a fill or a blink it sends the next drawing. `chs_area_info.refresh_ms` says how long one drawing takes on this unit, so the app knows what rate is worth it.

Degrading is always visible to the app: `chs_bitmap_info.video` says 1 (real sink) or 2 (paced bitmaps), `chs_area_caps.installed` lacks the kinds that cannot be shown at all.

## Displays and areas

Two displays (`CLUSTER`, `HUD`), three areas each:

- `GUIDANCE` – arrow, street, distance, lanes.
- `SIDE` – widgets, idle text, small pictures.
- `MAP` – large bitmap or video.

Areas are logical. Which surface carries each, and which areas cannot be up together, is profile data (`shares`, `extended_covers`). Examples: on the MINI F5x HUD `SIDE` and `MAP` are the same junction-view surface, and a bitmap in the extended box (x = -158) covers `GUIDANCE`; on G30 High guidance shows in the cluster or the HUD, never both.

## Capabilities

Three levels, per display and per area × kind (`struct chs_caps`):

| Level | Meaning | How a back end finds it |
|---|---|---|
| `installed` | the unit is fitted | MOST registry has HUDTerminal 82/00 or 82/02; SOME/IP 0xB006 / 0xB009 reachable; HUD type |
| `allowed` | coding and settings permit it | HUD coding, HUD-navigation coding bit, HUDSelection Navi flag, the iDrive "HUD navigation" setting, picture-in-picture layout, switches `off_*` |
| `available` | can be drawn this moment | HUD status "display on", terminal set up and handles learnt, not held by BMW's own output |

- `source` says whether the family was `measured` (the unit answered a probe), taken from a `profile`, or `guessed`.
- `chs_bitmap_probe()` returns the nominal box, the allowed origin range including negative origins, the largest visible (extended) box, what each covers, formats, byte limits and the time one picture takes. Profile figures come at once; where the unit can be asked (ImageGetSize C04, both request forms) a measured answer follows and replaces them.
- Unknown family: the generic profile for the transport, live probes filled in, everything else marked guessed.
- Any change raises `CHS_EV_CAPS_CHANGED` and a new `generation`.

`/dev/shmem/clusterhud-state` holds `struct chs_caps` (with owners filled) so a menu or a shell script can read it without a session.

## Priority rule

Decided by `arb_decide()` (`src/svc/arbiter.h`) for every display and area, from all live claims. In this order:

1. **Standalone / off.** With `standalone`, nobody owns anything. A display switched off (`off_cluster`, `off_hud`) or an app switched off (`off_<app>`) is skipped.
2. **Factory (level 0).** While the back end reports BMW's own output on a display, no app owns any area of it. The core sends nothing to that display – no draws, no clears, nothing queued – and on release calls `forget()` and redraws every area.
3. **Usable.** A claim counts only for kinds that are available now and for which it has fresh content (not stale, not `CHS_NAV_INACTIVE`). Guidance is fresh for 10 s after its last call (`CHS_GUIDANCE_FRESH_MS` in `chs_wire.h`); a widget for its own `stale_ms`; a bitmap until replaced or released; video for 2 s after its last unit.
4. **Either-or displays.** Where guidance shows on one display or the other, guidance claims count only on the display the car points at (`navi_here`).
5. **Critical.** A claim with urgency `CRITICAL` wins its area and every area it shares a surface with.
6. **High.** A claim with urgency `HIGH` wins its area. Guidance whose maneuver is inside the family's near distance counts as `HIGH` in `GUIDANCE` and may take `SIDE` when both cannot be up together.
7. **User order.** `order_<display>_<area>` lists app ids, most important first. Listed apps beat unlisted ones.
8. **Most recent.** Among equals, the claim whose content most recently became fresh wins (a phone that just started a route beats one that has been idle).
9. **Covering.** An owner showing an extended bitmap takes the areas it covers; their own owners are pre-empted with reason "covered" unless they rank higher by rules 5–7, in which case the bitmap falls back to the nominal box.

Urgency limits (applied by the core before the arbiter sees them): at most 15 s per lift, then a cool-down of equal length; `urgent_off_<app>` removes it; never above level 0.

### Switches

Files in `$CLUSTERHUD_HOME/prefs/`, one per key; content is the value, an absent file is "not set". Read through `chs_pref_get/set`.

| Key | Value | Effect |
|---|---|---|
| `order_<cluster\|hud>_<guidance\|side\|map>` | app ids separated by spaces | user order for that area |
| `off_<app>` | any | that app is never shown |
| `off_cluster`, `off_hud` | any | the display is left to BMW |
| `urgent_off_<app>` | any | the app's urgency is ignored (its near turn still counts) |
| `near_off_<app>` | any | the app's near turn no longer counts as `HIGH` (rule 6); with it an extended bitmap can cover that app's guidance |
| `standalone` | any | the service owns nothing |
| `keep` | any | service stays up with no session (also the environment variable `CHS_KEEP`, set by EntryNav2's optional `clusterhud.service`) |
| `family` | a family name | skips detection |
| `log` | `0`–`2` | log level, to `/dev/shmem/clusterhud.log` |
| `most_tx` | `0`–`4` | forces the MOST transmission type (read when the service starts); `2` and `3` are the head unit's other MOST High types, sent like `1` (single calls, bitmaps in MOST High segments) but with their own number: for car tests, untried |
| `batch_tx1` | `1` | test switch, untested in a car: type 4 batches go as our own 0x300 block (OpType 0 Set, length u16, records) in one type 1 message, leaving the J5's batching and its timer out; no flush; the unit's 0x300 block of answers counts call by call (nbtevo-carplay-advanced `hud_tx` 1 of the issue #46 branch) |
| `kombi_nav` | `0` | MINI digital (`CHS_QUIRK_KOMBI_NAV`): no E0/0 702 Set `04 00` (the cluster's navigation view) before pictures; on by default, see FAMILIES.md |
| `most_mix` | `0` | on by default; `0` turns it off: while the terminal is on a MOST High type (1–3), only the bitmap segments (C05) go MOST High; the small calls (polygons, texts, frame switches, the bar, size questions) go on the control channel, call by call, as the BMW navigation and Wayglass send them. Not while type 1 is on probation, nor for a family that refuses type 0. `0` sends every call with the MOST High type (2026-12-10: arrows seconds late with `most_tx` 1 while driving; 2026-12-09 parked: type 1 redrew the guidance in 480 ms, type 0 in 1200 ms) |
| `bmp_b2b` | `0` | on by default (0.5.2): a bitmap's RemoveAll is not waited for, its C05 goes right after, so a picture costs one answer instead of two (F54 2026-12-11: about 110 ms a picture instead of 200, drawn cleanly); `0` waits for the clear's answer as before |
| `bmp_noclear` | `1` | tester option "No clear before a picture": once a slot has shown a C05, the next one goes without the RemoveAll before it (a C05 replaces the slot's whole picture: HMIEmu 2026-12-11 on MINI digital, 6WA and 6WB); the first picture of a slot still gets its clear. Untested in a car |
| `call_wait` | ms, 1-1000 | tester option "Wait time": a single call (control channel or MOST High) waits for its answer at most this long, then the next goes, answered or not (default: the profile's pace, 100 ms on every family since 0.5.11; 300 ms before where a profile gave none). Below the 50 ms tick the waits run inside the tick, up to 40 ms a tick. The busy-answer resend is off then (a late answer may be the previous call's) |
| `bmp_seg` | `16`–`57344` | C05 bytes a call on type 1 (default 2002; the F54 takes one call of 20 KB whole) |
| `bmp_seg_max` | `64`–`57344` | no C05 segment longer than this, on any transmission type (default: none, the rule above and the profile's figure, e.g. 438 on the MINI F5x HUD's control channel; a larger value changes nothing). For emulators whose MOST bridge drops long messages: IDEmu's master mode loses messages of 497 bytes and more (channel 25), use 400 there. Not needed in a car |
| `bmp_colours` | `2`–`255`, `1` | a tester's override: every bitmap median-cut to that many colours before coding whatever the client asks, reported in `chs_bitmap_info.colours`; `1` = no cut. Default (no file): each picture cut as its `chs_bitmap.colours` asks, 0 = as given (since 0.5.9; up to 0.5.8 the profile's 8 on the MINI units) |
| `bmp_bits` | `R G B`, each `1`–`8` | the bits a 32-bit (C05 format 0x81, 6WB) picture keeps of each channel when no colour count cuts it, each level widened back to full scale; `8 8 8` = every colour. Default (no file): the profile's `rgb_bits` (6WB `4 4 4`, 4096 colours, since 0.5.11; every colour before). A count (client or `bmp_colours`) median-cuts 0x81 pictures as 0x83 ones since 0.5.11 |
| `bmp_smooth` | `0` or `1` | a 32-bit (0x81) picture with a fixed cut is smoothed first (Lee's sigma filter, two passes) and its stray pixels joined after (render/c05.c): flat areas become longer runs, edges and text stay. Default (no file): the profile's `smooth` (6WB on, since 0.5.12). Not with a colour count, nor without a cut (`bmp_bits 8 8 8`) |
| `hud_sel_poll` | any | asks HUDSelection (C01) every 2 s; over DSI the service never sees the status the cluster sends the HMI |
| `ric_ports` | ports separated by spaces | the SOME/IP guidance port candidates, tried in turn until a connection stands (default `30502 32502`: G20, F44); the port is the cluster's |

There are no switches for looks (fill, blink, colours): those belong to each app's own settings. The MOST back end's own keys are about the unit only: `hud_hide`, `hud_text_handles`, `hud_text_enc`, `hud_comma`, `hud_points`, and the bitmap and polling keys above. All MOST keys are read when the service starts.

## Service core loop

One thread. Every 50 ms or on a datagram:

1. Read datagrams; update sessions, latest state per session (guidance, 8 widgets, bitmap and video per area); hand `SEEN` records to the back ends' `seen()`.
2. Expire leases (3 s) and stale widgets; apply urgency limits.
3. Ask each back end for capabilities and the factory flag when it reported a change.
4. Run `arb_decide()`. For each area whose owner or content changed: `clear()` if it lost its owner, else the matching `show_*()`; send `OWNED` / `PREEMPTED` / `RESUMED` / `FACTORY` events.
5. `tick()` every back end; rewrite the state file if anything changed.

A display may be served by two back ends at once (MOST guidance and SOME/IP picture-in-picture do not exist together today, but SOME/IP guidance and picture-in-picture do): the core routes by area and kind using each back end's `caps()`.

## Back ends

### most-hudterm

MOST FBlock 0x82 HUDTerminal through the head unit's DSI library (NBT Evo, `link_dsi.c`) or its vMOST client library (EntryNav2, `link_vmost.c`). Handles are learnt from BMW's navigation set-up answers and kept on disk; the family is detected from the registry, picture sizes and the handles seen.

- **Transmission type 4 is the default** on every MOST profile (calls batched in function 0x300 over MOST High). When a batch is refused or unanswered the terminal tries type 1 (one MOST High message a call; the F54 refused type 4 and drew with type 1, 2026-12-09); when a type 1 call is refused or unanswered for 3 s, type 0 on the control channel, ack-paced – decided once per terminal and kept with the handle map. Exceptions are profile data (6WB: bitmaps cannot ride in a batch and go as type 1). Limits reported to apps follow the type in use.
- **Type 4 over the head unit's DSI link** (from nbtevo-carplay-advanced's branch fix-issue46-straight-first-point): a batch's calls go as separate type 4 messages 1 ms apart, which the MOST processor (J5) packs into 0x300 blocks, and right after them the **packetizer flush** (`CHBFunctionBase::sendPacketizerFlush`: the last call's function, type 4, TXControl 0x100, OpType 0xC, no data) so the J5 sends them now instead of at its own timer. The batch is not waited for as a whole; on probation type 4 is decided by the picture calls' answers as they come: one taken decides it, 3 refused as not available (0x41) or 8 s without an answer (none taken) fail it. Without the flush and with batches waiting for every answer (up to 3 s each), a tester's MINI digital showed one picture in 10–20 s (`most_tx` 4) or fell back to type 1 and drew nothing. The UDP link to HMIEmu sends real 0x300 batches and keeps waiting for their answers.
  Only calls that change what the terminal shows count (`term.c` `changes_hud()`, the list of nbtevo PR #37 by FreZZZeR), and only
  to the terminal the service draws on: another client's ImageGetSize is no drawing (on 0x1f it made a 6WA look like a 6WB). A call
  that failed at the link is taken out of the echo history (`unnote()`), so the same call of BMW's right after is not taken for ours.
- Picture-buffer size (`detect.c` `measure_*`, 0.5.9): a series of up to 5 ImageGetSize asks. The first holds drawing for up to
  2 s; when unanswered, the box stays the profile's for now and the next asks go 1, 2, 5 and 10 s later without holding anything.
  A usable late answer is taken until the buffer changes (other handles, the terminal at another device: a new series).
- Factory detection: another client's picture calls (four within 3 s → yield 5 s), cover logic for warnings, HUDSelection bit 0x4000, and the flag file `clusterhud-ric-factory` (BMW's navigation guides; written on EntryNav2 by the service's own D-Bus watch, `src/svc/navwatch.c`).
- Over DSI the service's own client sees none of those signs (it gets only what is addressed to it; MINI F54, 2026-12-09). The HMI plugin, whose client sees all HUD traffic, forwards them as `SEEN` datagrams (`PROTOCOL.md`, "Factory signs"); the back end takes them through the same path as its own link's messages (`term.c` `observe()`), answers to its own calls excepted, until its own link delivers another client's call itself. What the HMI sees of another client is the cluster's answers to it (never the calls, in every car log), so a forwarded ResultAck of a drawing function to another device counts as that client's call.

### someip-ric

SOME/IP service 0xB006 (TCP 160.48.199.96:30502). Sends the maneuver, lane, distance and road models into the factory guidance session. Written for this project from our own protocol notes and captures. Factory detection: route start/stop of BMW's navigation.

### someip-pip

SOME/IP 0xB009 display sink plus the video resource in the guidance session; frames go to the second display with the 84-byte header row - on the head unit through a QNX Screen window of the service's own on that display, shown only while a picture plays (`docs/PIP_MODELS.md` section 6, not tried in a car). Used for `MAP` on G-series, Supra and Rolls-Royce.

### null

Accepts everything, draws nothing, records every call to a text log. Its family, sizes and factory flag are set by environment variables so host tests can play any car.

## What stays in the apps

The phone protocol (iAP2 route guidance, Android Auto navigation channel, AirPlay stream 111), the app's own menu, and its installer. Also every decision about looks: the app's renderer (or the drawing helper linked into it) and its settings for effects and colours. An app's adapter fills `struct chs_guidance`, and sends its own drawing or picture sized from `chs_area_info` / `chs_bitmap_probe`; the service tells it the box and limits, so it needs no table of cars.

## Installing the service (rule for every app's installer)

The service is not installed on its own. Every app that uses clusterhud ships it and its installer puts it in, so the first app installed brings the service and later apps share it.

- **Hard dependency:** an app that can use clusterhud installs it in every install mode, whether or not that mode sends anything through it yet; its package is incomplete without the service files and its installer refuses to run without them.
- **What is shipped:** `libclusterhud-svc.so` and `clusterhud.version` (one line, `major.minor.patch`, from `VERSION` in this repository; `build.sh` writes both into `plugin/`). An app copies the two files into its own package prebuilt.
- **Where:** `$CLUSTERHUD_HOME` (default `/var/opt/hmi/data/rw/clusterhud`), on the node where the app's client runs: `libclusterhud-svc.so`, `version`, `prefs/`, `users/`.
- **Install:** create the home and `prefs/`; write the empty file `users/<app_id>`; copy the service only when none is there or the installed `version` is lower than the shipped one (compare the three numbers; an unreadable version counts as lower). Never put an older one over a newer one. Existing `prefs/` are never touched.
- **After replacing:** a running service is the old one. The installer stops it: the service writes its process id as decimal text to `/dev/shmem/clusterhud-pid` at start and removes the file when it ends; the installer sends that process SIGTERM after checking it is a `/bin/cat` (the service's host process), and the service then clears what it has on screen and exits; clients see `CHS_EV_RESTARTED` when the next call starts the new one. With no way to stop it, a reboot does the same and the installer says so.
- **Uninstall:** remove `users/<app_id>`. Only when `users/` is then empty: stop the service and remove the home with its prefs. Otherwise leave everything.
- **Status:** an installer's status output shows the installed version and the apps in `users/`.
- The service file is the same for every app and every family; nothing in it is app-specific.
