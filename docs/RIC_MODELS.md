# RIC guidance models (SOME/IP service B006) - layouts and codes

What the head unit sends to the cluster after `ric_create` / `ric_initialize` to draw route guidance: the byte
layout of each message, the codes the cluster understands, and where each fact comes from. Written for clusterhud
(package F) from the cluster firmware and from experiments on the emulated cluster only (see "Sources").

Source tags used below:

- **[FW-Mid x]**: cluster firmware G30 Mid, application image `MINIHU: cache/cluster/g30mid/appvas.bin`,
  Thumb-2, virtual address = file offset + 0x10000; `x` is a virtual address (function or table).
- **[FW-High]**: cluster firmware G30 High, HMI image `~/.hmiemu/g30-high/boot/49800000.bin` (ARM). Its readers
  are inlined, so layouts were taken from G30 Mid; High was used for the asset names and every experiment.
- **[EXP rN]**: experiment on HMIEmu family `g30-high` (private work dir, own frames, `HMIEMU_DEV_NAVI_BOTH=1` so
  that cluster and HUD both draw navigation); `rN` is the run (section 8).
- **(inferred)**: read from code but not seen on a picture; **(unconfirmed)**: a guess, marked where used.

## 1. Framing common to every guidance method

SOME/IP header as in `ric_wire.h`. All values big endian.

| Item | Layout | Source |
|---|---|---|
| handler arguments of 0003, 0009 .. 0010 | `u32 handle` (0xC8) `u32 model id` `u8 model type` `union` | [FW-Mid 0x2489fd] stub dispatcher, handlers 0x2492c6 (03), 0x2498f8 (09), 0x249c64 (0A), 0x249fd2 (0B), 0x24a34c (0C), 0x24a6b8 (0D), 0x24aa18 (0E), 0x24b6e8 (10); [EXP r2] all accepted |
| union | `u32 member length` (bytes of the member, not counting the choice) `u32 choice` `member` | union readers of the stubs; a member shorter than the length is accepted, the rest is skipped; a longer one is refused (internal 0x53 -> answer 0x09) (inferred) |
| string | `u32 length` `FE FF` UTF-16BE `00 00`; length counts BOM and terminator; at most 150 characters | [FW-Mid 0x25f7b4] |
| array | `u32 byte length` then the elements; more elements than the limit = malformed | array readers, e.g. [FW-Mid 0x263a30] |
| double | IEEE 754 binary64, big endian (the reader swaps by an endian flag of the stream) | [FW-Mid 0x2635d6] |
| `RICModelStruct` | `u32 id` `u8 type` | [FW-Mid 0x268a7f] |
| model id | `type << 24 | index`; first ids from the `ric_create` answer: text 0x03000000, road list 0x27000000 (type 0x28) | create answer [EXP r2], `tests/ric/capture_g30high_session.txt` |

Answer codes of the implementations (`Ric::Services::GuidanceService`, [FW-Mid 0x54ef6, 0x54dc4, 0x55028]): 0x21
unknown handle (handle lookup 0x556d6), 0x27 the model id exists with another type (0x3ebe2), 0x26 model could not
be found or created (0x3ec62), 0x25 conversion failed (the type is not one the method takes), 0x09 malformed.

## 2. Methods used

| Method | Name | Model types taken (union choice) | Source |
|---|---|---|---|
| 0003 | ric_setResource | any resource; we send 0x03 Text (choice 4) | handler 0x2492c6, RICResourceUnion |
| 0009 | ric_setManeuverCtrlData | 0x11 CCPInfo (1), 0x21 ManeuverListState (2), 0x1E HighCCPPicturePosition (4) | converter [FW-Mid 0x47876] |
| 000A | ric_setManeuverData | 0x0F ManeuverDescription (1), 0x1D ManeuverDistance (4), 0x22 ManeuverState (5) | converter [FW-Mid 0x47668] |
| 000E | ric_setRoadData | 0x28 only, read from choice 2 ComingRoadList (1 RoadList and 3 CurrentRoadList have the same bytes) | converter [FW-Mid 0x4796c] |
| 0007 | ric_dispose | `u32 handle` | SOMEIP.md |

