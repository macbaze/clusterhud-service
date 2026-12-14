/* bmw_6wa.c - BMW F2x/F3x/F15 with 6WA cluster and HUD.
 * Every figure is from docs/FAMILIES.md, section bmw-6wa, or from the
 * "Common to every MOST family" section. Fields not listed are 0: no figure.
 */
#include "profile_internal.h"

const struct chs_profile chs_profile_bmw_6wa = {
  .family = "bmw-6wa",
  .display = {
    [CHS_DISPLAY_CLUSTER] = {
      .transport = CHS_TRANSPORT_MOST,
      .most_inst = 0x00,        /* Common: instance 0x00 (no row names the 6WA instance) */
      .most_tx = 4,             /* Common: default transmission type 4 */
      .most_tx_fallback = 1,    /* Common: fallback type 1 (MOST High), then 0 */
      .pace_ms = 100,            /* Common: pacing 100 ms a call (the F54\'s measured figure, every family) */
      .width = 640,             /* Cluster / HUD size 640x160 / 512x128 */
      .height = 160,
      .text_coding = 0,         /* Text coding UTF-16BE (car reports) */
      .tone_day = CHS_PROFILE_TONES_152,   /* colour table not known: the tones 1.5.2 sends */
      .tone_night = CHS_PROFILE_TONES_152,
      .near_m_div10 = 30,       /* Near distance 300 m, "Common to every family" */
      /* Handles: frame 1, texts 2/3/4, picture 5/6. The F25 (0x0c/0x12/0x0f) and F06 (0x0c/0x10/0x0d) texts are not defaults:
       * the back end learns them from the navigation or takes them from the switch hud_text_handles.
       * Frame 3 / junction view as the MINI (source "?" in FAMILIES.md): frame 0x10, texts 0x11/0x12, junction 0x13/0x14. */
      .handles = { .frame = 1, .street = 2, .dist = 3, .unit = 4, .buf_a = 5, .buf_b = 6,
                   .frame3 = 0x10, .frame3_text = { 0x11, 0x12 }, .junction = { 0x13, 0x14 } },
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE, /* Common: whole filled polygons, as 1.5.2 sends them */
          .poly_points_batch = 40,
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          .box = CHS_PROFILE_BOX(70, 20, 170, 120), /* GUIDANCE box (70,20)-(170,120) */
        },
        /* Bitmaps: "?" in FAMILIES.md, so no BITMAP kind. */
        [CHS_AREA_SIDE] = {
          .kinds = CHS_KIND_DRAWING,
          .text_roles = CHS_PROFILE_ROLES_FRAME3, /* Frame 3 texts */
        },
      },
    },
    [CHS_DISPLAY_HUD] = {
      .transport = CHS_TRANSPORT_MOST,
      .most_inst = 0x02,        /* Common: instance 0x02 (some cars); the 6WA row does not name it */
      .most_tx = 4,
      .most_tx_fallback = 1,
      .pace_ms = 100,            /* Common: pacing 100 ms a call (the F54\'s measured figure, every family) */
      .width = 512,             /* Cluster / HUD size 640x160 / 512x128 */
      .height = 128,
      .text_coding = 0,         /* Text coding UTF-16BE (car reports) */
      .tone_day = CHS_PROFILE_TONES_152,
      .tone_night = CHS_PROFILE_TONES_152,
      .near_m_div10 = 30,
      .handles = { .frame = 1, .street = 2, .dist = 3, .unit = 4, .buf_a = 5, .buf_b = 6, /* Handles, as the cluster's */
                   .frame3 = 0x10, .frame3_text = { 0x11, 0x12 }, .junction = { 0x13, 0x14 } },
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE, /* Common: whole filled polygons, as 1.5.2 sends them */
          .poly_points_batch = 40,
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          /* no HUD box in FAMILIES.md: the documented guess (the cluster's box) until measured */
          .box = CHS_PROFILE_GUESS_BOX,
          .buf_w = CHS_PROFILE_GUESS_BUF_W, .buf_h = CHS_PROFILE_GUESS_BUF_H,
          .src = CHS_SRC_GUESSED,
        },
        [CHS_AREA_SIDE] = {
          .kinds = CHS_KIND_DRAWING,
          .text_roles = CHS_PROFILE_ROLES_FRAME3, /* Frame 3 texts */
        },
      },
    },
  },
};
