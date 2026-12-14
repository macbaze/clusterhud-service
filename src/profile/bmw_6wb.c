/* bmw_6wb.c - BMW F-series with 6WB cluster (KOMBI-FPK_BO03, FPK_BO).
 * Every figure is from docs/FAMILIES.md, section bmw-6wb, or from the
 * "Common to every MOST family" section. Fields not listed are 0: no figure.
 */
#include "profile_internal.h"

const struct chs_profile chs_profile_bmw_6wb = {
  .family = "bmw-6wb",
  .quirks = CHS_QUIRK_BATCH_NO_C05 | CHS_QUIRK_KIND2_GREY,
  /* BATCH_NO_C05: batch 0x300 refuses C05, bitmaps go as type 1.
   * KIND2_GREY: polygon kind 2 is always grey 9C9C9C, use kind 3. */
  .display = {
    [CHS_DISPLAY_CLUSTER] = {
      .transport = CHS_TRANSPORT_MOST,
      .most_inst = 0x00,        /* Transport: with NBT names instance 0x00 = cluster display */
      .most_tx = 4,             /* Common: default transmission type 4 */
      .most_tx_fallback = 1,
      .pace_ms = 100,            /* Common: pacing 100 ms a call (the F54\'s measured figure, every family) */
      .width = 1280,            /* Displays: cluster 1280x480 */
      .height = 480,
      .text_coding = 1,         /* Text coding: ISO-8859-15 first, then UTF-16BE, UTF-8 */
      /* Colours: route 4, context 3, effect colour 11 on the cluster, day and night */
      .tone_day = { 4, 3, 11 },
      .tone_night = { 4, 3, 11 },
      /* Colour table (cluster): docs/HUD_COLOURS.md BMW 6WB 82/00, table 0. Which of the three tables a car draws with is the
       * cluster's navigation coding (block 3000 byte 0x20 NaviColorTable), which the head unit cannot read: table 0 is the one
       * coding 0 / 3 and blank coding give, reported as guessed. Index 0, 1 and 10 draw nothing (written 0). */
      .colours = 12,
      .palette_src = CHS_SRC_GUESSED,
      .palette_day = { CHS_COLOUR_TRANSPARENT, CHS_COLOUR_TRANSPARENT, 0xFC4400, 0x481400, 0xFCFCFC, 0xFC4400, 0xFC4400, 0xFCFCFC, 0x481400, 0x000000, CHS_COLOUR_TRANSPARENT, 0xFC4400 },
      .palette_night = { CHS_COLOUR_TRANSPARENT, CHS_COLOUR_TRANSPARENT, 0xC43800, 0x481400, 0xFC4400, 0xFC4400, 0xC43800, 0xFC4400, 0x481400, 0x000000, CHS_COLOUR_TRANSPARENT, 0xC43800 },
      .near_m_div10 = 30,       /* Near distance 300 m, "Common to every family" */
      /* Handles: 0x17 frame, texts 0x1a street / 0x1b distance / 0x1c unit, 0x1f/0x20 pictures, bar 0x35; junction view from the
       * bitmap slots 0x2C 0x2D; frame 3 0x26 with texts 0x2a and 0x2b. */
      .handles = {
        .frame = 0x17, .street = 0x1a, .dist = 0x1b, .unit = 0x1c,
        .buf_a = 0x1f, .buf_b = 0x20,
        .bar = { 0x35 },
        .frame3 = 0x26, .frame3_text = { 0x2a, 0x2b }, /* Frame 3: frame 0x26, texts 0x2a and 0x2b */
        .junction = { 0x2C, 0x2D },
      },
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          /* Polygons: filled, concave allowed; kind 3 takes the colour; kind 2 (outline) is drawn, always grey 9C9C9C */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE | CHS_POLY_OUTLINE,
          .poly_points_batch = 40,
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          .box = CHS_PROFILE_BOX(66, 18, 166, 143), /* GUIDANCE box: picture placed at (66,18)-(166,143) */
          .buf_w = 221, .buf_h = 158, /* GUIDANCE box: plane 221x158 */
          .bar = 1,                   /* Distance bar 0x227 on bar 0x35 */
        },
        [CHS_AREA_SIDE] = {
          .kinds = CHS_KIND_DRAWING,
          .text_roles = CHS_PROFILE_ROLES_FRAME3, /* Frame 3 texts */
        },
        /* Micro map 412x329, polygons only, up to 3000. FAMILIES gives no bitmap
         * for the cluster, and there is no polygon kind, so kinds stays 0. */
        [CHS_AREA_MAP] = {
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE, /* Polygons: filled, concave allowed */
          .poly_points_batch = 40,
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          .poly_count = 3000,
          .box = { 0, 0, 412, 329 }, /* Micro map 412x329; origin not given, so 0,0 */
        },
      },
    },
    [CHS_DISPLAY_HUD] = {
      .transport = CHS_TRANSPORT_MOST,
      .most_inst = 0x02,        /* Transport: instance 0x02 = HUD */
      .most_tx = 4,
      .most_tx_fallback = 1,
      .pace_ms = 100,            /* Common: pacing 100 ms a call (the F54\'s measured figure, every family) */
      .width = 484,             /* Displays: HUD plane 484x240 (warped) */
      .height = 240,
      .text_coding = 1,         /* Text coding: ISO-8859-15 first, then UTF-16BE, UTF-8 */
      /* Colours: effect colour 11 by day, 6 on the HUD at night (11 is the route's own orange there) */
      .tone_day = { 4, 3, 11 },
      .tone_night = { 4, 3, 6 },
      /* Colour table (HUD): docs/HUD_COLOURS.md BMW 6WB 82/02, table 0 of the HUD's own table, same coding byte: guessed */
      .colours = 12,
      .palette_src = CHS_SRC_GUESSED,
      .palette_day = { CHS_COLOUR_TRANSPARENT, CHS_COLOUR_TRANSPARENT, 0xFC5C00, 0x481400, 0xFCFCFC, 0xFC5C00, 0xFC5C00, 0xFCFCFC, 0x481400, 0x000000, CHS_COLOUR_TRANSPARENT, 0xFC5C00 },
      .palette_night = { CHS_COLOUR_TRANSPARENT, CHS_COLOUR_TRANSPARENT, 0xC43800, 0x481400, 0xFC5C00, 0xFC4400, 0xC43800, 0xFC5C00, 0x481400, 0x000000, CHS_COLOUR_TRANSPARENT, 0xFC5C00 },
      .near_m_div10 = 30,
      .handles = {              /* Handles: as the cluster's (the HUD plane uses the same names) */
        .frame = 0x17, .street = 0x1a, .dist = 0x1b, .unit = 0x1c,
        .buf_a = 0x1f, .buf_b = 0x20,
        .bar = { 0x35 },
        .frame3 = 0x26, .frame3_text = { 0x2a, 0x2b }, /* Frame 3: frame 0x26, texts 0x2a and 0x2b */
        .junction = { 0x2C, 0x2D },
      },
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          /* Polygons: filled, concave allowed; kind 2 (outline) always grey 9C9C9C */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE | CHS_POLY_OUTLINE,
          .poly_points_batch = 40,
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          .box = { 88, 12, 56, 70 }, /* GUIDANCE box (HUD, instance 0x02): (88,12) 56x70 used as a guess */
          .src = CHS_SRC_GUESSED,    /* ... "?" in FAMILIES.md */
          .bar = 1,                  /* Distance bar 0x227 on bar 0x35 (the HUD uses the cluster's names) */
        },
        [CHS_AREA_SIDE] = {
          .kinds = CHS_KIND_DRAWING | CHS_KIND_BITMAP,
          .text_roles = CHS_PROFILE_ROLES_FRAME3, /* Frame 3 texts */
          .bmp = {
            .supported = 1,
            .native_format = CHS_PIX_ABGR8888, /* Bitmap format: C05 format 0x81, 32-bit RLE, ABGR */
            .most_tx = 1,                      /* Bitmaps go as type 1 */
            .c05_format = 0x81,
            .rgb_bits = 0x444,                 /* 4096 colours (4 bits a channel): 32-bit pixels cost twice the MINI's 16-bit ones
                                                * and fewer levels give longer runs. Equal bits keep greys grey: 3 4 3 and 4 4 3
                                                * tinted the light maps' grey roads pink / blue. bmp_bits 8 8 8: every colour */
            .smooth = 1,                       /* Bitmap smoothing: flat areas evened out before the cut (82 % of the bytes) */
            .x_min = -196,                     /* Bitmap origin (HUD): x >= -196 */
            .y_min = -62,                      /* ... y >= -62 (junction-view origin at plane 196,62) */
            .extended = { -194, -49, 482, 211 }, /* Bitmap extended box 482x211 at (-194,-49) */
            .max_segment_bytes = 2002,         /* Segment bytes: 2002 as type 1 over MOST High */
            .max_segment_high_bytes = 57344,   /* Segment on MOST High: 56 KB, one block (HMIEmu drew 57.6 KB in one call, 2026-12-11; car unmeasured) */
            .max_segment_ctrl_bytes = 200,     /* Segment bytes: 200 on the control channel */
            .max_picture_bytes = 135540,       /* Slot buffer 135,540 bytes */
          },
        },
        [CHS_AREA_MAP] = {
          .kinds = CHS_KIND_BITMAP | CHS_KIND_VIDEO,
          .bmp = {
            .supported = 1,
            .native_format = CHS_PIX_ABGR8888, /* Bitmap format: C05 format 0x81, 32-bit RLE, ABGR */
            .video = 2,                        /* Video into this area as paced bitmaps */
            .most_tx = 1,                      /* Bitmaps go as type 1 */
            .c05_format = 0x81,
            .rgb_bits = 0x444,                 /* 4096 colours (4 bits a channel): 32-bit pixels cost twice the MINI's 16-bit ones
                                                * and fewer levels give longer runs. Equal bits keep greys grey: 3 4 3 and 4 4 3
                                                * tinted the light maps' grey roads pink / blue. bmp_bits 8 8 8: every colour */
            .smooth = 1,                       /* Bitmap smoothing: flat areas evened out before the cut (82 % of the bytes) */
            .x_min = -196,
            .y_min = -62,
            .extended = { -194, -49, 482, 211 }, /* Bitmap extended box 482x211 at (-194,-49) */
            .max_segment_bytes = 2002,
            .max_segment_high_bytes = 57344,   /* Segment on MOST High: 56 KB, one block (HMIEmu drew 57.6 KB in one call, 2026-12-11; car unmeasured) */
            .max_segment_ctrl_bytes = 200,
            .max_picture_bytes = 135540,
          },
        },
      },
    },
  },
};