Also present, not used by clusterhud: 000B ric_setGuidingData (types 0x03, 0x05, 0x07, 0x0A, 0x0D, 0x31: high
guidance junction elements), 000C ric_setManeuverListData (0x20), 000D ric_setNaviInfoEventData, 000F
ric_setRouteProfileData, 0010 ric_setLaneGuidingData (0x1B). Union choice tables: RICResourceUnion 1 Svg, 2 Bitmap,
3 PictureInPictureElement, 4 Text, 5 ImageDB, 6 TextDB, 7 PreInstTextID, 8 PreInstImageID, 9 DescriptionResource,
10 CompositeBitmap, 11 CompositeText, 12 HgBitmap; MaPkg 1 ManeuverDescription, 2 POIDescription,
3 POIDescriptionElement, 4 ManeuverDistance, 5 ManeuverState; MaCtrlPkg 1 CCPInfo, 2 ManeuverListState,
3 ManeuverHighCCP, 4 ManeuverHighCCPPicturePosition; RoadPkg 1 RoadList, 2 ComingRoadList, 3 CurrentRoadList.
Responses of all these methods carry no payload; the answer is the return code.

## 3. Member layouts (field by field)

Field names A.. are ours where the firmware gives none. "-> +x" is where the converter puts the field in the
cluster's data model; the HMI column says who reads it (section 5).

**TextStruct** (0003 choice 4) [FW-Mid deser 0x2686cb, ResourceStruct 0x2685d1]

| Bytes | Field | Value we send |
|---|---|---|
| u32 | resource id | 0x03000000 |
| u8 | resource type | 0x03 |
| u16 | (language, unconfirmed) | 0 |
| str | the text (TextConfig: at most 40 characters) | road name |

**ComingRoadListModelStruct = RoadListModelStruct** (000E choice 2) [FW-Mid deser 0x26b4c1 / 0x26b415]

| Bytes | Field | Value |
|---|---|---|
| RICModel | id, type | 0x27000000, 0x28 |
| u8, u8 | (the converter uses the second, inferred) | 0, 0 |
| array (<= 10) | RoadElementStruct [FW-Mid 0x26b487]: `array of u32 text ids (<= 2)` `u8 kind` `u8` | one element: [0x03000000], 0, 0 |

Element kind (data model word 0 read by [FW-Mid 0x33a9c]): 0 plain name (shown [EXP r4]); 1 requires two text ids;
2 marks a special element (inferred).

**ManeuverDistanceStruct** (000A choice 4) [FW-Mid deser 0x269c2d, converter 0x46b8a]

| Bytes | Field | -> data model | Value we send |
|---|---|---|---|
| RICModel | id, type | | 0x1D000000, 0x1D |
| u8 | A | +0x1C (DtM aggregator byte +0xB, meaning unknown) | 0 |
| double | B | +0x20; subtracted from the CCP distance | 0 |
| array u8 (<= 5) | C | | empty |
| str | D: the number as shown (the widget copies 5 characters) | +0x28 | "250", "1.4" |
| u8 | E: unit code (section 6) | +0x88 | 3 = m |
| double | F | +0x80 (reader unknown) | the metres |

**ManeuverStateStruct** (000A choice 5) [FW-Mid deser 0x269e07; fixed array reader 0x2635d6: four doubles, no
length prefix]

| Bytes | Field | Value |
|---|---|---|
| RICModel | | 0x22000000, 0x22 |
| 4 x double | guiding-step thresholds T0 > T1 > T2 > T3 (metres left), aggregator +0x58..+0x70 | 10000, 5000, 1000, 200 |
| u8 | | 0 |
| u32 | | 0 |

**ManeuverDescriptionStruct** (000A choice 1) [FW-Mid deser 0x269781, base AbstractManeuverDescription 0x269843;
converters 0x46c18 and 0x45e9c]

