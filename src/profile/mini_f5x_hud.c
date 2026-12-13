/* mini_f5x_hud.c - MINI F54-F60 with head-up display (KOMBI-MINI_M, option 6WA).
 * Every figure is from docs/FAMILIES.md, section mini-f5x-hud, or from the
 * "Common to every MOST family" section. Fields not listed are 0: no figure.
 */
#include "profile_internal.h"

const struct chs_profile chs_profile_mini_f5x_hud = {
  .family = "mini-f5x-hud",
  .quirks = CHS_QUIRK_NO_BAR, /* Distance bar: accepted but shows nothing */
  .display = {
    [CHS_DISPLAY_CLUSTER] = {
      /* Displays: HUD only (the cluster has no guidance area) */
      .transport = CHS_TRANSPORT_NONE,
      .most_inst = 0xFF,
      .most_tx = 0xFF,
      .near_m_div10 = 30,
    },
    [CHS_DISPLAY_HUD] = {
      .transport = CHS_TRANSPORT_MOST,
      .most_inst = 0x00,         /* Transport: MOST, instance 0x00 = HUD */
      .most_tx = 4,              /* Common: default transmission type 4 */
      .most_tx_fallback = 1,     /* Common: fallback type 1 (MOST High), then 0 */
      .pace_ms = 100,            /* Pacing on type 0: about 100 ms a call */
      .width = 512,              /* HUD texture 512x128 before warp */
      .height = 128,
      .text_coding = 0,          /* Text coding: UTF-16BE */
      /* Colours: route 4, context 3, effect 5 (the alternatives 3, 9 are the apps' choice: chs_draw_poly.colour) */
      .tone_day = { 4, 3, 5 },
      .tone_night = { 4, 3, 5 },
      /* Colour table: docs/HUD_COLOURS.md, MINI F5x KOMBI-MINI_M, classic design (FR coding byte 0x55 = 1; the F54's night
       * measurement matches only that column, so classic is what these cars use). Index 0, 1 and 10 draw nothing (written 0). */
      .colours = 12,
      .palette_src = CHS_SRC_PROFILE,
      .palette_day = { CHS_COLOUR_TRANSPARENT, CHS_COLOUR_TRANSPARENT, 0x98FC00, 0x545C60, 0xFCFCFC, 0x98FC00, 0xFCFCFC, 0xFCFCFC, 0x545C60, 0x000000, CHS_COLOUR_TRANSPARENT, 0xFC5C00 },
      .palette_night = { CHS_COLOUR_TRANSPARENT, CHS_COLOUR_TRANSPARENT, 0xFC5C00, 0x484C50, 0xFCFCFC, 0xFC5C00, 0xFCFCFC, 0xFCFCFC, 0x484C50, 0x000000, CHS_COLOUR_TRANSPARENT, 0xFC5C00 },
      .near_m_div10 = 30,        /* Near distance 300 m, "Common to every family" */
      /* Handles: frame 1, street 2, distance 3, unit 4, picture buffers 5/6, frame2 0x0B, frame3 0x10, junction view 0x13/0x14,
       * bars 0x15/0x16, frame 3 texts 0x11 and 0x12. */
      .handles = {
        .frame = 1, .street = 2, .dist = 3, .unit = 4,
        .buf_a = 5, .buf_b = 6,
        .bar = { 0x15, 0x16 },
        .frame2 = 0x0B, .frame3 = 0x10, .frame3_text = { 0x11, 0x12 },
        .junction = { 0x13, 0x14 },
      },
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE, /* Polygons: filled (kind 3), concave allowed */
          .poly_points_batch = 40,   /* Common: 40 points in a batch */
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          .box = CHS_PROFILE_BOX(35, 15, 85, 65), /* GUIDANCE box (35,15)-(85,65): where BMW's arrow sits ... */
          .buf_w = 120, .buf_h = 72,              /* ... in a 120x72 buffer */
          /* bar 0: Distance bar accepted, shows nothing */
        },
        /* SIDE and MAP use the same surface 0x13 and exclude each other. */
        [CHS_AREA_SIDE] = {
          .kinds = CHS_KIND_DRAWING | CHS_KIND_BITMAP,
          .text_roles = CHS_PROFILE_ROLES_FRAME3, /* Frame 3 texts */
          .shares = CHS_PROFILE_AREA_BIT(CHS_AREA_MAP),
          .bmp = {
            .supported = 1,                    /* Bitmap surface: junction view 0x13 only */
            .native_format = CHS_PIX_ARGB1555, /* Bitmap format: C05 format 0x83, 16-bit RLE, ARGB1555 */
            .colours = 0,                      /* Colours after conversion: none, the client's pixels as given */
            .c05_format = 0x83,                /* Bitmap format: C05 format 0x83 */
            .surface = 0x13,                   /* Handles: junction view 0x13 */
            .nominal = { 0, 0, 250, 116 }, /* Bitmap nominal box 250x116 at 0,0 */
            .x_min = -158,                     /* Bitmap origin range: x down to -158 */
            .max_segment_bytes = 438,          /* Segment bytes: 438 per call on the control channel */
          },
        },
        [CHS_AREA_MAP] = {
          .kinds = CHS_KIND_BITMAP | CHS_KIND_VIDEO,
          .shares = CHS_PROFILE_AREA_BIT(CHS_AREA_SIDE),
          .bmp = {
            .supported = 1,                    /* Bitmap surface: junction view 0x13 only */
            .native_format = CHS_PIX_ARGB1555, /* Bitmap format: C05 format 0x83, 16-bit RLE, ARGB1555 */
            .colours = 0,                      /* Colours after conversion: none, the client's pixels as given */
            .video = 2,                        /* Video into this area as paced bitmaps */
            .c05_format = 0x83,
            .surface = 0x13,
            .nominal = { 0, 0, 250, 116 }, /* Bitmap nominal box 250x116 at 0,0 */
            .x_min = -158,                     /* Bitmap origin range: x down to -158 */
            .extended = { -158, 0, 410, 119 }, /* Bitmap extended box: about 410x119 visible at x = -158, y = 0 */
            .extended_covers = CHS_PROFILE_AREA_BIT(CHS_AREA_GUIDANCE), /* Extended covers GUIDANCE */
            .max_segment_bytes = 438,          /* Segment bytes: 438 per call on the control channel */
          },
        },
      },
    },
  },
};
