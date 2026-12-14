# Picture-in-picture (SOME/IP B006 + B009 + video link) - messages, fields, conditions

How a picture or video gets into the map area of the G-series High clusters (g30-high, supra-mid; rr-bo has no
map area): the video resource and model in the guidance service B006, the display sink service B009, the frame
with its header row on the video link, and what the cluster needs before it shows anything. Written for clusterhud
(package G) from the cluster firmware, the head unit's firmware and experiments on the emulated cluster only (see
section 10). Implemented in `src/backend/someip_pip/` (chs_backend_pip) and checked by `tests/pip/run.sh`.

Source tags:

- **[FW-High x]**: cluster firmware G30 High, HMI image `~/.hmiemu/g30-high/boot/49800000.bin`, Thumb-2; `x` is a
  file offset into that image (the image is placed at 0, strings are reached by pc-relative ADR).
- **[FW-Mid x]**: cluster firmware G30 Mid `MINIHU: cache/cluster/g30mid/appvas.bin`, virtual address =
  file offset + 0x10000 (as in docs/RIC_MODELS.md).
- **[HU file]**: head-unit firmware of the IDEmu environment `MINIHU: environments/mini-f54/system_files/os/fs/sda0/repository/istep`
  (NBT Evo; same platform as the G-series head units): `NavNBTEvoController` = `opt/nav/eceusa/bin/NavNBTEvoController`.
- **[EXP rN]**: experiment on HMIEmu family `g30-high`, private work dir, own SOME/IP client and own frames
  (section 8); **[EXP pN]**: the same with clusterhud's own back ends (`tools/pip_send`).
- **[PORTS]**: HMIEmu `docs/PORTS.md` / `docs/INTERFACE.md`, the emulator's generic video-port description.
- **(inferred)**: read from code, not seen; **(unconfirmed)**: a guess, marked where used.

## 1. The three paths

| Path | What | Where |
|---|---|---|
| B006 guidance (TCP 30502) | resource 0x02000000 (the 800x480 backing), a detailed maneuver (model type 7) carrying its id | the one guidance session of someip-ric (handle 0xC8), `ric_session.h` |
| B009 DisplaySink (TCP 30503, instance 1, v1.0) | event 8001 "the sink is on this display, this size"; method 0001 "switch done" | own TCP connection + SOME/IP-SD subscription |
| video link | 800x480 BGRA frames, header in row 0, picture from row 1 | head unit's second video output; emulator: UDP video port |

## 2. B009 DisplaySink

| Item | Layout / value | Source |
|---|---|---|
| service | B009, instance 1, major 1 minor 0, TCP 30503 (offered by SD) | [EXP r1] SD offer `b009.0001 v1.0`; [HU file] `services.conf`: `DisplaySink:BMW.Kombi = 45065:1` (45065 = 0xB009) |
| subscription | SubscribeEventgroup B009/1 v1, eventgroup **0x0001**, IPv4 endpoint option with our TCP end (proto 6) | [EXP r1] eventgroup 1 acknowledged (TTL 3), eventgroups 2, 3, 0x8001 refused (TTL 0) |
| first subscribe | refused when sent right after the TCP connect; accepted on a retry | [EXP r2] (so the back end repeats it every 2 s) |
| event **8001** RequestSinkSwitch | `f64 aspect ratio` `u16 width` `u16 height` `u8 selection` (13 bytes) | [EXP r1] `3ff0000000000000 0115 00a0 00`; [FW-High 0x3409c4] sendNewDisplaySink with literals 0x0139026c (620, 313) and 0x00a00115 (277, 160), double 1.0; event sender [FW-High 0x14f52e] |
| selection | **0 = HUD (277 x 160), 1 = cluster (620 x 313)** on g30-high | [FW-High 0x3409c4]; [EXP r1] 0 while the HUD guides; [EXP r4] 1 with `HMIEMU_DEV_NAVI_BOTH=1` |
| when it comes | when the cluster changes the sink, and on a subscription (subscriptionOccured resends the current request) | [FW-High 0x340696]; [EXP r2] repeated after re-subscribing; [EXP p1, p2] one event for 100 renewals of a standing subscription |
| method **0001** SinkSwitchCompleted | `u8 selection` `u8 status`; sent as request-no-return (type 0x01) | [FW-Mid 0x258598] stub: reads u8, u8, calls implementation vtable +0x44; other methods -> error 0x03; [EXP r2] |
| what the cluster checks | selection == the one it requested, status == 0; then current sink = selection and signal 0x354 = selection + 1 | [FW-High 0x340610] sinkSwitchComplete |
| head unit's side | NavNBTEvoController logs "SinkSwitchNotification, displayAspectRatio, desplaySelection, resolution" and "send SinkSwitchCompletedCall" | [HU file] NavNBTEvoController strings |