| Bytes | Field | -> data model | Value |
|---|---|---|---|
| RICModel | | | 0x0F000000, 0x0F |
| u8 | valid flag (== 1) | +0x0C | 1 |
| u8 | flag (== 1) | +0x1C -> NaviState +0x1A | 0 |
| u32 | | +0x18 | 0 |
| u8 | has next maneuver (== 1) | +0x14 -> DtM second arrow | 0 |
| u32 | next maneuver (description id) | +0x10 | 0 |
| u8 | **guiding arrow id** (section 6) | +0x48 -> DtM +0x5C | 6 = left |
| u32 | coming road list id | +0x20 -> ComRoad | 0x27000000 |
| u32 | maneuver state (thresholds) id | +0x24 | 0x22000000 |
| u32 | guiding element id (000B model) | +0x28 | 0xFFFFFFFF (none) |
| u32 | maneuver distance id | +0x4C | 0x1D000000 |
| array u32 (<= 5) | | +0x50 | empty |
| array u32 (<= 5) | | +0x2C | empty |
| array u32 (<= 7) | | +0x6C | empty |

**CCPInfoStruct** (0009 choice 1) [FW-Mid deser 0x268931, converter 0x468f8; CCPLaneInfo 0x268ad5,
CCPLaneChangeHintInfo 0x268c77]

| Bytes | Field | Value |
|---|---|---|
| RICModel | | 0x11000000, 0x11 |
| double | distance of the car (CCP); minus the distance's B = distance left; -> +0x40 -> NaviState +0x38 | metres left |
| u16 | -> +0x0C | 0 |
| str | | "" |
| u8 | | 0 |
| CCPLaneInfo | `u8` `u8` then CCPLaneChangeHintInfo `double` `double` `array u8 (<= 10)` | 0, 0, 0, 0, empty |
| u32 | -> +0xA4 | 0 |
| u16 x 3 | -> +0x9C/+0x9E/+0xA0 | 0 |

**ManeuverListStateStruct** (0009 choice 2) [FW-Mid deser 0x268fff, converter 0x46a32]

| Bytes | Field | -> data model | Value |
|---|---|---|---|
| RICModel | | | 0x21000000, 0x21 |
| u32 | **current maneuver** (description id) | +0x0C | 0x0F000000 |
| u32 | | +0x20 | 1 |
| u8 | **guidance state** | +0x18 | 2 = guiding, 0 = none |
| double | | +0x10 | 0 |
| double | | +0x30 | 0 |
| double | | +0x28 | 0 |
| u32 | | +0x1C | 0 |

Not used (layouts from the same tracer, unconfirmed on pictures): LaneGuidingModelStruct (0010, type 0x1B) =
RICModel, array LaneDescriptorElement (<= 10), array LaneMarkerDescriptorElement (<= 11), 3 x double, u8;
LaneDescriptorElement = u8, u8, u8, array u8 (<= 3), array u8 (<= 10), array u8 (<= 10); LaneMarker = u8.
AbstractManeuver (000B) = RICModel, u8; ManeuverHigh*Element = the maneuver + u32 resource id.

## 4. What must be sent, in which order

Lookups by id happen when a model arrives; a reference to a model that does not exist yet stays dead until the
referring model is sent again (DtM [FW-Mid 0x34894]: distance id not found -> -1, later distance updates ignored).
So: text resource, road list, distance, thresholds, description, CCP, list state. Updates: distance + CCP alone
for a new distance; text + road list for a new road; the description for a new arrow.

## 5. How the cluster decides what to draw (HMI, [FW-Mid])

- `HmiAggrNaviState` (vtable 0x55D6F8): subscribes to model types 0x21, 0x0F, 0x11, 0x22, 0x03, 0x07, 0x0A, 0x0D,
  0x31, 0x1E (0x36B71). On 0x21 (0x3741A) the current maneuver id is looked up and the guidance state stored; the
  state switch (0x36E9C, table 0x36EB8) computes a guiding step only for states 2 and 6: d = CCP distance - B;
  d > T0 -> step 0xA, > T1 -> 0xB, > T2 -> 0xC, > T3 -> 0xD, else 0xE (0x36EC2). States 0, 1, 3, 4, 5, 7, 8 give
  no step. [EXP r2] state 1: nothing drawn; [EXP r3] state 2: the distance panel appears.
