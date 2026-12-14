/* mini_digital.c - MINI F5x/F60 digital cluster (IC_MID-G3_5, unit 6690).
 * Every figure is from docs/FAMILIES.md, section mini-digital, or from the
 * "Common to every MOST family" section. Fields not listed are 0: no figure.
 */
#include "profile_internal.h"

const struct chs_profile chs_profile_mini_digital = {
  .family = "mini-digital",
  .quirks = CHS_QUIRK_POLY_FIRST_POINT | CHS_QUIRK_NO_TX0 | CHS_QUIRK_C05_BGR | CHS_QUIRK_KOMBI_NAV | CHS_QUIRK_FRAMES_EXCL,
  /* POLY_FIRST_POINT: a filled polygon whose first point lies on a straight
   * upward edge stops the display; drop straight-line points before sending.
   * NO_TX0: type 0 answers ErrorAck 0x41, type 4 only.
   * C05_BGR: a 0x83 picture shows sent red as blue. */
  .display = {
    [CHS_DISPLAY_CLUSTER] = {
      .transport = CHS_TRANSPORT_MOST,
      .most_inst = 0x00,        /* Transport: MOST, instance 0x00 */
      .most_tx = 4,             /* Transport: type 4, then type 1 (no type 0) */
      .most_tx_fallback = 1,
      .pace_ms = 100,            /* Common: pacing 100 ms a call (the F54\'s measured figure, every family) */
      .width = 368,             /* Displays: cluster 368x480 */
      .height = 480,
      /* Colours: one map for all. Route white (4), context grey (3), effect green (5), as the MINI F5x HUD. With every tone in 5
       * (green) every arrow was one colour and Fill / Blink drew nothing visible: the effect colour was the route colour. */
      .tone_day = { 4, 3, 5 },
      .tone_night = { 4, 3, 5 },
      /* Colour table: docs/HUD_COLOURS.md, MINI digital cluster: all eight tables of the unit hold the same bytes, so day, night,
       * display and coding change nothing. Index 10 draws nothing (written 0). */
      .colours = 12,
      .palette_src = CHS_SRC_PROFILE,
      .palette_day = { 0xFCFCFC, 0xFCFCFC, 0x64F000, 0x434343, 0xFCFCFC, 0x64F000, 0xFCFCFC, 0xFCFCFC, 0xFCFCFC, 0x000000, CHS_COLOUR_TRANSPARENT, 0xFC5C00 },
      .palette_night = { 0xFCFCFC, 0xFCFCFC, 0x64F000, 0x434343, 0xFCFCFC, 0x64F000, 0xFCFCFC, 0xFCFCFC, 0xFCFCFC, 0x000000, CHS_COLOUR_TRANSPARENT, 0xFC5C00 },
      .near_m_div10 = 30,       /* Near distance 300 m, "Common to every family" */
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_OUTLINE, /* Polygons: kinds 2 and 3 only (filled: see quirk) */
          .poly_points_batch = 40,       /* Common: 40 points in a batch */
          .poly_points_ctrl = 10,        /* Common: mini-digital 10 points per record on the control channel */
          /* GUIDANCE box (35,15)-(85,65) in a 120x72 buffer: the unit refuses ImageGetSize, so nothing is measured; the 6WA guess
           * (100x100 at (70,20)) drew the arrow too large and cut off on the car (2026-12-12) */
          .box = CHS_PROFILE_BOX(35, 15, 85, 65),
          .buf_w = 120, .buf_h = 72,
        },
        /* SIDE and MAP use frame 3 (TopFrame3 0x10) and its junction view 0x13: they exclude each other. */
        [CHS_AREA_SIDE] = {
          .kinds = CHS_KIND_DRAWING,
          .text_roles = CHS_PROFILE_ROLES_FRAME3, /* Frame 3 texts */
          .shares = CHS_PROFILE_AREA_BIT(CHS_AREA_MAP),
        },
        [CHS_AREA_MAP] = {
          .kinds = CHS_KIND_BITMAP | CHS_KIND_VIDEO,
          .shares = CHS_PROFILE_AREA_BIT(CHS_AREA_SIDE),
          .bmp = {
            .supported = 1,                    /* Bitmap surface: junction view 0x13 of frame 3 */
            .native_format = CHS_PIX_ARGB1555, /* Bitmap format: C05 format 0x83 */
            .colours = 0,                      /* Colours after conversion: none, as the F54 HUD */
            .video = 2,                        /* Video into this area as paced bitmaps */
            .most_tx = 1,                      /* Bitmaps as type 1 (MOST High, up to 56 KB a call) while the small calls stay on type 4,
                                                * as on the 6WB; switch bmp_tx 4 keeps them in the type 4 batches (390-byte records) */
            .c05_format = 0x83,
            .surface = 0x13,                   /* Bitmap surface: junction view 0x13 */
            .nominal = { 0, 0, 356, 144 },     /* Bitmap box: 356x144 from the fixed origin (x, y ignored) */
            .max_picture_bytes = 60000,        /* Bitmap cap: 60000 bytes compressed */
            .max_segment_high_bytes = 57344,   /* Segment on MOST High: 56 KB, one block of up to 61 frames (emulator; car unmeasured) */
          },
        },
      },
    },
    [CHS_DISPLAY_HUD] = {
      /* Displays: HUD 480x240 when fitted. No transport row, so none is set. */
      .transport = CHS_TRANSPORT_NONE,
      .most_inst = 0xFF,
      .most_tx = 0xFF,
      .width = 480,
      .height = 240,
      .near_m_div10 = 30,
    },
  },
};