The aspect ratio (always 1.0 seen) is not used.

## 3. B006: resource and detailed maneuver

All in the guidance session of docs/RIC_MODELS.md (same framing: `u32 handle | u32 id | u8 type | u32 member length |
u32 choice | member`). The values of the current form (check, 800 x 480 resource, type-7 maneuver) are the ones a
car capture of another project's sender shows (reference only, section 11); the messages are written here from the
cluster firmware's layouts and the factory route graph's shape. The earlier form (resource in the sink's size,
HighBranch element 0x03000000 named by the description) showed a picture on the emulated cluster [EXP r3, r4, p1-p5]
but is not what a real G30 was seen to take; it is gone from the code.

| Message | Payload after the union header | Source |
|---|---|---|
| 0002 ric_checkResource, id **0x02000000** type **0x02** (9 bytes, no member) | sent first | method 2 of the resource service; the answer is 00 [EXP f1] |
| 0003 ric_setResource, id **0x02000000** type **0x02**, choice **3** PictureInPictureElement | `u32 id 0x02000000` `u8 type 0x02` `u16 width 800` `u16 height 480` `u8 colorDepth 0` `u8 packagingType 1` (11 bytes) | [FW-Mid 0x26866d] deserialiser (AbstractImageStruct = ResourceStruct u32 + u8, RicDimensionStruct u16 w, u16 h; then u8, u8), vtable 0x727858; field names from [HU file] NavNBTEvoController "setPIPElementForICHUD ... resourceID colorDepth packagingType dimension"; the values 800 x 480, 0, 1 from the reference capture |
| size | the video link's size, **not** the sink's: the picture is laid inside the 800 x 480 frame (section 4) | reference capture; the sink's own size only gives the picture's box |
| 000B ric_setGuidingData, id **0x07000000** type **0x07**, choice **6** (detailed maneuver) | member 54 bytes: `u32 id 0x07000000` `u8 type 0x07` `u8 1` 12 zero bytes `u32 resource` (0xFFFFFFFF = none) 28 zero bytes `u32 0xFFFFFFFF` | the same model, type 7, is in the factory route graph (`ric_create` answer lists type 7); the byte layout (resource at message offset 35, last word at offset 67) from the reference capture; the meaning of the zero fields is not known |
| attach | resource = **0x02000000**; detach = 0xFFFFFFFF in the same message | reference capture |
| 000A ManeuverDescription | as in RIC_MODELS.md; its guiding element field names **0x07000000** while the picture plays, 0xFFFFFFFF otherwise | [EXP f1, f2]: with the field left 0xFFFFFFFF the emulated cluster accepted everything and showed no picture (f1); naming the model shows it (f2). The reference capture left the field unset, but its sender followed a whole factory route graph; ours sends the guidance alone. Which of the two a real unit wants is not known |
| answers | 00 to all of them [EXP f1] | |

Order: check, resource, attach, then the description naming it (all on the one connection, again each time the session opens and when the sink moves
to the other display). Stopping: attach with 0xFFFFFFFF and the description unnamed; the arrow comes back (not photographed).

## 4. The frame and its header row

