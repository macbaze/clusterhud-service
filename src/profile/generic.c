/* generic.c - profiles used when no family matches.
 * docs/FAMILIES.md, section "Generic profiles". Handles are learnt and the
 * GUIDANCE box is fitted from the measured picture, so no box is set here.
 */
#include "profile_internal.h"

/* generic-most: HUDTerminal answers, no family matches. Type 4 with fallback. */
const struct chs_profile chs_profile_generic_most = {
  .family = "generic-most",
  .display = {
    [CHS_DISPLAY_CLUSTER] = {
      .transport = CHS_TRANSPORT_MOST,
      .most_inst = 0x00,           /* Common: instance 0x00 (default) */
      .most_tx = 4,                /* Common: default transmission type 4 */
      .most_tx_fallback = 1,       /* Common: fallback type 1 (MOST High), then 0 */
      .pace_ms = 100,            /* Common: pacing 100 ms a call (the F54\'s measured figure, every family) */
      .tone_day = CHS_PROFILE_TONES_152,   /* colour table not known: the tones 1.5.2 sends */
      .tone_night = CHS_PROFILE_TONES_152,
      .near_m_div10 = 30,          /* Near distance 300 m, "Common to every family" */
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE, /* Common: whole filled polygons, as 1.5.2 sends them */
          .poly_points_batch = 40, /* Common */
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          /* no GUIDANCE box in FAMILIES.md: the documented guess (profile_internal.h) until measured */
          .box = CHS_PROFILE_GUESS_BOX,
          .buf_w = CHS_PROFILE_GUESS_BUF_W, .buf_h = CHS_PROFILE_GUESS_BUF_H,
          .src = CHS_SRC_GUESSED,
        },
        /* No bitmaps until a C04 answer gives a size. */
        [CHS_AREA_SIDE] = { .kinds = CHS_KIND_DRAWING, .text_roles = CHS_PROFILE_ROLES_FRAME3 },
      },
    },
    [CHS_DISPLAY_HUD] = {
      .transport = CHS_TRANSPORT_MOST,
      .most_inst = 0x02,           /* Common: instance 0x02 (some cars) */
      .most_tx = 4,
      .most_tx_fallback = 1,
      .pace_ms = 100,            /* Common: pacing 100 ms a call (the F54\'s measured figure, every family) */
      .tone_day = CHS_PROFILE_TONES_152,   /* colour table not known: the tones 1.5.2 sends */
      .tone_night = CHS_PROFILE_TONES_152,
      .near_m_div10 = 30,
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE, /* Common: whole filled polygons, as 1.5.2 sends them */
          .poly_points_batch = 40,
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          /* no GUIDANCE box in FAMILIES.md: the documented guess (profile_internal.h) until measured */
          .box = CHS_PROFILE_GUESS_BOX,
          .buf_w = CHS_PROFILE_GUESS_BUF_W, .buf_h = CHS_PROFILE_GUESS_BUF_H,
          .src = CHS_SRC_GUESSED,
        },
        [CHS_AREA_SIDE] = { .kinds = CHS_KIND_DRAWING, .text_roles = CHS_PROFILE_ROLES_FRAME3 },
      },
    },
  },
};

/* generic-someip: 0xB006 reachable, family unknown. Guidance only. */
const struct chs_profile chs_profile_generic_someip = {
  .family = "generic-someip",
  .display = {
    [CHS_DISPLAY_CLUSTER] = {
      .transport = CHS_TRANSPORT_SOMEIP,
      .most_inst = 0xFF,
      .most_tx = 0xFF,
      .near_m_div10 = 30,
      .area = {
        [CHS_AREA_GUIDANCE] = { .kinds = CHS_KIND_GUIDANCE },
      },
    },
    [CHS_DISPLAY_HUD] = {
      .transport = CHS_TRANSPORT_NONE,
      .most_inst = 0xFF,
      .most_tx = 0xFF,
      .near_m_div10 = 30,
    },
  },
};