- `HmiAggrNaviDtm` (vtable 0x55C6A0): description +0x48 = arrow id (0x34940); ids 16..23 look at the guiding
  element for the traffic side (0x34A06: element kind 2, side 1/2 -> the `_Left` pictures); distance model: unit
  +0x88, text +0x2A (5 characters) (0x34A30).
- `HmiAggrNaviComRoad` (vtable 0x55C44C): description +0x20 = road list id (0x33A00), elements 0x33A9C.

## 6. Code tables

**Distance unit** (ManeuverDistance E) - [EXP r4], text "N" with unit N mod 8:

| Code | Shown | clusterhud |
|---|---|---|
| 0 | km | CHS_UNIT_KM |
| 1 | mi | CHS_UNIT_MI |
| 2 | mls | (miles, second wording; unused) |
| 3 | m | CHS_UNIT_M |
| 4 | yd | CHS_UNIT_YD |
| 5 | ft | CHS_UNIT_FT |
| 6, 7 | refused: the previous unit stays | - |

**Guiding arrow id** (ManeuverDescription arrow byte; pictures `ki_2d_NaviDtM_Arrows_G<step>_ID<n>` [FW-High
strings], 0..58 without 54, 55) - [EXP r4, r5], right-hand traffic:

| Id | Picture | clusterhud class (ric_codec_fw.c) | Seen |
|---|---|---|---|
| 0 | no arrow (panel shows road and distance only) | none | r3, r4 |
| 1 | straight on | straight, depart, name change | r5 |
| 2 / 3 | slight left / right | slight-left / -right | r4 |
| 4 / 5 | sharp left / right | sharp-left / -right | r4 |
| 6 / 7 | left / right | turn-left / -right | r4, r6 |
| 8 / 9 | U-turn left / right | uturn-left / -right | r4 |
| 10 .. 13 | chequered flag (all four look the same at this size) | arrive, arrive-left, arrive-right -> 10 | r4 |
| 14 | roundabout, clockwise arrows (left-hand traffic) | roundabout-cw | r4 |
| 15 | roundabout, counter-clockwise arrows (right-hand traffic) | roundabout-ccw without a known exit | r4 |
| 16 .. 23 | roundabout with exit: 16 straight on, 17 half right, 18 right, 19 sharp right, 20 back, 21 sharp left, 22 left, 23 half left | roundabout-ccw by exit angle (arrow_of) | r4 |
| 24 / 25 / 26 | "IN" + straight / half left / half right | ramp-on-left 25, ramp-on-right 26 | r4 |
| 27 / 28 / 29 | "OUT" + straight / half left / half right | ramp-off-left 28, ramp-off-right 29 | r4 |
| 30 | arrow up between two dashes | - (meaning unknown) | r4 |
| 31 | arrow onto a bar with a dash below | - (meaning unknown; ferry not identified) | r4 |
| 32 / 33 | lane-change jog left / right | merge-left / merge-right (unconfirmed meaning) | r5 |
| 34 | tunnel | - | r5 |
| 35 / 36 | bend left / right off a road drawn in grey | keep-left / keep-right (unconfirmed meaning) | r5 |
| 37 / 38 | fork, left / right branch white | fork-left / fork-right | r5 |
| 39 / 40 / 41 | three-way fork, left / middle / right white | - | r5 |
| 42 / 43 | as 35 / 36 | - | r5 |
| 44 .. 51 | small circle with an exit arrow: 44 straight on, then clockwise in 45 degree steps to 51 half left | - (second roundabout set, use unknown) | r5 |
| 52 / 53 | "JCT" / "IC" signs | - | r5 |
| 54, 55 | nothing (no picture; the asset list skips them) | - | r5 |
| 56 | "TOLL" sign | - | r5 |
| 57 | service / rest-area sign | - | r5 |
| 58 | circle with a bar (no entry) | - | r5 |