| Item | Value | Source |
|---|---|---|
| frame | 800 x 480, BGRA (B, G, R, A bytes), rows top-down | [HU file] `lib/graphics/omap5430_ES2_0/graphics-*.conf`: display 2 `video-mode = 800 x 480 @ 60` on every CID resolution; FAMILIES.md "800x480 BGRA backing" |
| emulator | the capture input is 864 x 480; a frame of another width is laid top-left | [PORTS] INTERFACE.md video port; [EXP p1, p2] 800-wide frames shown (r1-r4 sent 864-wide ones) |
| header | row 0: a metadata entry of 30 bytes (the firmware's dump); **84 bytes are written** (the rest 0), as the reference capture shows the head unit's frames | [FW-High 0x41ad40..] metadata dumper (HmiAppletRicDisplaySink) prints the 30 bytes field by field |
| bytes 0-1 | FrameId, big endian | [FW-High 0x41ad40]; capture poll [FW-High 0x1a4d2c] reads bytes 0, 1 |
| byte 2 | AnimationState (0) | dumper |
| byte 3 | Mode changed (0) | dumper |
| byte 4 | **Display plane**: 0 HUD ("PiP content for HUD", value 1), 1 "DFE" = cluster (value 2) | callback [FW-High 0x41b508]; capture poll reads byte 4 |
| byte 5 | Day/Night (0 on the cluster); **1 on a HUD frame** (plane 0) | dumper; the HUD value from the reference capture |
| byte 6 | FDS mode (0) | dumper |
| byte 7 | Content type: **1** sent | dumper; [EXP r4] phase D: 0 also kept the picture (meaning unknown) |
| bytes 8-15 | the "predicted" FrameId, reserved, mode changed, plane, day/night, FDS, content for the next frame: **0** sent (earlier a copy of 0-7) | dumper; reference capture; both accepted by the emulated cluster [EXP r3, f1] |
| bytes 16-17 | ReservedSection: 0 | dumper |
| bytes 18-19 | the map context, big endian: **0x0FA2** on the cluster map (plane 1), **0x0FA1** on the HUD map (plane 0); inside the dumper's ReservedSection | reference capture; [PORTS] names the same two codes; accepted by the emulated cluster [EXP f1] |
| bytes 20-23 | 0 | dumper |
| bytes 24-25 | CRCValue, big endian: **0** sent | dumper; capture poll reads 0x18, 0x19 (a change forwards the entry); the CRC algorithm is not known (unconfirmed); 0 accepted [EXP r3, r4] |
| bytes 26-27 | checksum bytes: 0 | dumper; not checked by the callback (inferred) |
| picture | rows 1 .. h, columns 0 .. w-1, the sink's size; rest of the frame 0 | [EXP r3, r4, p1, p2] the box shows exactly the w x h corner; whether the sink starts at row 0 or row 1 was not measured (row 0 is invisible either way, unconfirmed) |

What the cluster does with it: the capture service polls row 0 every 4000 us (0xfa0) and forwards the 30 bytes when
FrameId, CRC or plane change (signal 0x117); if only the plane changes it adds 0x32 to the FrameId [FW-High 0x1a4d2c].
The display sink's metadata callback [FW-High 0x41b508] then requires **a FrameId different from the last one**
("FrameId-Check (increment) failed", check at [FW-High 0x41b960]) and **plane + 1 == the current selection + 1**
("DisplaySelection not as expected"); then it raises PIP_UPDATE (signal 0x355). Capture on/off is PiP_Control
(0 stop, 1 start) [FW-High 0x1a4dbc], called from a signal dispatcher [FW-High 0x44153c]. A repeated FrameId keeps the
last picture on screen [EXP r4 phase E].

The back end: FrameId counts up from 1 and skips 0 (0 itself is not known to be special, unconfirmed); plane =
selection; content 1; letterbox fill opaque black (0xFF000000). The picture is **aspect-fitted into the sink's box** (277 x 160 or
620 x 313) at the top-left of the 800 x 480 frame, as before; only the resource of section 3 names the whole frame.

## 5. SOME/IP-SD message the back end sends

