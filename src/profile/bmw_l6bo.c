/* bmw_l6bo.c - F01/F10-era and Rolls-Royce variants of the 6WB cluster.
 * Figures from docs/FAMILIES.md, section bmw-l6bo, and the common MOST section.
 * "Everything else" in that section is "?": those fields stay 0.
 */
#include "profile_internal.h"

const struct chs_profile chs_profile_bmw_l6bo = {
  .family = "bmw-l6bo",
  /* "as bmw-6wb until seen otherwise": the 6WB's quirks (0.5.11; none before, so it got neither the 6WB's precautions nor its
   * handles). BATCH_NO_C05 matters only once a bitmap area is known here. */
  .quirks = CHS_QUIRK_BATCH_NO_C05 | CHS_QUIRK_KIND2_GREY,
  .display = {
    [CHS_DISPLAY_CLUSTER] = {
      .transport = CHS_TRANSPORT_MOST,  /* Transport: MOST; set S plus C00 */
      .most_inst = 0x00,                /* Common: instance 0x00 (no row names one) */
      .most_tx = 4,                     /* Common: default transmission type 4 */
      .most_tx_fallback = 1,
      .pace_ms = 100,            /* Common: pacing 100 ms a call (the F54\'s measured figure, every family) */
      .width = 960,                     /* Display 960x160 */
      .height = 160,
      .text_coding = 1,                 /* as bmw-6wb: ISO-8859-15 first, then UTF-16BE, UTF-8 */
      /* as bmw-6wb: its handles until BMW's navigation shows others (up to 0.5.10 none, so the 6WA's numbering was assumed) */
      .handles = {
        .frame = 0x17, .street = 0x1a, .dist = 0x1b, .unit = 0x1c,
        .buf_a = 0x1f, .buf_b = 0x20,
        .bar = { 0x35 },
        .frame3 = 0x26, .frame3_text = { 0x2a, 0x2b },
        .junction = { 0x2C, 0x2D },
      },
      .tone_day = CHS_PROFILE_TONES_152, /* colour table not known (HUD_COLOURS.md covers no L6BO unit): the tones 1.5.2 sends */
      .tone_night = CHS_PROFILE_TONES_152,
      .near_m_div10 = 30,               /* Near distance 300 m, "Common to every family" */
      .area = {
        [CHS_AREA_GUIDANCE] = {
          .kinds = CHS_KIND_DRAWING,         /* MOST: the unit takes the app's polygons and texts */
          .text_roles = CHS_PROFILE_ROLES_GUIDANCE, /* Handles: street, distance, unit */
          .poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE, /* Common: whole filled polygons, as 1.5.2 sends them */
          .poly_points_batch = 40,      /* Common */
          .poly_points_ctrl = 96, /* Common: 96 on the control channel, as 1.5.2 sends */
          /* no GUIDANCE box in FAMILIES.md: the documented guess (profile_internal.h) until measured */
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
    [CHS_DISPLAY_HUD] = {
      /* Only one display is listed for this family. */
      .transport = CHS_TRANSPORT_NONE,
      .most_inst = 0xFF,
      .most_tx = 0xFF,
      .near_m_div10 = 30,
    },
  },
};