Ids 16..23 have `_Left` pictures for left-hand traffic, chosen by a guiding element (000B) of kind 2 with
side 1/2 that the description names ([FW-Mid 0x34A06]); clusterhud sends no element, so left-hand roundabout exits
are drawn as the right-hand pictures (only the class code 14 is left-hand). Unmapped: merge, roundabout exit, ferry.

**Lane arrows**: the cluster's lane pictures are Arrow_Left, Arrow_Right, Arrow_StraightLeft, Arrow_StraightRight,
Arrow_Straight (table [FW-Mid 0x6C55D4]); which LaneDescriptorElement byte selects them was not found. Lanes are not
sent (lane_code all unmapped).

## 7. Golden payloads (handle 0xC8; a left turn in 250 m into "Main Street")

Built by hand from the tables above (`tests/ric/test_ric.c` `g_gold` holds the same and checks `ric_codec_fw.c`).

```
0003 text        000000c803000000030000002500000004030000000300000000001afeff004d00610069006e00200053007400720065006500740000
000E road list   000000c827000000280000001500000002270000002800000000000a00000004030000000000
000A distance    000000c81d0000001d00000029000000041d0000001d000000000000000000000000000000000afeff003200350030000003406f400000000000
000A thresholds  000000c822000000220000002a00000005220000002240c388000000000040b3880000000000408f40000000000040690000000000000000000000
000A description 000000c80f0000000f0000002d000000010f0000000f0100000000000000000000062700000022000000ffffffff1d000000000000000000000000000000
0009 CCP         000000c8110000001100000038000000011100000011406f400000000000000000000004feff0000000000000000000000000000000000000000000000000000000000000000000000
0009 list state  000000c821000000210000002a0000000221000000210f000000000000010200000000000000000000000000000000000000000000000000000000
0009 cancel      000000c821000000210000002a000000022100000021ffffffff000000010000000000000000000000000000000000000000000000000000000000
```

## 8. Experiments (HMIEmu g30-high, own frames, each run under 290 s)

Client `ricx.py` (scratchpad, own encoder from the tables above) or `tools/ric_send` (this codec); the client
connects to the run's announced TCP port for 30502, `ric_create` + `ric_initialize`, then the steps. Pictures:
the run's `out/cluster.png` and `out/hud.png` copied every 5 s.

| Run | Sent | Answers | Pictures |
|---|---|---|---|
| r2 | text, road list (no description link), distance (unit 0, 1, 2), thresholds, list state with **state 1** and no current maneuver | all 0x00 | no guidance (dials, a service menu, fuel warning) |
| r3 | + description (arrow 0, road id 0), CCP 1250, list state **state 2**, current = description | all 0x00 | cluster and HUD: panel "250 km", no arrow, no road |
| r4 | description arrow 0..31 every 6.6 s, road list linked, distance text = id, unit = id mod 8 | all 0x00 | "Main Street", arrow per id, "N" + unit: table in section 6 |
| r5 | arrows 1, 14, 15, 32..58, unit 3 | all 0x00 | section 6 |
| r6 | **ric_codec_fw.c through tools/ric_send** `left 250` (road "Main Street"): 0003, 000E, 000A x3, 0009 x2, then distance part, after 40 s the cancel (0009 list state 0), after 30 s ric_dispose | all 0x00 (`tests/ric/proof_g30high_ric_send.txt`) | see below |

r6 pictures, kept in `tests/ric/`:

- `proof_g30high_left.png` (cluster, 45 s): speedometer 0 km/h, rev counter at READY, outside temperature
  +14.0 C, "Range --- km. Please refuel." at the bottom; in the lower right of the rev counter the navigation panel
  with "Main Street" on top and below it a white left-turn arrow (stem up, head pointing left) and "250 m".