`FFFF 8100 | length | client 0000 | session | 01 01 02 00 | flags C0 000000 | entries 32 bytes: FindService B009
(instance FFFF, major FF, TTL 3, minor FFFFFFFF) + SubscribeEventgroup B009/1 v1 TTL 3 eventgroup 0001 (one option)
| options 12 bytes: IPv4 endpoint (length 9, type 04, ip, 00, proto 06, port)`. Golden bytes in `tests/pip/test_pip.c`
(test_golden). Layout from the public SOME/IP-SD specification; accepted by the emulated cluster [EXP r1..r4, p1, p2].
The SD port on the car is taken to be 30490 (the specification's; unconfirmed), at the cluster's 160.48.199.96.

## 6. Where the video comes from in the car (target output)

- The head unit's QNX Screen configuration has two displays: display 1 the central display (by coding 800x480 ..
  1920x720), display 2 **800 x 480 @ 60** on every head-unit configuration, framebuffer class `framebuffer2`,
  pipeline 2, formats `rgba8888 rgbx8888 nv12` ([HU file] `bin/start_screen.sh`, `lib/graphics/omap5430_ES2_0/graphics-*.conf`;
  the `-debug` directory differs only in the `_g` driver names). The cluster's video frame has the same size. Display 2
  is taken to be the link to the cluster (inferred: no file names it; on the rear-seat unit, hostname rse-omap, the
  same scripts choose another configuration).
- The navigation drives it: NavNBTEvoController has the PiP jobs ("PiPComICHUD", "PiPComCID", "sendPlayToICHUD",
  "setPIPElementForICHUD", "isMainPhaseForPIP", "Hud switch to Kombi") and draws its map through the layer manager
  ("notify at mapcanvas service with layer id") ([HU file]). The layer manager is `opt/sys/bin/LayerManagerService`:
  a Screen **window-manager** context (`screen_create_context(&ctx, 1)` at 0x12b0e0) that sees every new window, maps
  window titles (ID_STRING) to its surface ids ("custom title not decoded" for others, 0x14de80) and sets DISPLAY,
  ZORDER (10000 - n at 0x1293ec), VISIBLE, GLOBAL_ALPHA of the windows it manages.
- **The `screen` output** (`src/backend/someip_pip/pip_out.c`, target build): libscreen.so.1 by dlopen + dlsym (the
  library of the mini-f54 environment and the car dump of 1703 are byte-identical; every function used is in its
  .dynsym). Call order as the unit's own programs make a window (dev-ethervideo and EarlyVideoApp's CDisplay pick a
  display from the context's list; display_test draws a window by CPU):
  `screen_create_context(APPLICATION 0)` -> `DISPLAY_COUNT` (59), `DISPLAYS` (60) -> **the second list entry**, whose
  `SIZE` (40) must be 800x480 (else nothing opens; `CHS_PIP_SCREEN_DISPLAY=<digit>` takes another entry) ->
  `screen_create_window` -> `DISPLAY` (11, pv), `VISIBLE` (51) = 0, `ID_STRING` (20) **"268444456"** (the display index
  in the high nibble, surface 9000 below), `FORMAT` (14) = **RGBA8888 (8)**, `USAGE` (48) = READ|WRITE (6),
  `BUFFER_SIZE` (5), `SIZE` (40), `SOURCE_SIZE` (42) 800x480, `POSITION` (35) 0,0, `TRANSPARENCY` (46) = 0,
  `GLOBAL_ALPHA` (16) = 255 -> `screen_create_window_buffers(2)` -> `RENDER_BUFFERS` (37), then `POINTER` (34) and
  `STRIDE` (44) of the back buffer. (Before 0.5.10 the window was `clusterhud-pip`, RGBX8888, TRANSPARENCY NONE, usage
  0xE, z-order 100000.)
  A frame: copied into the back buffer (row by row when the stride is not 3200), `screen_post_window(win, buf, 1,
  {0,0,800,480}, 0)`. The window turns visible with the first frame (z-order 1000 set again) and invisible when playing
  stops or BMW's navigation takes over (`pip_out_hide()` from `pip_unplay()`), so the navigation's own picture is seen
  while we show nothing. `pip_out_open()` returns 1 only when every call succeeded, else the call that failed and its
  errno (stats `out_why`, the service log).
- Why this window: the title decodes (display index + surface) to z-order 10000 - 9000 = 1000 in LayerManagerService
  (0x1293ec), while any other title is logged "custom title not decoded" (0x14de88) and what happens then is unknown.
  The format and blend are the reference capture's (RGBA, the window's own transparency, alpha 255); the earlier
  RGBX + NONE choice came from QNX's screen_writer.so and was never seen to reach the cluster. The header row's
  bytes 3, 7, 11, ... are alpha bytes in this format: the frame's alpha is 255 where the picture is and where the
  header is written by us (the back end writes the header bytes as they are, so their fourth bytes are 0 or 1 -
  whether the link keeps them is open, section 10).
