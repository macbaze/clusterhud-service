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

### Overlays

An area's picture belongs to one owner, but other apps may draw over it: an **overlay** claim (`CHS_CLAIM_OVERLAY`, bitmap only) owns no
area and takes no part in rules 1–9. Its picture goes over the **base**, the owner's picture on the same surface (the area and the areas
it shares a surface with: on the MINI F5x HUD and MINI digital SIDE and MAP are one surface, so the badge as an overlay of MAP also goes over
the junction view in SIDE). The service makes one picture of the two in ARGB (the base, then each overlay with its alpha, clipped to the
base's rectangle) and hands that to the back end as the base's picture; the units cannot layer pictures with transparency themselves.
Rule 10 below says which overlays are shown. `CHS_CLAIM_ALONE`: shown also when the surface has no base. `CHS_CLAIM_NO_OVERLAY` on an
ordinary claim: nothing is drawn over that picture. The plan, costs and back-end details are in `COMPOSITING_PLAN.md`.

How the core does it (`core.c`, `overlay.c`, `compose.c`): combinations of flags are checked as `chs_claim_flags_ok()` in `chs_wire.h`
and areas without bitmaps are refused as for any claim. Each pass runs `ovl_decide()` after `arb_decide()`. `area_draw()` sends the
composite (`comp_make()` into `g_comp`, 640 x 320 words allocated at start) instead of the base's picture while overlays are shown over
it, and the base's own picture otherwise; the area's revision covers the base and every overlay, so a change of either sends one
composite, made from the newest pictures once the back end is free. Video shown as paced bitmaps is a base too: each frame is composed,
and an overlay change is drawn with the last frame. Alone, the core is the area's owner (no session): before the owners of a display
are applied it clears areas whose alone picture ended, and after them it draws the overlays placed against the nominal box, cut to it,
in the smallest box round them and never extended. Events and the answer to `OVERLAY_REQ` are in `PROTOCOL.md`; `chs_area_caps.overlays`
counts the overlays drawn in an area. `CHS_FEAT_OVERLAY` is set when `g_comp` exists; without it every overlay is hidden. One line per
composite at log level 2 gives its size and time in microseconds.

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
- Any change raises `CHS_EV_CAPS_CHANGED` and a new `generation` - of the caps, and of an area's description (`chs_area_info`), which is not part of the caps on the wire: a description that changes while the caps stay (the picture buffer and the arrow box measured seconds after the registry named the terminal, handles learnt from the navigation, the limits of another transmission type) raises it just the same, since the client keeps its copy of a description until then (`core.c` `info_fingerprint`; in a car a client once drew for the guessed 170 x 120 on a 126 x 77 buffer and stayed on texts only).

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

10. **Overlays.** Overlay claims are left out of rules 1–9 and decided after them, per surface (an area and the areas it shares a
    surface with, `shares` taken as symmetric), by `ovl_decide()` in `src/svc/overlay.c`. The first reason that applies hides an overlay:
    the display standalone, switched off or the app switched off (reason "user"); factory output on the display ("factory"); no stored
    picture yet (no reason). If an area of the surface has an owner, that owner is the **base** and the overlay is hidden when the base
    shows no picture (a drawing or guidance, or video that goes into a real sink; video the service decodes is a picture: "not
    picture"), was claimed with `CHS_CLAIM_NO_OVERLAY` ("base refuses"), is an app in `overlay_off_<app>` ("user"), is lifted to a
    higher level than the overlay's own ("urgent"; the same level keeps the overlay, levels as in rules 5 and 6 with `urgent_off_<app>`,
    a near turn does not lift a base), or, with `overlay_near_off`, the base's session has a near turn on that display ("user"). If no
    area of the surface has an owner, the overlay is shown alone only with `CHS_CLAIM_ALONE`, pictures usable in its own area and no
    area of the surface covered by another picture (rule 9); otherwise reason "no base". What is left is stacked per surface, top first:
    level, then `order_<display>_overlay` (listed above unlisted, the first listed on top), then the app's z (`CHS_CLAIM_Z`), then the most
    recent, then the lower session id, then the lower area; the top 3 are drawn and the rest hidden ("too many"). The composite goes to the
    base's area, or, alone, to the area the top overlay claimed. An overlay never takes an area, never pre-empts a base and never changes
    rule 9. Without the composite buffer (see "Overlays") every overlay is hidden with no reason.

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
| `order_<cluster\|hud>_overlay` | app ids separated by spaces | stacking of overlays on that display (rule 10), the first listed on top (not used until overlays are composited) |
| `overlay_off_<app>` | any | nothing is drawn over that app's pictures (rule 10) |
| `overlay_near_off` | any | no overlay over a picture whose app has a near turn (rule 10) |
| `standalone` | any | the service owns nothing |
| `keep` | any | service stays up with no session (also the environment variable `CHS_KEEP`, set by EntryNav2's optional `clusterhud.service`) |
| `family` | a family name | skips detection |
| `log` | `0`–`2` | log level, to `/dev/shmem/clusterhud.log` |
| `most_tx` | `0`–`4` | forces the MOST transmission type (read when the service starts). `1`, `2` and `3` all mean MOST High and go as type 2 (single calls, bitmaps in MOST High segments): on a BMW F33 6WB (issue #89) type 2 took 368 bytes in 42–66 ms and 10 KB in 150–174 ms, about 3.5 times faster than 1 or 3. The service never sends type 1 or 3. Pictures (C05) never go as type 0, whatever the value: with `0` only the other calls go on the control channel and the pictures go as type 2 (see "most-hudterm" below) |
| `batch_tx1` | `1` | test switch, untested in a car: type 4 batches go as our own 0x300 block (OpType 0 Set, length u16, records) in one MOST High (type 2) message, leaving the J5's batching and its timer out; no flush; the unit's 0x300 block of answers counts call by call (nbtevo-carplay-advanced `hud_tx` 1 of the issue #46 branch) |
| `kombi_nav` | `0` | MINI digital (`CHS_QUIRK_KOMBI_NAV`): no E0/0 702 Set `04 00` (the cluster's navigation view) before pictures; on by default, see FAMILIES.md |
| `most_mix` | `0` | on by default; `0` turns it off: while the terminal is on a MOST High type (1–3), only the bitmap segments (C05) go MOST High; the small calls (polygons, texts, frame switches, the bar, size questions) go on the control channel, call by call, as the BMW navigation and Wayglass send them. Not while type 1 is on probation, nor for a family that refuses type 0. `0` sends every call with the MOST High type (2026-12-10: arrows seconds late with `most_tx` 1 while driving; 2026-12-09 parked: type 1 redrew the guidance in 480 ms, type 0 in 1200 ms). While a C05 picture is up (shown, going out, unanswered, or cleared less than 1.5 s ago) every call to that terminal goes with the picture's type, whatever the terminal's (`term_pic_tx`: type 2, or 4 where pictures go in type-4 batches), so the frame and surface calls cannot overtake the picture on another channel; `2` keeps the small calls on type 0 beside the pictures too. A family that refuses type 0 (`CHS_QUIRK_NO_TX0`, MINI digital) gets nothing as type 0 at all: `most_send` moves any type 0 message (the KombiSelection Set, the HUDSelection poll, `most_tx 0`) to the terminal's type, or the pictures' while one is up |
| `bmp_b2b` | `0` | on by default (0.5.2): a bitmap's RemoveAll is not waited for, its C05 goes right after, so a picture costs one answer instead of two (F54 2026-12-11: about 110 ms a picture instead of 200, drawn cleanly); `0` waits for the clear's answer as before |
| `most_trace` | number | developer test: the next N calls and answers of the HUD terminal go to the service log (`most: DEV: ...`); read when the service starts |
| `bmp_layer` | `1` | developer test: a picture smaller than the box goes to the second picture surface (0x14 on the MINI F54 HUD) and is shown next to the first, which stays. Car 2026-12-14: both show at once, the second one over the first; its pixels are all opaque (the F54's 0x83 top bit does nothing, a "transparent" pixel is drawn black), a new whole picture on the first surface removes the second one; 0x81 (32 bit, alpha) is not drawn by that unit at all. Not for apps. |
| `bmp_swap` | `0`, `1` | `1`: every picture goes whole into the hidden surface of the junction-view pair (0x2C / 0x2D on the 6WB), then the frame is shown, the old surface hidden, the two swapped (20E) and the new one shown, with every picture; the frame's own texts are emptied once. This is the sender a fork runs daily on a BMW F33 6WB HUD (issue #89; drawing into the hidden surface and swapping shows no blank, while a clear and a picture in one surface blanked the HUD 0.4–0.5 s there). On by default on the 6WB (`CHS_QUIRK_BMP_SWAP`), where the layers below showed nothing in that car (2.0.0-beta.14); `0` turns it off, `1` turns it on for a profile with a surface pair. No RemoveAll and no layers while it is on |
| `bmp_delta` | `<bytes> [map 0|1] [seconds]` (absent = `4024 1 10`; a `0` size is not taken: the layer cannot be switched off; seconds 0 = no timed base, at most 600) | on where `bmp_swap` is off: 0x81 (32-bit, alpha) pictures of the SIDE area (the junction picture on the 6WB) and of the MAP area (video) go as a layer: the first picture is the base, whole, on the first picture surface; each next one of the same place and size is compared with it after the colour cut and only the changed pixels go, opaque, alpha 0 elsewhere, in the box round them (a pixel the new picture no longer draws goes as opaque black: no light on a HUD, and a layer cannot make a pixel transparent again), as a picture on the second surface (a picture on a surface replaces what was there, so the next layer replaces this one; the layer is shown with SetVisibility once). A layer that would be over `<bytes>` (default 4 * 1006: four MOST High frames), or not smaller than the base, and every picture once `<seconds>` have passed since the last base (default 10), is sent whole as the new base into the first surface without a RemoveAll, and shown with the frame, the first surface and one SwitchVisibility that hides the second surface (no blank in HMIEmu: the base changes and the layer goes in one call). Showing the frame and the base again is what brings the picture back after the HUD was switched off and on, or after a HUD reset that removed the base (issue #89: the car showed nothing when only layers followed one base); a picture equal to the base is an empty 4 x 4 picture on the second surface, which takes the layer away. The second number 0 leaves the map out. Not with a median-cut colour count (Map colours 64 / 128), other areas or 0x83 (MINI). HMIEmu 6WB 2026-12-14: alpha 0 / opaque layers show over the first surface, a sub-rectangle with x / y replaces the whole layer, an empty picture removes it, the first surface is not redrawn; the service's own calls for 6 loop pictures of a turn (256 x 116 would be 9.7 kB each) drew the same pictures as whole ones, pixel for pixel; a junction picture loop of a turn (about 100 ms a picture) 4-5x less, layers of 2-3 kB. The car's CarPlay map recordings (248 x 116): 2-6x less moving, 25-39x nearly still. Not seen in a car |
| `bmp_delta16` | `<bytes>` (absent or `0` = off; `1` = the default size 4 * 1006) | the same idea for 0x83 (16-bit) pictures, only on a profile that marks its second picture surface as usable (the MINI F5x HUD, surface 0x14 over 0x13; not the MINI digital cluster). Off by default until a car has shown it. The new picture is cut to its colour count as a whole (as for a whole send) and compared with the base's coded pixels; the layer is the box round the differing pixels widened to groups of 4 columns (0x83 codes 4 pixels at a time), every pixel in it opaque with its new colour, so unchanged pixels inside the box match the base and a pixel the new picture draws nothing in is black. A layer over `<bytes>` or not smaller than the base goes as a new whole base on the first surface instead, followed by a small picture of the base's own top-left 4 x 4 pixels on the second surface that takes the layer away without changing a pixel; a picture equal to the base is that small picture alone. The layer is one more C05 call and waits for the unit's answer like any picture. A map-like 248 x 116 test picture: 11028 bytes whole, a car-marker move 136 bytes as a layer. Not seen in a car |
| `navi_color_table` | `0`–`3` | bmw-6wb: the coded NaviColorTable (cluster coding 9C8, block 3000 byte 42, mask 0x06; not the table index; an installer app can read and write it): 1 = table 1, 2 = table 2, 3, 0 = table 0. Absent: table 0, reported as guessed. Picks the palettes of both displays and the HUD's effect tone at night (5 on table 2, else 6); FAMILIES.md bmw-6wb |
| `lane_cells` | `1` | bmw-6wb, mini-f5x-hud, off by default, untried with this service: the GUIDANCE area grows by a lane band (`chs_area_info.lane_rows` rows at its bottom) whose polygons go into the unit's own lane cells (6WB 0x23 / 0x24, MINI 9 / 10), drawn into the hidden one, shown, the other hidden; the arrow keeps the picture. FAMILIES.md, the Lane cells rows |
| `mini_bar` | `1` | mini-f5x-hud, off by default, untried with this service: the distance bar on 0x16 (the set-up's bar if learnt) with PotentiometerSetRange 0..500 before it and values on 0..500. Our F54 test (no range call) saw the bar taken and nothing shown |
| `bmp_noclear` | `1` | tester option "No clear before a picture": once a slot has shown a C05, the next one goes without the RemoveAll before it (a C05 replaces the slot's whole picture: HMIEmu 2026-12-11 on MINI digital, 6WA and 6WB); the first picture of a slot still gets its clear. Untested in a car |
| `call_wait` | ms, 1-1000 | tester option "Wait time": a single call (control channel or MOST High) waits for its answer at most this long, then the next goes, answered or not (default: the profile's pace, 100 ms on every family since 0.5.11; 300 ms before where a profile gave none). Below the 50 ms tick the waits run inside the tick, up to 40 ms a tick. The busy-answer resend is off then (a late answer may be the previous call's) |
| `bmp_seg` | `16`–`57344` | C05 bytes a call on MOST High (default 2002; the F54 takes one call of 20 KB whole) |
| `bmp_seg_max` | `64`–`57344` | no C05 segment longer than this, on any transmission type (default: none, the rule above: 2002 on MOST High or the profile's MOST High figure such as the 6WB's 57344, 390 in a type 4 batch; a larger value changes nothing). For emulators whose MOST bridge drops long messages: IDEmu's master mode loses messages of 497 bytes and more (channel 25), use 400 there. Not needed in a car |
| `bmp_colours` | `2`–`255`, `1` | a tester's override: every bitmap median-cut to that many colours before coding whatever the client asks, reported in `chs_bitmap_info.colours`; `1` = no cut. Default (no file): each picture cut as its `chs_bitmap.colours` asks, 0 = as given (since 0.5.9; up to 0.5.8 the profile's 8 on the MINI units) |
| `bmp_bits` | `R G B`, each `1`–`8` | the bits a 32-bit (C05 format 0x81, 6WB) picture keeps of each channel when no colour count cuts it, each level widened back to full scale; `8 8 8` = every colour. Default (no file): the profile's `rgb_bits` (6WB `4 4 4`, 4096 colours, since 0.5.11; every colour before). A count (client or `bmp_colours`) median-cuts 0x81 pictures as 0x83 ones since 0.5.11 |
| `bmp_smooth` | `0` or `1` | a 32-bit (0x81) picture with a fixed cut is smoothed first (Lee's sigma filter, two passes) and its stray pixels joined after (render/c05.c): flat areas become longer runs, edges and text stay. Default (no file): the profile's `smooth` (off on every family since 0.5.21). Not with a colour count, nor without a cut (`bmp_bits 8 8 8`) |
| `hud_box` | `mini`, `6wa`, `<x> <y> <size>`, `<x0> <y0> <x1> <y1>` | 1.5.x's switch, same forms: where the app's arrow goes on the terminal drawn on (82/00, or 82/02 when it is the only one), over the profile's box and over a size answer. `mini` = (35,15)-(85,65) in a 120x72 buffer, `6wa` = (70,20)-(170,120) in 170x120; the other forms keep the buffer, grown to hold the box. For a cluster that answers no size or a wrong one (F25 X3 issue #9: 0 x 0, `mini` verified there) |
| `hud_box_2` | `full`, `<x0> <y0> <x1> <y1>` | the 82/02 terminal next to 82/00 (the 6WB's HUD copies, 1.3.9): its box (each side more than 8), or `full` = the 82/00 terminal's box unchanged |
| `hud_sel_poll` | any | asks HUDSelection (C01) every 2 s; over DSI the service never sees the status the cluster sends the HMI |
| `ric_ports` | ports separated by spaces | the SOME/IP guidance port candidates, tried in turn until a connection stands (default `30502 32502`: G20, F44); the port is the cluster's |

There are no switches for looks (fill, blink, colours): those belong to each app's own settings. The MOST back end's own keys are about the unit only: `hud_hide`, `hud_text_handles`, `hud_text_enc`, `hud_comma`, `hud_points`, `hud_box`, `hud_box_2`, and the bitmap and polling keys above. All MOST keys are read when the service starts.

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

- **Transmission type 4 is the default** on every MOST profile (calls batched in function 0x300 over MOST High). When a batch is refused or unanswered the terminal tries type 2 (one MOST High message a call; the F54 refused type 4 and drew with MOST High, 2026-12-09); when a type 2 call is refused or unanswered for 3 s, type 0 on the control channel, ack-paced – decided once per terminal and kept with the handle map. Exceptions are profile data (6WB, MINI digital: bitmaps do not ride in a batch and go as type 2). Limits reported to apps follow the type in use.
- **A picture (C05) never goes as type 0**, the control channel, in any case: not with `most_tx 0`, not after a fallback to type 0, not with a kept type 0, not as a small picture, not from a tester's raw call. It goes as type 2 in MOST High segments, or as a record of a type 4 batch where the terminal is on type 4 and the family takes C05 in a batch (the MINI F5x HUD; switch `bmp_tx 4`). The rule is in one place, `term.c` `term_c05_tx()`, applied by `most_send()`, the one function through which the back end's messages reach the link, whatever type a caller asked for. On a terminal on type 0 the first picture on type 2 is on probation: answered, pictures go as type 2 from then on; refused or unanswered for 3 s (or type 2 failed already in the fallback above) no picture goes on that terminal until the service starts again: nothing is sent (a C05 that reaches `most_send()` then is refused there and logged), `chs_bitmap_probe` says unsupported, the bitmap kind leaves `available` in caps and area info, a new picture is answered `CHS_E_UNSUPPORTED` (logged), and the core is told (probe and caps changed). The other calls (polygons, texts, visibility, ImageGetSize) keep type 0. MINI digital takes no type 0 at all: there the terminal is unavailable and tried again.
- **Type 4 over the head unit's DSI link** (from nbtevo-carplay-advanced's branch fix-issue46-straight-first-point): a batch's calls go as separate type 4 messages 1 ms apart, which the MOST processor (J5) packs into 0x300 blocks, and right after them the **packetizer flush** (`CHBFunctionBase::sendPacketizerFlush`: the last call's function, type 4, TXControl 0x100, OpType 0xC, no data) so the J5 sends them now instead of at its own timer. The batch is not waited for as a whole; on probation type 4 is decided by the picture calls' answers as they come: one taken decides it, 3 refused as not available (0x41) or 8 s without an answer (none taken) fail it. Without the flush and with batches waiting for every answer (up to 3 s each), a tester's MINI digital showed one picture in 10–20 s (`most_tx` 4) or fell back to type 1 and drew nothing. The UDP link to HMIEmu sends real 0x300 batches and keeps waiting for their answers.
- **Picture pacing and the clear** (0.5.14, MINI F54 HUD, car 2026-12-14): the unit answers a 50 KB picture (C05) in about 340 ms. A second picture sent before that answer, again and again (six a second), made it stop for about 18 s, so the next picture is not taken (`chs_bitmap` answers busy) until the answer to the last C05 call has come in, at most 1.5 s (`bmp_out`; a call dropped from the queue is not waited for). The owner is told with `CHS_EV_BITMAP_FREE` when a picture's answer is in and the back end has nothing waiting. No SetText (0x210) goes out while a picture is up or going out: the texts would queue between its pictures. The unit also keeps answering (and drawing) the pictures it has been sent for about 2 s after the app stops, over an early clear; so a clear (`RemoveAll`, `SetVisibility 0`) waits until every sent picture has been answered, and goes once more 0.7 s later when no new picture came meanwhile.
- Factory detection: another client's picture calls (four within 3 s → yield 5 s), cover logic for warnings, HUDSelection bit 0x4000.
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
