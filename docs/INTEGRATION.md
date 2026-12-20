# Integration guide

For the people who write apps for BMW / MINI / Toyota NBT Evo head units and want them to show something in the instrument cluster or the head-up display: a phone projection (CarPlay, Android Auto), a gauges app, a video source. You do not need to read the service's code; this file and `include/clusterhud.h` are the whole contract. Design background: `ARCHITECTURE.md`; the datagrams: `PROTOCOL.md`; what each car family can show: `FAMILIES.md`.

## What the service does for you

1. One process on the head unit, `clusterhud`, owns every output to the cluster and the HUD (MOST HUDTerminal, SOME/IP guidance, SOME/IP picture-in-picture). A cluster accepts one writer of each kind; two apps writing produce flicker and stale arrows. Your app does not write to the car any more.
2. You say *what* is going on and hand over *what it looks like*: guidance data (`struct chs_guidance`: the turn, the distance, the street), a drawing (`struct chs_drawing`: polygons and text lines in the area's own units), a picture, a video unit. The service draws nothing of its own and has no look switches: every shape, tone and effect is the app's.
3. The service fits it to the car that is there: it checks the drawing against the unit's box and limits, maps your tones to the unit's colours, encodes the text, splits what the unit cannot take in one piece and paces the calls. On units that draw guidance themselves (SOME/IP, G30) it takes your guidance data and sends it as the unit wants it; a picture-in-picture frame goes to a car with a video sink. A drawing that cannot be fitted is refused with the limit, never changed silently.
4. It decides who is shown where: BMW's own navigation and warnings always win and the service steps aside and comes back; among apps the user's order wins, urgency lifts you for a short time.
5. You ask `chs_caps()` / `chs_area_info()` / `chs_bitmap_probe()` what the car will give you right now (fitted, allowed by coding, available this moment) and size your content from the answer. You never need to know the car's name.
6. You get events (shown, pre-empted, resumed, factory output began or ended, service restarted) and the library resends your last state when the service restarts.
7. A crashed app costs nothing: after 3 s without a heartbeat (or at once when its process is gone) your areas are released and the next app is shown.
8. The user's switches (`order_*`, `off_<app>`, `standalone`, ...) are files, readable and writable by any app's settings menu through `chs_pref_get/set`.
9. The library is plain C99: one allocation (which holds the latest drawing of each area for the resend after a restart), no threads, no call blocks. It can be linked as `libclusterhud.so` or compiled into your own object.
10. On a computer the same service runs with a `null` back end that writes every call to a log, so your integration is testable without a car.

## Two ways to use it

### 1. The library (recommended)

Header: `include/clusterhud.h`. Either of:

- **Link `libclusterhud.so`** (made by `./build.sh` into `plugin/libclusterhud.so`; it carries its own hidden `__aeabi_mem*` helpers and links against `libc.so.3` only; the socket functions are looked up in `libsocket.so.3` at run time). Install it next to your own libraries and link or `dlopen` it. An app that `dlopen`s it carries no clusterhud code at all and stays as it was when the library or the service is missing (iDriveDeck's ShiftDeck worker, below). `make` builds the same library for the computer as `out/host/libclusterhud.so`, so such an app's host tests can load the real client.
- **Compile the client in** (what nbtevo-carplay-advanced does for its CarPlay adapter): these sources, nothing else, with `-Iinclude -Isrc/proto -Isrc/port`:

  ```
  src/client/*.c          the client (clusterhud_client.c, spawn.c)
  src/maneuver/maneuver.c chs_from_iap2, chs_from_android_auto, chs_from_androidx
  src/port/chs_aeabi.c    the hidden __aeabi_mem* copies the unit's libc lacks - link it ONCE per shared object
  ```

  The optional drawing helpers (below) are `src/draw` (`libclusterhud-draw.a`, built by `make` and by `./build.sh` into `plugin/`). On the target they reference `__aeabi_memcpy4`, so an object that links them needs `chs_aeabi.c` as well. The service never links them.

  If your object already defines `__aeabi_memcpy` and friends (a freestanding C++ part often does), drop `chs_aeabi.c` or use `--allow-multiple-definition`; exactly one set must remain.

For an EntryNav2 / Entry Evo app (Linux, hard-float), the same sources are compiled with `-DCHS_LINUX` and the target flags of `./build.sh entrynav2`, or `plugin/entrynav2/libclusterhud.so` is linked; the app process needs `/usr/local/lib` in its `LD_LIBRARY_PATH` (CARPLAY has it), which the library passes on to the service it starts.

Build rules for code that goes to the unit are in `BUILD_RULES.md` (no C++ runtime, no floating point, no division by a variable, no system headers: the client includes only `src/port/chs_port.h`).

### 2. The wire protocol

Anything that can send UDP to 127.0.0.1:42890 can be a client: one datagram is `struct chs_hdr` + one payload struct from `src/proto/chs_wire.h` and `include/clusterhud.h`. HELLO, a CLAIM, then GUIDANCE or DRAW; BEAT at least every 3 s; drawings, bitmaps and video travel through a shared file in `/dev/shmem`. Everything the library does is described in `PROTOCOL.md`. Choose this only when you cannot link C (a script, a Java or Go process); you then own the lease, the restart detection (a new `epoch` in every answer means: HELLO again, resend claims and state) and the shared-file handshake yourself.

## A minimal guidance client

Claims GUIDANCE on both displays and counts a left turn down. It sends guidance data only, which is all a unit that draws its own maneuver needs; the next section adds the drawing for units that take one. Compiled with `cc -std=c99 -Wall -Wextra -Werror -Iinclude` against this header.

```c
/* Minimal guidance client: a scripted left turn counting down. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "clusterhud.h"

static void claim_both(chs_t *c) {
  for (int d = 0; d < CHS_DISPLAYS; d++) {
    int rc = CHS_E_PENDING;
    for (int tries = 0; tries < 100 && rc == CHS_E_PENDING; tries++) {
      rc = chs_claim(c, (uint8_t)d, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE | CHS_KIND_DRAWING, 0);   /* any one of them is enough */
      if (rc == CHS_E_PENDING) { struct chs_event ev; chs_poll(c, &ev); usleep(20000); }
    }
    /* CHS_E_UNSUPPORTED: this car has no such display; NOT_ALLOWED / OFF: coding or the user says no. Not errors. */
    printf("claim display %d: %d\n", d, rc);
  }
}

int main(void) {
  chs_t *c = chs_open("myapp", CHS_ABI);          /* starts the service if none answers; never blocks */
  if (!c) return 1;
  claim_both(c);

  for (int dist = 500; dist >= 0; dist -= 25) {
    struct chs_guidance g;
    struct chs_event ev;
    memset(&g, 0, sizeof g);                       /* everything you do not know stays 0 / "" */
    g.state = CHS_NAV_ACTIVE;
    g.maneuver = CHS_MAN_TURN;
    g.direction = CHS_DIR_LEFT;
    g.raw_type = 0xFFFF;                           /* no source-specific number */
    g.index = 1;                                   /* change it when the maneuver changes */
    g.distance_m = (uint32_t)dist;
    g.dist_unit = CHS_UNIT_M;                      /* dist_text "" = let the service format distance_m */
    snprintf(g.road, sizeof g.road, "%s", "Main Street");
    chs_guidance(c, &g);                           /* latest state wins; repeating it is free */

    int n;
    while ((n = chs_poll(c, &ev)) > 0)             /* heartbeat + events: at least once a second */
      printf("event %d display %u area %u\n", ev.type, ev.display, ev.area);
    usleep(250000);
  }

  struct chs_guidance off;
  memset(&off, 0, sizeof off);
  off.state = CHS_NAV_INACTIVE;                    /* route over: the area goes to the next app */
  chs_guidance(c, &off);
  chs_close(c);                                    /* releases every claim */
  return 0;
}
```

Things to copy from it:

- `chs_claim` returns `CHS_E_PENDING` until the service has answered the first HELLO: poll and ask again. `CHS_E_UNSUPPORTED` / `NOT_ALLOWED` / `OFF` mean "this display will never show you" (no HUD fitted, coding forbids it, the user switched you off); that is a normal answer, not a failure. Before the car's capabilities are known the claim is accepted and a refusal arrives later as `CHS_EV_REFUSED`.
- Claim every display you could use; the service shows you where the car has one. On cars where guidance shows in the cluster or in the HUD, never both, it picks the one the car points at.
- Fill the whole struct from zero. `index` counts maneuvers (a new value means a new picture; the same value with a new distance only updates it). `raw_type` is your source's own number or `0xFFFF`.
- `dist_text` is optional: the number as your source words it (`"350"`, `"1.4"`) with `dist_unit`; leave both empty and the service formats `distance_m`.
- `chs_guidance` keeps only the latest state; send it when it changes and once a second as a keep-alive (the content goes stale when it is not refreshed). A state of `CHS_NAV_INACTIVE` clears the picture and gives the area away; send it when the route ends.

## What to send per unit kind

`chs_caps()` and `chs_area_info()` say which kinds the area takes (`installed` and `allowed` are bit sets of `CHS_KIND_*`). Send what the area wants, and send `chs_guidance` in every case:

| The area takes | Examples | You send |
|---|---|---|
| `CHS_KIND_DRAWING` | MINI / BMW MOST HUD and cluster (the units that take polygons and text lines) | `chs_guidance` (ranking) **and** `chs_draw()`: the arrow, lanes and text lines you made for this area. Claim with `CHS_KIND_DRAWING`. |
| `CHS_KIND_GUIDANCE` | G30 cluster and HUD, Supra (SOME/IP) | `chs_guidance` only. The unit draws its own maneuver; a `chs_draw()` there returns `CHS_E_UNSUPPORTED`. Claim with `CHS_KIND_GUIDANCE`. |
| `CHS_KIND_BITMAP` | HUD picture surfaces | `chs_bitmap()` pictures, see "Sizing a picture". |
| `CHS_KIND_VIDEO` | MAP on units with a video sink | `chs_video()` units. |

Guidance needs no claim to be sent: the service uses it to rank apps (a turn that is near outranks other content, whatever kind you claimed) and hands it to units that want it. A claim for the kinds you can send (`installed & (CHS_KIND_GUIDANCE | CHS_KIND_DRAWING)`) is what gets you the area.

A drawing is the whole picture of the area, in the area's own units (`chs_area_info.width x height`, origin top left), plus the text lines the unit has (`text_roles`). It stays until you replace it, remove it (`chs_draw(c, d, a, NULL)`), release the area, or the session ends. The service keeps one drawing per area and shows the newest; if the unit is still busy with the last, yours waits and replaces anything older. `CHS_E_BUSY` only means the shared file has not been read yet: send again at your next step. The library keeps your latest drawing of each area in memory and resends it when the service restarts.

A drawing the unit cannot take is refused, and `chs_last_limit()` names the limit: `CHS_E_TOO_BIG` (point outside the box: `CHS_LIM_X` / `CHS_LIM_Y`, too many polygons or points), `CHS_E_UNSUPPORTED` (a text role the area lacks, a shape the unit cannot draw even after splitting). The library checks structure and the limits it already knows before sending; the service checks the geometry against the unit and returns the refusal in the answer (and as `CHS_EV_REFUSED` when the call was accepted first). Nothing is clipped for you.

An area whose `width` and `height` are 0 takes text lines only (some SIDE areas): a drawing with polygons there is refused (`CHS_E_UNSUPPORTED`, limit `CHS_LIM_POLYS` 0), so write the text lines yourself (the helper's `chsd_widgets` lays out polygons and needs a size). A bar value other than `CHS_DRAW_NO_BAR` on an area with `info.bar == 0` is refused too; an empty text for a line the area lacks is ignored, a non-empty one is refused.

**Effects are yours.** Filling the arrow toward the turn, blinking, a changing bar: send the next drawing. `chs_area_info.refresh_ms` says how often it is worth doing; more is dropped. There is no look setting in the service to change.

**The helper library** (`include/clusterhud_draw.h`, `libclusterhud-draw.a`) is for apps without a renderer: `chsd_guidance()` makes the standard arrow, lanes, road, distance and unit for one guidance state, laid out for the area's box, point limits and text lines; `chsd_widgets()` lays gauges out (numbers into the text lines, bars and arcs as polygons). `chsd_guidance` does not shorten texts to `chs_area_info.text_chars`: keep road names within it yourself, or the unit's back end refuses the drawing (`CHS_E_TOO_BIG`, `CHS_LIM_TEXT`). `chsd_opts` has the effects an app may want (`progress`, `blink`, `bar`, lanes). Apps with their own look (nbtevo-carplay-advanced draws its own arrows) fill a `struct chs_drawing` themselves.

```c
/* One step of a guidance sender: data for every unit, a drawing where the unit takes one. */
#include <string.h>
#include "clusterhud.h"
#include "clusterhud_draw.h"

static struct chs_drawing g_dr;                    /* about 5 KB: keep it out of the stack of a small thread */

void step(chs_t *c, uint8_t display, const struct chs_guidance *g, const struct chs_area_info *info, int blink_phase) {
  chs_guidance(c, g);                              /* always: ranking, and the units that draw it themselves */
  if (info->installed & info->allowed & CHS_KIND_DRAWING) {
    struct chsd_opts o;
    memset(&o, 0, sizeof o);
    o.filled = (info->poly_flags & CHS_POLY_FILLED) ? 1 : 0;
    o.lanes = 1;
    o.bar = info->bar;
    o.blink = (uint8_t)blink_phase;                /* the app alternates it: the effect is the app's */
    if (chsd_guidance(g, info, &o, &g_dr) == CHS_OK) {
      int rc = chs_draw(c, display, CHS_AREA_GUIDANCE, &g_dr);
      if (rc == CHS_E_TOO_BIG || rc == CHS_E_UNSUPPORTED) {
        struct chs_limit lim;
        chs_last_limit(c, &lim);                   /* which limit, and the value */
      }
    }
  }
}
```

(`info` comes from `chs_area_info(c, display, CHS_AREA_GUIDANCE, &info)`, asked until it stops returning `CHS_E_PENDING`.) For a Maneuver that comes as androidx.car.app `Maneuver.TYPE_*` (0..50) use `chs_from_androidx(g, type, exit_angle, exit_number, side)`; like the other mappers it returns `CHS_E_ARG` for a number it does not know.

## A minimal gauge client

Two readings in the SIDE area of the HUD, laid out by the helper library and sent as a drawing.

```c
/* Minimal gauge client: two readings in the SIDE area of the HUD, as a drawing. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "clusterhud.h"
#include "clusterhud_draw.h"

static struct chs_drawing g_dr;

int main(void) {
  chs_t *c = chs_open("mygauge", CHS_ABI);
  if (!c) return 1;
  int rc = CHS_E_PENDING;
  for (int tries = 0; tries < 100 && rc == CHS_E_PENDING; tries++) {
    struct chs_event ev;
    rc = chs_claim(c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_DRAWING, 0);
    if (rc == CHS_E_PENDING) { chs_poll(c, &ev); usleep(20000); }
  }
  struct chs_area_info info;
  rc = CHS_E_PENDING;
  for (int tries = 0; tries < 100 && rc == CHS_E_PENDING; tries++) {
    struct chs_event ev;
    rc = chs_area_info(c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &info);
    if (rc == CHS_E_PENDING) { chs_poll(c, &ev); usleep(20000); }
  }
  if (rc != CHS_OK) { chs_close(c); return 1; }    /* no such area, or no service */

  for (int i = 0; i < 20; i++) {
    struct chsd_widget w[2];
    struct chs_event ev;
    memset(w, 0, sizeof w);
    w[0].style = CHSD_STYLE_NUMBER;                /* most important first */
    w[0].value = 85 + i % 10;                      /* scaled by 10^decimals */
    w[0].min = 40; w[0].max = 140;
    snprintf(w[0].label, sizeof w[0].label, "Oil");
    snprintf(w[0].unit, sizeof w[0].unit, "C");
    w[1].style = CHSD_STYLE_BAR;
    w[1].decimals = 1;                             /* tenths of a bar */
    w[1].value = i;
    w[1].max = 20;
    snprintf(w[1].label, sizeof w[1].label, "Boost");
    if (chsd_widgets(w, 2, &info, &g_dr) >= 0)     /* how many fitted, or a CHS_E_* */
      chs_draw(c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &g_dr);
    while (chs_poll(c, &ev) > 0) { }
    usleep(500000);
  }
  chs_draw(c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, NULL);   /* take it down */
  chs_close(c);
  return 0;
}
```

- `chsd_widgets` takes the widgets most important first and lays out as many as the area has room for (numbers and texts into its text lines, bars, arcs and series as polygons); it returns how many fitted.
- Values are integers scaled by `10^decimals` (`value = 235, decimals = 1` is 23.5).
- Staleness is yours: the service keeps a drawing until it is replaced, so when a reading is old, leave that widget out of the next drawing (or remove the drawing). A worker that dies is cleaned up by the lease: its areas go to the next app after 3 s.

## What can this car do?

Three questions, all cheap (answered from the library's copy once it has one; the first call returns `CHS_E_PENDING`):

| Call | Answers |
|---|---|
| `chs_caps(c, &caps)` | the whole car: `family`, per display `installed` / `allowed` / `available`, `transport`, `either_or`, panel size, per area the kinds (`CHS_KIND_*` bit sets) and who owns it now. Changes raise `CHS_EV_CAPS_CHANGED`; ask again. |
| `chs_area_info(c, display, area, &info)` | one area: the picture a drawing may use (`width` x `height`), the text lines it has (`text_roles`), whether there is a distance bar, where the unit's own arrow sits (`arrow`), lane pictures, polygon limits, fastest useful refresh, the colour palette (day and night). |
| `chs_bitmap_probe(c, display, area, &bi)` | everything needed to size a picture, see below. |

The three levels mean: `installed` the unit is fitted, `allowed` coding and the user's settings permit it, `available` it can be drawn this moment. `source` says whether a figure was `MEASURED` (the unit answered), taken from a `PROFILE`, or `GUESSED`.

**Sizing a picture.** `chs_bitmap_probe` gives the *nominal* box (at origin 0,0), the range of origins the unit takes (`x_min..x_max`, `y_min..y_max`; negative values are real: the MINI F5x HUD takes x down to -158) and the *extended* box, the largest visible one. The extended box covers other areas (`extended_covers`, a bit set of `1 << area`): to use it you claim with `CHS_CLAIM_EXTENDED` and send the bitmap with `CHS_BMP_EXTENDED`; the owners of the covered areas are pre-empted unless they rank higher (then you fall back to the nominal box). The first answer is the profile's figures at once; where the unit can be asked a measured answer follows and replaces them (ask again after a moment or on `CHS_EV_CAPS_CHANGED`). A picture outside the box or over a byte limit is never cropped: it is refused with `CHS_E_TOO_BIG` and `chs_last_limit()` names the limit.

```c
/* Sizing a picture: ask what the car takes, then fit. Returns 0 and fills *x, *y, *w, *h and *flags, or a CHS_E_* code. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <unistd.h>
#include "clusterhud.h"

int fit_picture(chs_t *c, uint8_t display, uint8_t area, unsigned want_w, unsigned want_h, int want_extended,
                int16_t *x, int16_t *y, uint16_t *w, uint16_t *h, uint8_t *flags) {
  struct chs_bitmap_info bi;
  int rc = CHS_E_PENDING;
  for (int tries = 0; tries < 100 && rc == CHS_E_PENDING; tries++) {   /* the first answer is the profile's, a measured one may follow */
    struct chs_event ev;
    rc = chs_bitmap_probe(c, display, area, &bi);
    if (rc == CHS_E_PENDING) { chs_poll(c, &ev); usleep(20000); }
  }
  if (rc != CHS_OK) return rc;
  if (!bi.supported) return CHS_E_UNSUPPORTED;

  struct chs_box box = bi.nominal;                 /* origin 0,0, covers only this area (bi.nominal_covers) */
  *flags = 0;
  if (want_extended && bi.extended.w > 0 && bi.extended.h > 0) {
    box = bi.extended;                             /* the largest visible box; x may be negative (e.g. -158) */
    *flags = CHS_BMP_EXTENDED;                     /* and the claim needs CHS_CLAIM_EXTENDED, bi.extended_covers says what it hides */
  }
  if (box.w == 0 || box.h == 0) return CHS_E_UNSUPPORTED;
  /* shrink to fit, keep the aspect ratio, never crop (integer arithmetic only) */
  unsigned fw = want_w, fh = want_h;
  if (fw > box.w) { fh = fh * box.w / fw; fw = box.w; }
  if (fh > box.h) { fw = fw * box.h / fh; fh = box.h; }
  if (fw == 0 || fh == 0) return CHS_E_TOO_BIG;
  /* centred in the box; the origin must stay inside x_min..x_max / y_min..y_max */
  int px = box.x + (int)(box.w - fw) / 2, py = box.y + (int)(box.h - fh) / 2;
  if (px < bi.x_min) px = bi.x_min;
  if (px > bi.x_max) px = bi.x_max;
  if (py < bi.y_min) py = bi.y_min;
  if (py > bi.y_max) py = bi.y_max;
  *x = (int16_t)px; *y = (int16_t)py; *w = (uint16_t)fw; *h = (uint16_t)fh;
  return CHS_OK;
}
```

Then send ARGB8888 pixels with `chs_bitmap(c, display, area, &(struct chs_bitmap){ .x = x, .y = y, .w = w, .h = h, .format = CHS_PIX_ARGB8888, .flags = flags, .pixels = rgba })`. `CHS_E_BUSY` only means the service has not read the previous picture from the shared file yet: drop this one and send whatever is newest at your next step, do not queue. While the unit is still sending an older picture the service takes yours anyway and keeps it as the one waiting (one waits, the newest replaces it, as with drawings); being busy is never reported as `REFUSED`. `bi.ms_per_picture` tells how often a picture can change; a car that takes 2 s per picture is not a video screen.

**Colours are yours to choose.** `chs_bitmap.colours` (2..255) asks the service to median-cut the picture to that many colours before it codes it; 0 (or 1) sends the colours as given, converted to the unit's `native_format` (ARGB1555 keeps 32768; on a 6WB's ABGR8888 the service keeps 4096 by default, 4 bits a channel, pref `bmp_bits`, and smooths flat areas first, pref `bmp_smooth`). A count cuts 6WB pictures the same way as MINI ones since 0.5.11. Fewer colours make a smaller C05 on flat pictures but band smooth ones (the MINI F5x HUD, car 2026-12-09: a 248 x 116 map took about the same time in 8, 64, 128 colours and uncut, and 8 banded), so ask for a cut only for flat pictures, or cut yourself when you need a palette kept between pictures (as the CarPlay plugin's HUD map does) and send 0. A tester's pref `bmp_colours` overrides what you ask; `bi.colours` then says to how many (0: nothing forced, your count applies). The field was `reserved` up to 0.5.6, when the MINI profiles cut every picture to 8 colours; a client that zeroes the struct sends 0 there.

## Priority

For every display and area the service decides, in this order (details: `ARCHITECTURE.md`, "Priority rule"):

1. **Factory.** While BMW's own output holds a display (its navigation, a warning) no app is shown there; you get `CHS_EV_FACTORY` (detail 1 begin, 0 end) and `RESUMED` afterwards. Nothing you do overrides it.
2. **Urgency.** `CRITICAL` beats everything but factory (and may take areas that share a surface with yours), `HIGH` wins its own area.
3. **The user's order**, `order_<display>_<area>` = app ids, most important first; listed apps beat unlisted ones. This is why `app_id` must be the same short lower-case name in every release.
4. **Most recent.** Among equals the claim that most recently became fresh wins.

Urgency is for events that cannot wait, not for staying on screen. Set it with `g.urgent` / `d.urgent` (the drawing's) for as long as that state is fresh, or with `chs_urgent(c, display, area, level, ms)`. Limits applied by the service: at most 15 s per lift and then a cool-down of the same length, the user can switch it off per app (`urgent_off_<app>`), it never beats factory. Guidance whose maneuver is inside the family's near distance (300 m) counts as `HIGH` by itself: a navigation app does not need to ask. A claim that is not shown now is kept and shown when its turn comes; `CHS_EV_PREEMPTED` names who took the area (`ev.app`; `"bmw"` for factory covering).

## Lifecycle rules

- **`chs_open`** never blocks. If nothing answers on 127.0.0.1:42890 the library starts the service once (from `$CLUSTERHUD_HOME`, default `/var/opt/hmi/data/rw/clusterhud`) and keeps trying; the service exits by itself 60 s after its last session.
- **The service holds none of your descriptors**: the library starts it with stdin, stdout and stderr only (on the unit `spawn()` with a descriptor map, on a computer the child closes the rest), so your sockets and lock ports stay yours alone.
- **Emulators**: a MOST bridge that drops long messages (IDEmu's master mode loses MOST messages of 497 bytes and more on channel 25) needs the service preference `bmp_seg_max` (e.g. `400`), which holds every C05 picture segment to that many bytes; see `ARCHITECTURE.md` and `FAMILIES.md`. A car needs nothing.
- **Poll at least once a second** (`chs_poll`; or wait on `chs_fd()`). It receives answers and events, sends the heartbeat and resends your state after a restart. Three seconds of silence release all your areas.
- **Events**: `OWNED` (shown), `PREEMPTED` (someone else took it, your state is kept), `RESUMED`, `FACTORY`, `CAPS_CHANGED` (ask `chs_caps` again; the library also asks anew for every area description you have asked for - it comes for a description that changed while the caps stayed, a measurement that came late, just as for the caps), `RESTARTED` (service came back; the library already resent your claims and latest content), `BITMAP_FREE` (0.5.14: the picture stream of the area has ended, so the next `chs_bitmap` is not answered `CHS_E_BUSY`; send the next picture on it instead of on a timer, keep a timer as the fallback for older services), `REFUSED` (a content call was refused after it was acknowledged; `detail` is `-(CHS_E_*)`). An app that does not care can ignore all of them; log them, it is the best debugging tool there is.
- **Service restart** costs you nothing: new `epoch`, the library says HELLO again and resends. Do not re-send anything yourself on `RESTARTED`.
- **No service** (not installed, could not start): calls return `CHS_E_NOSVC`. A well-behaved client stops trying after a while (the CarPlay adapter gives up after 10 s) and does not block anything else it does.
- **Your own drawing as a fallback**: only an app that still carries its own writer needs this, and it may use it **only when the user's `standalone` switch is set** (`chs_pref_get(c, "standalone", buf, sizeof buf)` returns a non-empty value): then the service owns nothing and answers capability questions only. With the service running and `standalone` unset, an app that also draws itself is a second writer, which is exactly what this service exists to prevent. Never switch `standalone` on from an app on your own initiative.
- **Ending**: send `CHS_NAV_INACTIVE` / remove your drawings (`chs_draw(c, d, a, NULL)`), then `chs_close` (it releases every claim). Crashing is also fine.

## Threading and runtime constraints

- Plain C99, no C++ in the library, no threads started by it, no callbacks, no floating point, no division by a variable.
- **No call blocks.** Questions return `CHS_E_PENDING` until answered; sockets are non-blocking; files are small and local.
- **One allocation**, in `chs_open`; nothing after it.
- A `chs_t` is not thread-safe: use one session from one thread, or serialise the calls yourself. A worker thread of your own (as the CarPlay adapter has, 250 ms cycle) is the usual shape; keep its priority at or below your other threads', since the library calls are quick but never wait for anything.
- Content calls keep only the latest state; sending the same thing twice is free; sending faster than the display can draw drops the older drawing. `chs_area_info().refresh_ms` is the fastest useful update.
- Strings are UTF-8 and are cut at a character boundary by the library. All structs are also the wire payload: fixed width, little endian, naturally aligned.

## How each kind of app hooks in

### A phone projection daemon with its own maneuver struct

Examples of the kind: an Android Auto or CarPlay projection process that already decodes the phone's turn-by-turn data into some struct of its own. Add a mapping function and call it whenever the phone sends something, plus a once-a-second keep-alive:

| Your field | `struct chs_guidance` |
|---|---|
| phone's turn type | `chs_from_android_auto(g, type, exit_angle, exit_number, side)` or `chs_from_iap2(g, type, exit_angle, side)`: fills `maneuver`, `direction`, `sharpness`, `junction`, `exit_number`, `raw_type`, `source`, `side`, `angle`. Returns `CHS_E_ARG` for a type it does not know (then `maneuver` is `CHS_MAN_NONE`; the distance and street still show). |
| exit angle (degrees, right positive) | the angle argument; also decides left/right where the type itself does not say |
| driving side | `side`: 0 right-hand traffic, 1 left-hand |
| roundabout exit number | `exit_number` (Android Auto: the argument; iAP2 types 28..46 carry it) |
| junction roads | `angles[]`, `n_angles` (degrees, at most 8) |
| distance to the maneuver | `distance_m`; `dist_text` + `dist_unit` if the phone words it itself |
| length of this step | `step_m` (drives a distance bar; 0 unknown) |
| distance / time to destination | `dest_m`, `dest_s` |
| street after the maneuver / street now | `road` / `now_road` |
| lanes | `lanes[i].shapes` = the `CHS_LANE_*` arrows drawn in lane i, `take` = the arrow to follow, 0 if the lane is not for the route; `n_lanes` (at most 8, left to right) |
| route state | `state`: `ACTIVE`, `REROUTING`, `ARRIVED`, `INACTIVE` |
| a new maneuver | `index` (your own counter) |

Android Auto example:

```c
/* A phone projection daemon with its own maneuver struct: map it, then chs_guidance(). */
#include <stdint.h>
#include <string.h>
#include "clusterhud.h"

struct my_maneuver {                                /* what the daemon has decoded from the phone */
  int aa_type;                                      /* Android Auto NavigationNextTurnType */
  int exit_angle_deg;                               /* + right, - left; 0 if unknown */
  int roundabout_exit;                              /* 1.. or 0 */
  int distance_m;
  const char *street;
  int right_hand_traffic;
};

void push_guidance(chs_t *c, const struct my_maneuver *m, uint32_t counter) {
  struct chs_guidance g;
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE;
  g.raw_type = 0xFFFF;
  if (chs_from_android_auto(&g, (uint16_t)m->aa_type, (int16_t)m->exit_angle_deg, (uint8_t)m->roundabout_exit,
                            (uint8_t)(m->right_hand_traffic ? 0 : 1)) != CHS_OK) {
    /* a type the table does not know: g.maneuver is CHS_MAN_NONE, the distance and street are still shown */
  }
  g.index = counter;                                /* counts maneuvers, not messages */
  g.distance_m = (uint32_t)m->distance_m;
  g.dist_unit = CHS_UNIT_M;
  strncpy(g.road, m->street, sizeof g.road - 1);
  chs_guidance(c, &g);
}
```

Keep the phone's own hold states (loading, locating) out of the service: send the last maneuver again, as it was. Keep a gap of a few seconds between "no route" from the phone and `CHS_NAV_INACTIVE`: phones reset their state between a reroute and the new route. The CarPlay adapter in `nbtevo-carplay-advanced` (`src/rgchs.c`) is a complete worked example, including lane angle ranges.

### An HMI plugin on a MOST unit (factory signs)

A plugin inside the HMI process (HmiMain3D) that has a DSI client of the MOST service sees every HUDTerminal message, the service's own client only those addressed to it. Such a plugin should forward what tells the service that BMW's own output is on (`SEEN`, `PROTOCOL.md` "Factory signs"): no session, no library, one datagram of up to 8 records to 127.0.0.1:42890, never answered. Build the datagram field by field (little endian) and send it with `MSG_DONTWAIT` from wherever the messages arrive; do not wait for anything. Forward only while the service is the MOST sender: a plugin that draws on MOST itself is the second writer this service exists to prevent. nbtevo-carplay-advanced's `src/hudseen.h` is a complete one (about 200 lines, with its rate limit and tests).

### A gauges app with worker processes

- **One session per process.** A session is (address, app id); a library instance should live in the process that owns the drawing. If several worker processes each read a sensor, the simplest design is one small aggregator that owns the session and receives the readings (a pipe, shared memory, a local socket); the alternative is one session per worker with its own app id (`"deck-oil"`), which the user can then order and switch off separately. At most 8 sessions exist.
- **One drawing per area, made by one process.** `chs_draw` replaces the whole picture, so the aggregator builds it (`chsd_widgets` over every reading, most important first) and sends it when a reading changes. A reading that has not been refreshed within two to three times the sensor's period is left out of the next drawing: a frozen sensor shows nothing instead of a wrong number. If every worker has its own session (and app id) each sends its own drawing, and the user's order decides which is shown.
- Each process polls its own session at least once a second, even when it has nothing to send.
- Claim `CHS_AREA_SIDE` with `CHS_KIND_DRAWING` on the displays you want; on a unit that takes no drawings the claim is refused (`CHS_E_UNSUPPORTED`) and you show nothing there. On cars where SIDE and MAP are the same surface (`area.shares`) a picture and a drawing exclude each other.
- Take the drawing down with `chs_draw(c, display, area, NULL)` when you stop measuring.

#### Example: iDriveDeck ShiftDeck

iDriveDeck's ShiftDeck (a fork, branch `clusterhud-shiftdeck`: `source/native/src/workers/shift_hud.c`, `shift_strip.c`, `shift_light.c`, `shift_gear.c`, `source/native/src/common/clusterhud_bind.c`, `source/docs/CLUSTERHUD.md`) is a gauges client that draws its own picture and sends it through the bitmap path; it has no MOST writer of its own:

- The worker process that reads RPM and speed from the DME is the one session (`"shiftdeck"`). The HMI plugin only starts it, with a switch, so the other users of the same worker (LaunchDeck) never open a session.
- It asks `chs_caps` and claims, with `CHS_KIND_BITMAP`, the HUD's `SIDE` area if it takes pictures, else the HUD's `MAP`; on `mini-digital`, whose only picture surface is the cluster's junction view, the cluster's `MAP`. A car with no picture surface gets nothing.
- One picture: gear, shift bar and RPM figure on black, 248 x 72 where the box from `chs_bitmap_probe` takes it, 356 x 96 on the MINI digital cluster, centred in the nominal box. It has at most 8 colours of its own and asks no cut (`colours` 0); the service encodes it (0x83 rle16 on the MINI units, blue first on the digital cluster). `tests/render/test_shiftdeck_c05.c` checks the 0x83 bytes against HMIEmu's `hudterm.rle16` of the same picture.
- Pacing: no timer. It keeps only the newest state (RPM in 100 RPM steps, gear, colour, bar) and calls `chs_bitmap` every loop (about 20 ms) when the state differs from the last picture the service took; `CHS_E_BUSY` means the previous picture is still going out, and the next try carries whatever is newest then. The same picture is never sent twice. A reading older than 750 ms takes the picture down (`pixels = NULL`), as does the end of the run, followed by `chs_close`.
- It runs only when `$CLUSTERHUD_HOME/libclusterhud-svc.so` exists. It opens `libclusterhud.so` with `dlopen` (its own plugin folder, then the service home), resolves the eight functions it uses, and gives up for the run when the service has not answered within 10 s.
- Its host tests run the worker against `out/host/libclusterhud.so`, the real service and the `null` back end: with `CHS_NULL_FAMILY=mini-f5x-hud` the log shows `show_bitmap d=1 a=1 ... w=248 h=72`, with `mini-digital` `show_bitmap d=0 a=2 ... w=356 h=96`, then `clear` when the worker ends. Not run on a head unit yet.
- iDriveDeck's desktop installer puts the service in only when the user ticks its head-up display option (off by default), and follows the install rule below with one addition: `users/shiftdeck` holds the version it put in, and uninstalling removes the service only when no other app is registered and that version is still the installed one.

### A video source

```c
/* One H.264 access unit into the MAP area; drop to the next keyframe when the service is still busy. */
#include <stdint.h>
#include "clusterhud.h"

static int g_waiting_for_key = 1;

/* returns 1 when the unit was handed over, 0 when it was dropped */
int send_unit(chs_t *c, uint8_t display, const void *data, uint32_t bytes, uint32_t pts_ms, int keyframe, uint16_t w, uint16_t h) {
  struct chs_video v;
  if (g_waiting_for_key && !keyframe) return 0;     /* never start (or restart) in the middle of a GOP */
  v.codec = CHS_CODEC_H264_ANNEXB;
  v.flags = keyframe ? CHS_VID_KEYFRAME : 0;
  v.w = w; v.h = h; v.reserved = 0;
  v.pts_ms = pts_ms; v.bytes = bytes; v.data = data;
  int rc = chs_video(c, display, CHS_AREA_MAP, &v);
  if (rc == CHS_E_BUSY) { g_waiting_for_key = 1; return 0; }   /* do not queue: skip up to the next keyframe */
  if (rc == CHS_OK || rc == CHS_E_PENDING) { g_waiting_for_key = 0; return 1; }
  return 0;
}
```

- Claim `CHS_AREA_MAP` with `CHS_KIND_VIDEO` and ask `chs_bitmap_probe` first: `video` says 0 none, 1 a real video sink (the car decodes), 2 paced bitmaps (one picture every second or two); `video_codecs`, `video_decode` and `video_w`/`video_h` say what to send (`CHS_CODEC_H264_ANNEXB` or `_AVCC`; `RAW_BGRA` when the service does not decode). Send the size the sink asks for.
- One access unit per call; the first unit of a stream is a keyframe, preceded by a unit flagged `CHS_VID_CONFIG` if you send parameter sets separately. End the stream with `CHS_VID_END` to release the sink.
- `CHS_E_BUSY` means the service has not taken the previous unit yet: never queue, drop frames up to the next keyframe (the listing does). On a car that shows paced bitmaps the service takes a unit now and then; sending at full frame rate only wastes your time.
- Bulk data travels in a shared file in `/dev/shmem` (`PROTOCOL.md`, "Shared files"); the library does it for you.

### An overlay (a picture over another app's)

An app whose picture should go over whatever the area shows (a badge, a marker) instead of taking the area claims it as an overlay. The
service makes one picture of the owner's (the **base**) and the overlays and sends that; the base app changes nothing.

```c
/* claim MAP as an overlay when the service can draw overlays, else as an ordinary claim */
struct chs_caps k;
uint32_t fl = 0;
if (chs_caps(c, &k) == CHS_OK && (k.features & CHS_FEAT_OVERLAY))
  fl = CHS_CLAIM_OVERLAY | CHS_CLAIM_ALONE | CHS_CLAIM_Z(1);   /* ALONE: shown by itself when nothing is under it */
chs_claim(c, CHS_DISPLAY_HUD, CHS_AREA_MAP, CHS_KIND_BITMAP, fl);

/* where to draw: the canvas is the box the picture is placed against and cut to */
struct chs_overlay_info oi;
if (chs_overlay_info(c, CHS_DISPLAY_HUD, CHS_AREA_MAP, &oi) == CHS_OK) {
  /* oi.canvas: the base's picture box (on the MINI F5x HUD over the CarPlay map: -158, 0, 410 x 119), or the nominal box alone */
}
```

- An overlay sends pictures with `chs_bitmap` as any app, in display coordinates, with transparent pixels where the base should show;
  `CHS_BMP_FROM_RIGHT` / `CHS_BMP_FROM_BOTTOM` place it from the canvas's right / bottom edge. Only bitmaps; no `CHS_CLAIM_EXTENDED`.
- Events carry `CHS_EVD_OVERLAY` in `detail` (`PROTOCOL.md`). A PREEMPTED with it means hidden for now (the base refuses overlays,
  is urgent, the user switched it off, too many overlays): keep sending at your pace, the service shows the newest picture again by
  itself. On CAPS_CHANGED with it, read `chs_overlay_info` again: the canvas moved.
- `CHS_CLAIM_Z(n)`: among overlays a higher z is on top, after urgency and the user's `order_<display>_overlay`. A base app that must
  stay plain claims with `CHS_CLAIM_NO_OVERLAY`; the user can do the same per app with `overlay_off_<app>`.
- A service without `CHS_FEAT_OVERLAY` (older, or without the buffer) has no overlays: the listing then falls back to the ordinary
  claim, which competes for the area as before.

## Shipping the service with your app

The service is not installed on its own: every app that uses it ships it, and its installer puts it in. The rule is "Installing the service (rule for every app's installer)" at the end of `docs/ARCHITECTURE.md`; this section is the short form with an example.

Copy these two files from `plugin/` of a clusterhud build into your package, prebuilt:

- `libclusterhud-svc.so` (the same file for every app and every family)
- `clusterhud.version` (one line, `major.minor.patch`, written by `build.sh` from `VERSION`)

On the unit, with `H=${CLUSTERHUD_HOME:-/var/opt/hmi/data/rw/clusterhud}` on the node where your client runs, and `APP` your app id (the string you give `chs_open`). Plain POSIX sh that also runs under the unit's ksh; the version numbers are checked to be digits before any arithmetic:

```
chs_num() { case "$1" in 0) return 0 ;; ''|*[!0-9]*|0*|??????????*) return 1 ;; esac; }   # 0, or no leading zero, at most 9 digits
chs_split() {                                    # chs_split x.y.z -> V1 V2 V3; fails on anything else
  case "$1" in *.*.*) ;; *) return 1 ;; esac
  V1=${1%%.*}; r=${1#*.}; V2=${r%%.*}; V3=${r#*.}
  case "$V3" in *.*) return 1 ;; esac
  chs_num "$V1" && chs_num "$V2" && chs_num "$V3"
}
chs_older() {                                    # chs_older <installed> <shipped>: true when installed is lower or unreadable
  chs_split "$2" || return 1                     # a shipped version that is not x.y.z replaces nothing
  S1=$V1; S2=$V2; S3=$V3
  chs_split "$1" || return 0
  if [ "$V1" -ne "$S1" ]; then [ "$V1" -lt "$S1" ]; return; fi
  if [ "$V2" -ne "$S2" ]; then [ "$V2" -lt "$S2" ]; return; fi
  [ "$V3" -lt "$S3" ]
}
chs_stop() {                                     # stop a running service; true when none runs any more
  f=${CHS_SHM_DIR:-/dev/shmem}/clusterhud-pid     # the service writes its pid there (decimal) and removes it when it ends
  [ -f "$f" ] || return 0
  read -r pid < "$f" || return 0
  chs_num "$pid" && [ "$pid" -gt 0 ] || return 0
  kill -0 "$pid" 2>/dev/null || return 0         # a stale file: nothing runs under that number
  if [ -r "/proc/$pid/exefile" ]; then             # QNX: only the /bin/cat host process is the service
    exe=$(cat "/proc/$pid/exefile" 2>/dev/null)
    [ "$exe" = /bin/cat ] || return 0             # the number belongs to another program now: leave it alone
  fi
  kill -TERM "$pid" 2>/dev/null                    # it clears what it has on screen, removes the file and ends
  n=0; while [ $n -lt 5 ] && kill -0 "$pid" 2>/dev/null; do sleep 1; n=$((n + 1)); done
  ! kill -0 "$pid" 2>/dev/null
}

# install
mkdir -p "$H/prefs" "$H/users" || exit 1
: > "$H/users/$APP"
have=; [ -f "$H/version" ] && read -r have < "$H/version"
read -r new < "$PKG/clusterhud.version"
if [ ! -f "$H/libclusterhud-svc.so" ] || chs_older "$have" "$new"; then
  cp "$PKG/libclusterhud-svc.so" "$H/libclusterhud-svc.so.new" && mv "$H/libclusterhud-svc.so.new" "$H/libclusterhud-svc.so" &&
    echo "$new" > "$H/version" || exit 1
  # a running service is the old one: stop it, and the next client call starts the new one
  chs_stop || echo "clusterhud: the old service still runs; a reboot starts the new one"
fi

# uninstall
rm -f "$H/users/$APP"
if [ -d "$H/users" ] && [ -z "$(ls "$H/users")" ]; then
  chs_stop || echo "clusterhud: the service still runs; it ends at the next reboot"
  rm -rf "$H"
fi
```

`prefs/` is the user's and is never touched by an install. An installed version that is newer than the one you ship stays (never a downgrade). A status output shows `$H/version` and `ls $H/users`.

## Testing on a computer

```
make                                          # in the clusterhud checkout: out/host/clusterhud-svc, libclusterhud.a, libclusterhud-draw.a, tools
export CHS_PORT=42999 CHS_SHM_DIR=/tmp/chs CLUSTERHUD_HOME=/tmp/chs-home; mkdir -p $CHS_SHM_DIR
out/host/clusterhud-svc &
./myapp                                       # compiled against include/clusterhud.h, linked with out/host/libclusterhud.a
cat $CHS_SHM_DIR/clusterhud-null.log          # every call the service would have made to the car
```

An app that `dlopen`s the library points its loader at `out/host/libclusterhud.so` instead of linking `libclusterhud.a` (`tests/shared/run.sh` does this). Use a free port of your own (never the default 42890 in tests) and temporary directories. `CHS_NULL_FAMILY` plays another car (`mini-f5x-hud` takes drawings, `g30-high` takes guidance data only, `bmw-6wb`, ...; the log shows `show_drawing` or `show_guidance` accordingly), and the file `$CHS_SHM_DIR/clusterhud-null-factory` (`cluster`, `hud`, `both`) plays BMW's own output, so you can see your app being pre-empted and resumed. `tools/demo_nav.c` (guidance data and a `chsd_guidance` drawing) and `tools/demo_gauge.c` (a `chsd_widgets` drawing) are longer examples that take the same steps; link them as in the Makefile (`libclusterhud-draw.a`, then `libclusterhud.a`, with the C++ driver).

## A complete adapter to read

`nbtevo-carplay-advanced`, branch `clusterhud-client`, `src/rgchs.c` (listed in `adapters/README.md`): CarPlay's iAP2 route guidance mapped to `struct chs_guidance` with the client compiled into a preloaded library of mm-ipod.