Every number, with the unit binary and address that pass it for that name (their error or log strings name the
property next to the call) and the public QNX 6.5 SP1 / 6.6 screen.h documentation:

| Constant | Value | Unit evidence (istep/ tree, disassembled) | Public header |
|---|---|---|---|
| SCREEN_APPLICATION_CONTEXT | 0 | display_test 0x101eec `screen_create_context(&ctx, 0)`; LayerManagerService passes 1 (window manager) | Screen context types |
| SCREEN_PROPERTY_BUFFER_SIZE | 5 | LayerManagerService 0x12550c, 0x1292b0 (call quoted); EarlyVideoApp 0x1389ec (named error) | 5 |
| SCREEN_PROPERTY_DISPLAY | 11 | LayerManagerService 0x129394 "screen_set_window_property_pv( win, SCREEN_PROPERTY_DISPLAY, (void **)&dpy )"; EarlyVideoApp 0x1386d0 | 11 |
| SCREEN_PROPERTY_GLOBAL_ALPHA | 16 | named in LayerManagerService's log strings (a property of the windows it manages); the number is the public header's | 16 |
| SCREEN_PROPERTY_FORMAT | 14 | EarlyVideoApp 0x138718, screen_writer.so 0xbd74 (named errors); display_test 0x103120 | 14 |
| SCREEN_PROPERTY_ID_STRING | 20 | LayerManagerService 0x125264 (quoted); EarlyVideoApp 0x138740; display_test 0x103148 | 20 |
| SCREEN_PROPERTY_POINTER | 34 | EarlyVideoApp 0x138b20 (named error); dev-videocapture 0x104f64 "Error: SCREEN_PROPERTY_POINTER" | 34 |
| SCREEN_PROPERTY_POSITION | 35 | LayerManagerService 0x125f04 (quoted); display_test 0x103104 | 35 |
| SCREEN_PROPERTY_RENDER_BUFFERS | 37 | EarlyVideoApp 0x138a2c (named error); display_test 0x102404 (the buffer it posts) | 37 |
| SCREEN_PROPERTY_SIZE | 40 | LayerManagerService 0x12614c, 0x129474 (quoted); display_test 0x101f2c (a display's width, height) | 40 |
| SCREEN_PROPERTY_SOURCE_SIZE | 42 | named in LayerManagerService's log strings (read and set with SIZE and SOURCE_POSITION); the number is the public header's | 42 |
| SCREEN_PROPERTY_STRIDE | 44 | EarlyVideoApp 0x138a70 (named error); LayerManagerService 0x124ab8 | 44 |
| SCREEN_PROPERTY_TRANSPARENCY | 46 | screen_writer.so 0xaf70, 0xaf94 (named error); dev-videocapture 0x105238 | 46 |
| SCREEN_PROPERTY_USAGE | 48 | EarlyVideoApp 0x1386f8 (named error); display_test 0x1030b8 | 48 |
| SCREEN_PROPERTY_VISIBLE | 51 | LayerManagerService 0x127ddc, 0x129c24 (quoted) | 51 |
| SCREEN_PROPERTY_ZORDER | 54 | LayerManagerService 0x1263f0, 0x127b9c, 0x12942c (quoted) | 54 |
| SCREEN_PROPERTY_DISPLAY_COUNT | 59 | LayerManagerService 0x12adfc (quoted); EarlyVideoApp 0x138684; display_test 0x101efc | 59 |
| SCREEN_PROPERTY_DISPLAYS | 60 | LayerManagerService 0x12ae30 (quoted); EarlyVideoApp 0x1386b8; display_test 0x101f1c | 60 |
| SCREEN_FORMAT_RGBA8888 | 8 | not seen in the unit's code; the public header's value, and the format the head unit's own video window is made with (reference); display 2 lists rgba8888 | 8 |
| SCREEN_FORMAT_RGBX8888 | 9 | screen_writer.so 0xbd74 (FORMAT 9); `bin/screen`'s format-name table in header order (9th); display 2 lists rgbx8888 | 9 |
| SCREEN_TRANSPARENCY_SOURCE | 0 | the public header's value (the window's own, the default); reference | 0 |
| SCREEN_TRANSPARENCY_NONE | 4 | screen_writer.so 0xaf70, dev-videocapture 0x105238 pass 4 | 4 (3 = SOURCE_OVER) |
| SCREEN_USAGE_READ / WRITE / NATIVE | 2 / 4 / 8 | display_test 0x1030b8 window usage 0xE, 0x102c14 pixmap 0xC (filled by CPU); EarlyVideoApp ORs 0x400 and logs "SCREEN_USAGE_OVERLAY added on RSE" | 1<<1, 1<<2, 1<<3 |

