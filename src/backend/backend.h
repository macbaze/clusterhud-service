/* backend.h - what the service core asks of a transport, and the per-family
 * data a transport works from. Contract file (docs/ARCHITECTURE.md).
 *
 * A back end talks to one transport (MOST HUDTerminal, SOME/IP guidance,
 * SOME/IP picture-in-picture, or nothing). The core calls it from one thread
 * only. No function may block longer than a few milliseconds: long work is
 * split over tick() calls.
 */
#ifndef CHS_BACKEND_H
#define CHS_BACKEND_H

#include "clusterhud.h"

/* ---- family profile: data only, generated from docs/FAMILIES.md --------- */

struct chs_profile_bitmap {
  uint8_t  supported, native_format, colours, transparency; /* colours: a cut for pictures whose client asks none, 0 = none
                                                              * (every profile since 0.5.9: chs_bitmap.colours decides, pref
                                                              * bmp_colours overrides both) */
  uint8_t  replaces, most_tx, slots, nominal_covers;
  uint8_t  extended_covers, c05_format;
  uint16_t rgb_bits;           /* format 0x81: bits kept of each channel, 0xRGB (0x444 = 4096 colours), when no count is asked;
                                * 0 = all 8 (the switch bmp_bits overrides it) */
  uint32_t surface;            /* MOST handle or SOME/IP resource the picture goes to, 0 = learnt */
  struct chs_box nominal;
  int16_t  x_min, y_min, x_max, y_max;
  struct chs_box extended;
  uint32_t max_segment_bytes, max_picture_bytes;
  uint32_t max_segment_ctrl_bytes; /* per call when bitmaps fall back to the control channel, 0 = same */
  uint32_t max_segment_high_bytes; /* per C05 call on MOST High (types 1..3), 0 = 2002, at most MOST_SEG_HIGH_MAX (57344) */
  uint16_t video_w, video_h;
  uint8_t  video, video_codecs, video_decode;
  uint8_t  smooth;             /* format 0x81 with a fixed cut: Lee's sigma filter before it, stray pixels joined after (0.5.12;
                                * render/c05.c); 0 = off (the switch bmp_smooth overrides it) */
};

struct chs_profile_area {
  uint8_t  kinds;              /* what the fitted unit can show here */
  uint8_t  shares;             /* areas on this display it excludes */
  uint8_t  text_slots, text_chars;
  uint8_t  text_roles;         /* bit set (1 << CHS_TEXT_*): text lines a drawing may fill here */
  uint8_t  bar;                /* 1: the unit shows chs_drawing.bar in this area */
  uint8_t  lanes, poly_flags;
  uint16_t poly_points_batch;  /* points per polygon in a type 4 batch */
  uint16_t poly_points_ctrl;   /* ... on the control channel */
  uint16_t poly_count, refresh_ms;
  struct chs_box box;          /* MOST: where BMW's own arrow sits inside buf_w x buf_h; others: drawing box */
  uint16_t buf_w, buf_h;       /* MOST: the whole picture buffer a drawing may use; 0 = measured, until then the box's far corner */
  uint8_t  src;                /* CHS_SRC_* of box / buf_w / buf_h: 0 = CHS_SRC_PROFILE, CHS_SRC_GUESSED for a documented guess */
  uint8_t  reserved4[3];
  struct chs_profile_bitmap bmp;
};

/* Handles a terminal has when nothing was learnt from BMW's navigation and no
 * kept map exists. 0 = none / must be learnt. */
struct chs_profile_handles {
  uint16_t frame, street, dist, unit;   /* GUIDANCE frame and its three texts */
  uint16_t buf_a, buf_b;                /* the two picture buffers */
  uint16_t bar[2];                      /* distance / compact bars to hide or set */
  uint16_t frame2, frame3;              /* further frames (layer order in FAMILIES.md) */
  uint16_t junction[2];                 /* junction-view surfaces (SIDE / MAP) */
  uint16_t frame3_text[2];              /* texts of frame 3 */
  uint16_t side_text[4];                /* further text handles (none known yet) */
};