- `proof_g30high_left_hud.png` (HUD, 45 s): "0 km/h", the fuel symbol, "Main Street", the same left arrow and
  "250 m".
- `proof_g30high_cancel.png` / `_hud.png` (65 s, after the cancel and before ric_dispose): the panel is gone from
  both; cluster shows only the dials and the fuel message, HUD only speed and the fuel symbol.

A crash of the emulator's TCP gateway (`someip_gw.py` "Bad file descriptor" after the client reconnected early)
spoiled one attempt of r4 and one of r5 (a bad id list in our plan); both were run again.

## 9. Not confirmed

- Meaning of the description's first u8 (sent 1 = valid; 0 was not tried), of the ManeuverDistance A byte and F
  double, of the ManeuverListState doubles and second u32, of the TextStruct u16 (language?).
- What guidance states other than 0, 1 and 2 do on a picture (3..8 read from code only; 6 also computes a step).
- Which picture set (G0/G1/G2 and the orange "donut") the guiding steps 0xA..0xE select: every picture here was
  at step 0xD (250 m between thresholds 1000 and 200). The threshold values themselves are ours, not BMW's.
- The meaning of arrow ids 30, 31, 32/33, 35/36, 42..51, 57 is read from the pictures only; the class choices for
  keep, merge and fork are our interpretation.
- Unit code 2 ("mls") versus 1 ("mi"): both miles; which markets use which is unknown.
- Lane guidance (0010): layout traced, codes not found; nothing is sent.
- Left-hand-traffic roundabout exits (`_Left` pictures) need a 000B element; not built.
- Only G30 High was run. G30 Mid layouts come from its firmware (the same FBX_35UP code), but no G30 Mid run was
  made (no G30 Mid set-up in `~/.hmiemu`, and the rules forbid installing one); rr-bo and supra-mid not tried.
- Cancel = list state 0 was seen on the emulated cluster; a real car's cluster may also expect ric_dispose later.
- A second client's ric_create while BMW's navigation holds its session: the emulated cluster answers with handle 0xC8 again and
  shows the second client's guidance (PIP_MODELS.md section 8, runs p4 and c1). What a real cluster does is not known: a G30 with
  a HUD (CarPlay through clusterhud 0.3.0) opened the session and then showed nothing, with no log yet.

What to check in a car: a left turn with road name and "250 m" in the cluster and the HUD; that a distance update
(distance + CCP only) moves the number without flicker; that the cancel clears it while BMW navigation is idle; the
guiding-step pictures as the distance falls through the thresholds; a roundabout exit; units on a car set to miles.

## 10. Sources and what was not used

Used:

- Cluster firmware run by HMIEmu: G30 Mid `appvas.bin` (all layouts, converters, HMI aggregators: addresses above)
  and G30 High `49800000.bin` (asset names, every experiment).
- HMIEmu docs/SOMEIP.md sections 3-4 (framing, method ids, session calls), docs/families/g30-high.md (coding note
  for navigation in both cluster and HUD), docs/INTERFACE.md (only its run / probe / ports parts), `hmiemu/someip_guidance.py`
  (only that the probe uses no extra CAN signals; it starts a writer that was not opened or run);
  MINIHU docs/CLUSTER_SOMEIP_IDS.md and CLUSTER_FIRMWARE.md (method ids, firmware layout).
- Own experiments r2..r6 with own frames.

Not used: SOMEIP.md section 5 has lines that came from NBT-AAD work (a picture-in-picture resource request, "model
0x22 double at byte 38", "000B bytes 35..38"); they were not used, and the ManeuverState layout here was derived
from the deserialiser [FW-Mid 0x269E07] alone. No file of the forbidden list (nbtevo-carplay-advanced kombi*,
rgkombi, cprestart, pip*, AGENTS.md 765-862, any kombi_host, HMIEmu guidance writer / run_guidance.sh /
pip_template.py, MINIHU idemu/kombi.py and its test, the "direction numbers" remarks, Supra-iDrive6-Android-Auto,
ftojke CarPlay-HUD, notes about them) was opened, run or captured.