All of them sit in `src/port/chs_port.h` (marked [F] where the unit shows the number; the rows without unit evidence are the public header's). The disassembly was made with a capstone script over the files'
section headers (the Mac's objdump refuses these files: "invalid section index"); the PLT stubs were resolved to their
R_ARM_JUMP_SLOT names. Not confirmed on a car - see section 10.

## 7. Conditions before the cluster shows the picture

1. B009: subscribed, event 8001 received, **SinkSwitchCompleted(selection, 0)** sent for it [FW-High 0x340610].
2. B006: a guidance session with our guidance on (description + ManeuverListState state 2, RIC_MODELS.md), the
   resource 0x02000000 set (check, then the 800 x 480 resource), **the type-7 detailed maneuver naming it**
   (section 3). With the earlier form (a HighBranch element 0x03000000 named by the description) resource alone and
   resource + element did not show anything and the picture appeared within 2 s of the description [EXP r4 phases A-C];
   with the current form the picture needs the attach and the description naming it [EXP f1, f2].
3. Frames with the plane of the current selection and a new FrameId each [FW-High 0x41b508]. A frame for the other
   plane is rejected ("DisplaySelection not as expected").
4. Cluster panel or HUD, never both: the sink is where the HMI puts navigation (TS_Navi_Switch); with
   `HMIEMU_DEV_NAVI_BOTH=1` the cluster got the sink and the HUD kept its own text guidance without picture [EXP r4].

Not needed: any CAN signal or coding beyond the emulator's standard g30-high set-up; content type 1 vs 0; the
reserved bytes.

## 8. Experiments (HMIEmu g30-high, each run under 290 s, all processes stopped after)

| Run | What | Result |
|---|---|---|
| r1 | SD find/offer, subscribe eventgroups 1/2/3/0x8001, B006 session + golden guidance | B009 offered TCP 30503; eventgroup 1 acknowledged; event 8001 `1.0, 277x160, sel 0`; HUD: "Main Street", left arrow, "250 m" |
| r2 | answer 0001 (sel 0, 0); 0003 resource 277x160 (1/0 and 1/1); 0009 HighCCPPicturePosition; frames | all answers 00; no picture |
| r3 | + 000B HighBranch -> 0x02000000, description guiding element 0x03000000, distances 180..30, reserved patterns | **test pattern in the HUD guidance box** (`runs/r3/hud_100.png`): eight colour bars under "Main Street", distance box over them |
| r4 | `HMIEMU_DEV_NAVI_BOTH=1`; phases A resource only, B + element, C + description, D content 0, E frozen FrameId | event sel 1 620x313; nothing in A, B; **cluster map area shows the bars from C on** (`runs/r4/cluster_080.png`); D, E: picture stays |
| p1 | `tools/pip_send` (the C back ends, 640x360 units at 4/s) with `HMIEMU_DEV_NAVI_BOTH=1`, started 40 s after the emulator | event sel 1 620x313, answered once; session handle 0xC8; 768 frames in 200 s; **pattern in the cluster map area**, counter blocks change from picture to picture; after the end the cluster shows its plain dials. A first try started at once: both TCP connections were accepted by the emulator's gate before the cluster was up and stayed silent (no create answer, no event) for the whole run |
| p2 | `tools/pip_send`, default setting (the HUD guides) | event sel 0 277x160, answered once; 764 frames; **pattern in the HUD guidance box** |
| p3 | `tools/pip_send -f ''` (no `family` pref, as a unit without one), through `run g30-high` with `probe ignition on` | family generic-someip until event 8001 (sel 0 277x160), then **g30-high (measured)**; session 0xC8, 815 frames; pattern in the HUD guidance box |
| p4 | as p3, but a stand-in for BMW's navigation (HMIEmu `someip_gate.RicSession`, B006 over UDP) opens and holds its session first | our own ric_create is answered with 0xC8 again; family measured; 812 frames; pattern in the HUD guidance box: a session the navigation holds does not stop ours on the emulated cluster |
| c1 | nbtevo-carplay-advanced's CarPlay client (rghook.c + rgchs.c, host harness of its test_rgchs.py) -> `clusterhud-svc` (WITH="ric pip", no pref) -> the run, navigation stand-in as in p4; iAP2 left turn, distance down from 900 m once a second | family g30-high (measured); CarPlay owns the HUD guidance area; the cluster's own arrow, "Main Street" and the distance in the HUD for the whole 260 s |
| p5 | as p3 with `HMIEMU_DEV_NAVI_BOTH=1` | event sel 1 620x313, family **g30-high measured from the cluster's sink**; 816 frames; pattern in the cluster map area |
| c3 | c1 + a client with nbtevo's video player's calls (app "carplay-video": chs_claim MAP BITMAP at the first picture, chs_bitmap at 4/s, a new claim on caps changed, removed and released at the end), HUD | the claim is taken, OWNED HUD map area; 928 pictures taken, 2 BUSY; the pattern in the HUD box under CarPlay's "Main Street" and its counting distance |
| c4 | c3 on the cluster (`HMIEMU_DEV_NAVI_BOTH=1`, display 0) | family measured from 620x313; OWNED cluster map area, 947 pictures; the pattern in the cluster map area with CarPlay's street and distance. The HUD (navigation in both by the developer switch) keeps street and distance with an empty picture box: the sink serves one display |
| f1 | `tools/pip_send` with check, 800 x 480 resource, type-7 attach, 84-byte header with the context word; the description unnamed; HUD | all answers 00, 565 frames, none refused; **no picture** (arrow, "Main Street", "300 m" only) |
| f2 | f1 with the description naming 0x07000000 (HUD, then `HMIEMU_DEV_NAVI_BOTH=1`) | HUD: **colour bars in the guidance box** under "Main Street"; cluster (`HMIEMU_DEV_NAVI_BOTH=1`, event selection 1, 620 x 313): **colour bars in the map area** under "Main Street", counter blocks at the bottom, 562 frames |
| c2 | c1 with the display sink unreachable (the family stays generic-someip, as clusterhud 0.3.0 had it without a pref) | the client is told the HUD is not fitted and claims the cluster only; the arrow still shows in the HUD (the cluster puts the navigation where it is coded) |

## 9. Proof pictures

- `tests/pip/proof_g30high_cluster.png` (run p1, 110 s into pip_send): the cluster's right dial shows the guidance
  view: "Main Street" on top, under it the eight bars (white, yellow, cyan, green, magenta, red, blue, dark grey) of
  the 640x360 test picture scaled into 620 x 313 (letterboxed), the frame counter as black / white blocks in the
  bottom quarter, the "300 m" distance box over the lower right corner; the cluster's soft round mask cuts the left
  edge. The arrow is not drawn: the picture takes its place.
- `tests/pip/proof_g30high_hud.png` (run p2): the HUD's guidance box with "Main Street" above, the same bars scaled
  into 277 x 160, the counter blocks partly under the "300 m" box and the speed band.

## 10. Not confirmed

- The SD port and address on a car (30490 at 160.48.199.96); the head unit's own IP on that VLAN (taken from the
  TCP socket's local end).
- supra-mid: only its profile sizes (460 x 237, selection 1) - no run; whether its sink uses the same selections and
  whether its double answers touch B009. rr-bo: no map area, not tried.
- What the CRC, the checksum, the "predicted" bytes and the content type mean; whether a frame with a non-zero CRC
  that does not match is dropped.
- The car's video link, i.e. everything of the `screen` output (section 6) - **car-unverified**:
  - that display 2 (the second display list entry, 800x480) is the link to the cluster (inferred from the
    configuration only);
  - that the head unit drives display 2 (and the cluster takes its picture) when the navigation shows no PiP of its own;
  - z-order 1000 (surface 9000) against the navigation's layer: LayerManagerService places its windows at 10000 - n;
    the PiP layer's own value was not found in the unit; 1000 is the reference capture's;
  - whether LayerManagerService, a window-manager context that sees our window, leaves it alone or hides / reorders it
    (the title now decodes to display 1, surface 9000; what the manager does with that surface is not known);
  - how the frame's bytes arrive: an RGB link carries no fourth byte, so header bytes 3, 7, 11 ... (bytes 3 "mode
    changed", 7 "content type" among them) may not reach the cluster as written; FrameId (0-1) and plane (4) are in
    colour bytes;
  - the colour order on the link (B, G, R in memory as on the emulator's port; RGBX8888 by the header's definition);
  - the cost on the unit: one 1.5 MB copy and one Screen message per frame (not measured).
- Whether the head unit accepts resource and attach calls on the factory instance 0xC8 from our own TCP connection: the
  reference capture was made with a sender bound to its own address on the head unit's network; ours uses the one the
  unit gives it. The cluster takes the calls from any client in the emulator [EXP f1].
- Whether BMW's navigation, when it starts guiding while we show a picture, also sends its own resource / element /
  description on the same handle (then its picture wins, which is what we want) - the factory flag of someip-ric is
  the only sign used.
- The guidance must stay ours while the picture shows; with BMW's navigation guiding nothing is sent.

What to check in a car: the service log line "pip: open, output screen" (or the failing call and errno); the HUD box
and the cluster map area with the test pattern; with the window up, that BMW's map in the cluster is not covered while
nothing of ours plays; the switch HUD <-> cluster in the iDrive menu (a new event 8001, a new answer, the resource
resent in the new size); that BMW's own map comes back when our guidance ends. If the picture does not arrive, try
`CHS_PIP_SCREEN_DISPLAY=0` (the other list entry) before anything else.

## 11. Sources and what was not used

The values of the current form that the firmware does not give (800 x 480 resource with depth 0 and packaging 1, the
type-7 attach and its byte offsets, the header's 84 bytes with the map-context word, the window's title, format,
usage and z-order) are taken from a car capture published by another project (NBT-AAD, pull request 232), read as a
**reference for observed values only**: no code, structure or text of that project is used here; the messages are
written from the layouts in section 3 and the tests' golden bytes are ours (`docs/SOURCES.md`).

Used: the cluster firmware G30 High `49800000.bin` and G30 Mid `appvas.bin` (addresses above); the head-unit files of
the mini-f54 IDEmu environment (NavNBTEvoController strings, `services.conf`, `start_screen.sh`,
`graphics-*.conf`, `libscreen.so.1` export names; for the Screen constants of section 6 the disassembly of
`LayerManagerService`, `EarlyVideoApp`, `display_test`, `dev-ethervideo`, `dev-videocapture`, `screen_writer.so` and the
format-name table of `bin/screen`); the public QNX 6.5 SP1 / 6.6 Screen documentation (property, usage, pixel format,
transparency and window types); HMIEmu `docs/PORTS.md` and `docs/INTERFACE.md` (the video port
and run options), `docs/SOMEIP.md` sections 1-4 (B009 port, 8001 / 0001 names, display target ids);
MINIHU `docs/CLUSTER_SOMEIP_IDS.md`; `tests/ric/capture_g30high_session.txt`; own experiments r1-r4, p1-p2.

Not used: HMIEmu `docs/SOMEIP.md` section 5 and `docs/families/g30-high.md` were not opened; `hmiemu/ports/pip_frames.py`,
`pip_template.py` and the guidance writer were not opened or run; nothing of nbtevo-carplay-advanced (kombi*,
rgkombi, cprestart, pip*, AGENTS.md), no `kombi_host*`, MINIHU `idemu/kombi.py`, the Sq00ky / ftojke repositories or
memory notes about them. `docs/PORTS.md` section 6 (read as the allowed port description) has hints about the header
row (frame counter, plane byte, content byte, map/HUD codes in bytes 18-19); every header field used here was taken
from the firmware's own metadata dumper and checked in the experiments, and the bytes 18-19 codes were tried (r3)
and are not used.