struct chs_profile_display {
  uint8_t  transport;          /* CHS_TRANSPORT_* */
  uint8_t  most_inst;          /* HUDTerminal instance (0x00 / 0x02), 0xFF n/a */
  uint8_t  most_tx;            /* default 4 */
  uint8_t  most_tx_fallback;   /* 0: control channel with ack pacing */
  uint16_t pace_ms;            /* gap between control-channel calls */
  uint16_t width, height;
  uint8_t  either_or;          /* guidance on this display or the other */
  uint8_t  text_coding;        /* 0 UTF-16BE, 1 ISO-8859-15, 2 UTF-8 */
  uint8_t  colours;            /* entries of palette_day / palette_night that are known (docs/HUD_COLOURS.md), 0 none */
  uint8_t  tone_day[3];        /* palette index each CHS_TONE_* is drawn in by day ... */
  uint8_t  tone_night[3];      /* ... and at night or while day / night is not known */
  uint8_t  palette_src;        /* CHS_SRC_* of the palette: GUESSED where coding the head unit cannot read picks the table */
  uint8_t  near_m_div10;       /* maneuver closer than this x10 m lifts guidance to HIGH */
  uint8_t  reserved[3];
  uint32_t palette_day[12], palette_night[12]; /* 0x00RRGGBB per unit colour index (index = chs_draw_poly.colour - 1) */
  struct chs_profile_handles handles;
  struct chs_profile_area area[CHS_AREAS];
};

struct chs_profile {
  char     family[24];
  uint32_t quirks;             /* CHS_QUIRK_* */
  struct chs_profile_display display[CHS_DISPLAYS];
};

#define CHS_QUIRK_POLY_FIRST_POINT 0x0001u /* drop points on a straight line before sending (MINI digital freeze) */
#define CHS_QUIRK_NO_TX0           0x0002u /* type 0 is refused: no fallback below type 4 */
#define CHS_QUIRK_BATCH_NO_C05     0x0004u /* 0x300 batch refuses C05: bitmaps go type 1 or control channel */
#define CHS_QUIRK_DOUBLE_ANSWER    0x0008u /* every SOME/IP request is answered twice (Supra) */
#define CHS_QUIRK_KIND2_GREY       0x0010u /* polygon kind 2 is always grey: use kind 3 (6WB) */
/* 0x0020 was CHS_QUIRK_NEEDS_SETVIS (6WB, SetVisibility as well as the buffer swap): removed in 0.5.11, the swap shows the plane */
#define CHS_QUIRK_NO_BAR           0x0040u /* distance bar accepted but shows nothing (F54) */
#define CHS_QUIRK_TEXT_FIRST       0x0080u /* frames 11-13 layout */
#define CHS_QUIRK_C05_BGR          0x0100u /* C05 0x83 pictures show red and blue swapped: sent blue first (MINI digital) */
#define CHS_QUIRK_FRAMES_EXCL      0x0400u /* the guidance frame and the junction view (MAP) never show together: the map wins while up (MINI digital) */
#define CHS_QUIRK_KOMBI_NAV        0x0200u /* the cluster shows pictures only with its navigation view selected: E0/0 702 Set 0x0400 first (MINI digital) */

const struct chs_profile *chs_profile_find(const char *family); /* NULL if unknown */
const struct chs_profile *chs_profile_generic(uint8_t transport);
unsigned chs_profile_count(void);
const struct chs_profile *chs_profile_at(unsigned i);

/* ---- what the core gives a back end ------------------------------------- */

struct chs_env {
  uint32_t (*now_ms)(void);
  void     (*log)(int level, const char *fmt, ...);          /* 0 error, 1 info, 2 debug */
  int      (*pref)(const char *key, char *value, uint32_t n); /* 0 if set */
  /* Tells the core that capabilities, the factory flag or night changed. */
  void     (*changed)(void *core, uint32_t what);
  void     *core;
};
#define CHS_CHG_CAPS    0x01u
#define CHS_CHG_FACTORY 0x02u
#define CHS_CHG_NIGHT   0x04u
#define CHS_CHG_PROBE   0x08u /* a measured bitmap figure came in */

/* A decoded or app-supplied picture, always ARGB8888 rows top to bottom. */
/* colours: the client's chs_bitmap.colours, 2..255 = cut to that many before coding, 0 / 1 = as given */
struct chs_picture { int16_t x, y; uint16_t w, h; uint32_t stride; const uint32_t *argb; uint8_t flags, slot, colours; };

/* A MOST message another process saw (CHS_M_SEEN, docs/PROTOCOL.md "Factory signs"): addresses, FBlock, instance, function,
 * op, the first n bytes of its data, the whole data's length and its FNV-1a hash. */
struct chs_seen { uint16_t src, dst; uint8_t fb, inst, op, reserved; uint16_t fkt, n; uint32_t full, hash; const uint8_t *d; };

/* ---- the interface ------------------------------------------------------ */

struct chs_backend {
  const char *name; /* "most-hudterm", "someip-ric", "someip-pip", "null" */

  /* Looks for its transport. Returns 0 and a context when the transport is
   * there (even if no display is up yet), <0 when this car has none. */
  int  (*open)(const struct chs_env *env, void **ctx);
  void (*close)(void *ctx);

  /* Called about every 50 ms, and at once after any call below. Does paced
   * sending, reads answers, watches for BMW's own output. */
  void (*tick)(void *ctx);

  /* Fills the displays this back end serves; leaves the others untouched.
   * `installed`, `allowed`, `available`, `factory`, `most_tx`, `source`, the
   * family name. Owner fields belong to the core. */
  void (*caps)(void *ctx, struct chs_caps *caps);
  const struct chs_profile *(*profile)(void *ctx);
  int  (*area_info)(void *ctx, uint8_t display, uint8_t area, struct chs_area_info *out);
  /* Returns 1 when *out is final, 0 when a measurement was started and
   * CHS_CHG_PROBE will follow. */
  int  (*bitmap_probe)(void *ctx, uint8_t display, uint8_t area, struct chs_bitmap_info *out);

  /* 1 while BMW's own output holds the display. While it does, the core calls
   * nothing below for that display - not even clear(). */
  int  (*factory_active)(void *ctx, uint8_t display);

  /* Content. Each call replaces what the area showed. NULL / n == 0 is not
   * used: clear() does that. Return CHS_OK, or a CHS_E_* the core passes on. */
  /* Guidance as data, for a unit that draws it itself. A back end whose unit
   * takes drawings leaves this NULL: the core then never offers GUIDANCE as a
   * kind there and uses the data only for ranking. */
  int  (*show_guidance)(void *ctx, uint8_t display, const struct chs_guidance *g);
  /* The app's drawing, already checked against the area's limits by the core.
   * The back end fits it to the unit (colours, coding,
   * point limits by transmission type, pacing) and changes nothing else.
   * A back end whose unit draws guidance itself leaves this NULL. */
  int  (*show_drawing)(void *ctx, uint8_t display, uint8_t area, const struct chs_drawing *d, struct chs_limit *lim);
  int  (*show_bitmap)(void *ctx, uint8_t display, uint8_t area, const struct chs_picture *p, struct chs_limit *lim);
  int  (*video_start)(void *ctx, uint8_t display, uint8_t area, const struct chs_video *first);
  int  (*video_push)(void *ctx, uint8_t display, uint8_t area, const struct chs_video *unit);
  void (*video_stop)(void *ctx, uint8_t display, uint8_t area);
  /* 1 while a bitmap or video unit is still going out. */
  int  (*busy)(void *ctx, uint8_t display, uint8_t area); /* also asked before a drawing is passed on: 1 = the last one is still going out */

  /* Returns the area to what BMW's navigation leaves at the end of a route. */
  void (*clear)(void *ctx, uint8_t display, uint8_t area);
  /* After factory output ended or the unit restarted: forget what is believed
   * to be on screen so the next show_* draws everything. */
  void (*forget)(void *ctx, uint8_t display);

  /* Only for displays with either_or: 1 if the car points guidance at this
   * display now (HUD-navigation setting), 0 if at the other. May be NULL. */
  int  (*navi_here)(void *ctx, uint8_t display);

  /* Writes what a helper needs to clear the displays if the service dies
   * (marker file); the helper itself is tools/chs_clear. */
  void (*leave_marker)(void *ctx);

  /* A MOST message another process saw on the bus, for factory detection on a transport whose own client does not see other
   * clients' traffic (most-hudterm over DSI). tick() follows. May be NULL: the back end has no use for it. */
  void (*seen)(void *ctx, const struct chs_seen *m);
};

/* Every back end compiled in, NULL terminated. The core opens each; several
 * may be live at once (MOST guidance + SOME/IP picture-in-picture). */
extern const struct chs_backend *const chs_backends[];

#endif
