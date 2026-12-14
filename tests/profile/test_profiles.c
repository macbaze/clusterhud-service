/* test_profiles.c - checks the family profiles and the maneuver tables (package H).
 * Built and run by tests/profile/run.sh. Exit 0 when every check passes.
 */
#include <stdio.h>
#include <string.h>

#include "clusterhud.h"
#include "backend.h"
#include "profile_area.h"

static int failures;

#define CHECK(cond, ...)                              \
  do {                                                \
    if (!(cond)) {                                    \
      failures++;                                     \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
      fprintf(stderr, __VA_ARGS__);                   \
      fprintf(stderr, "\n");                          \
    }                                                 \
  } while (0)

static const char *const families[] = {
  "mini-f5x-hud", "mini-digital", "bmw-6wa", "bmw-6wb", "bmw-l6bo", "g30-mid",
  "g30-high", "rr-bo", "supra-mid", "generic-most", "generic-someip",
};

static void test_lookup(void) {
  unsigned i;
  CHECK(chs_profile_count() == sizeof families / sizeof families[0], "count %u", chs_profile_count());
  for (i = 0; i < sizeof families / sizeof families[0]; i++) {
    const struct chs_profile *p = chs_profile_find(families[i]);
    CHECK(p != NULL, "family %s not found", families[i]);
    if (p)
      CHECK(strcmp(p->family, families[i]) == 0, "family name %s", p->family);
  }
  CHECK(chs_profile_find("no-such-family") == NULL, "unknown name not NULL");
  CHECK(chs_profile_find("") == NULL, "empty name not NULL");
  CHECK(chs_profile_find(NULL) == NULL, "NULL name not NULL");
  for (i = 0; i < chs_profile_count(); i++)
    CHECK(chs_profile_at(i) != NULL, "at(%u) NULL", i);
  CHECK(chs_profile_at(chs_profile_count()) == NULL, "at(count) not NULL");
  CHECK(chs_profile_generic(CHS_TRANSPORT_MOST) == chs_profile_find("generic-most"), "generic MOST");
  CHECK(chs_profile_generic(CHS_TRANSPORT_SOMEIP) == chs_profile_find("generic-someip"), "generic SOME/IP");
  CHECK(chs_profile_generic(CHS_TRANSPORT_NONE) == NULL, "generic NONE not NULL");
}

static void test_most_tx(void) {
  unsigned i;
  for (i = 0; i < chs_profile_count(); i++) {
    const struct chs_profile *p = chs_profile_at(i);
    unsigned d;
    for (d = 0; d < CHS_DISPLAYS; d++) {
      const struct chs_profile_display *disp = &p->display[d];
      if (disp->transport == CHS_TRANSPORT_MOST)
        CHECK(disp->most_tx == 4, "%s display %u most_tx %u", p->family, d, disp->most_tx);
    }
  }
}

static void test_specific(void) {
  unsigned d;
  const struct chs_profile *m = chs_profile_find("mini-f5x-hud");
  const struct chs_profile *g = chs_profile_find("g30-high");
  const struct chs_profile *b = chs_profile_find("bmw-6wb");
  if (m) {
    const struct chs_profile_area *map = &m->display[CHS_DISPLAY_HUD].area[CHS_AREA_MAP];
    CHECK(map->bmp.extended.x == -158, "mini HUD MAP extended x %d", map->bmp.extended.x);
    CHECK(map->bmp.extended.w == 410 && map->bmp.extended.h == 119, "mini HUD MAP extended size");
    CHECK(m->display[CHS_DISPLAY_CLUSTER].transport == CHS_TRANSPORT_NONE, "mini cluster not NONE");
    CHECK(m->quirks & CHS_QUIRK_NO_BAR, "mini quirk NO_BAR");
  }
  if (g) {
    CHECK(g->display[CHS_DISPLAY_CLUSTER].either_or == 1, "g30-high cluster either_or");
    CHECK(g->display[CHS_DISPLAY_HUD].either_or == 1, "g30-high HUD either_or");
    CHECK(g->display[CHS_DISPLAY_CLUSTER].width == 1920, "g30-high cluster width");
    /* video sink + a still picture into it: FAMILIES.md "Video sink", "Video frame", "Common to every family" */
    for (d = 0; d < CHS_DISPLAYS; d++) {
      const struct chs_profile_area *map = &g->display[d].area[CHS_AREA_MAP];
      unsigned w = d == CHS_DISPLAY_CLUSTER ? 620 : 277, h = d == CHS_DISPLAY_CLUSTER ? 313 : 160;
      CHECK(map->kinds == (CHS_KIND_VIDEO | CHS_KIND_BITMAP), "g30-high %u MAP kinds %u", d, map->kinds);
      CHECK(map->bmp.supported == 1 && map->bmp.video == 1, "g30-high %u MAP bitmap supported", d);
      CHECK(map->bmp.surface == 0x02000000u, "g30-high %u surface 0x%x", d, (unsigned)map->bmp.surface);
      CHECK(map->bmp.video_w == w && map->bmp.video_h == h, "g30-high %u sink size", d);
      CHECK(map->bmp.nominal.x == 0 && map->bmp.nominal.y == 0 && map->bmp.nominal.w == w && map->bmp.nominal.h == h,
            "g30-high %u nominal = sink", d);
    }
  }
  if (chs_profile_find("supra-mid")) {
    const struct chs_profile_area *map = &chs_profile_find("supra-mid")->display[CHS_DISPLAY_CLUSTER].area[CHS_AREA_MAP];
    CHECK(map->kinds == (CHS_KIND_VIDEO | CHS_KIND_BITMAP), "supra-mid cluster MAP kinds %u", map->kinds);
    CHECK(map->bmp.supported == 1 && map->bmp.video == 1, "supra-mid MAP bitmap supported");
    CHECK(map->bmp.nominal.w == 460 && map->bmp.nominal.h == 237, "supra-mid nominal = sink");
    CHECK(chs_profile_find("supra-mid")->display[CHS_DISPLAY_HUD].area[CHS_AREA_MAP].kinds == 0, "supra-mid HUD has no sink");
  }
  if (b) {
    CHECK(b->quirks & CHS_QUIRK_BATCH_NO_C05, "6wb quirk BATCH_NO_C05");
    CHECK(b->quirks & CHS_QUIRK_KIND2_GREY, "6wb quirk KIND2_GREY");
    CHECK(!(b->quirks & 0x0020u), "6wb: no SetVisibility quirk (removed 0.5.11)");
    CHECK(b->display[CHS_DISPLAY_HUD].area[CHS_AREA_MAP].bmp.rgb_bits == 0x444, "6wb HUD map: 4096 colours");
    CHECK(b->display[CHS_DISPLAY_HUD].area[CHS_AREA_MAP].bmp.smooth == 1, "6wb HUD map: smoothed before the cut");
    CHECK(b->display[CHS_DISPLAY_HUD].most_inst == 0x02, "6wb HUD instance");
    for (d = 0; d < CHS_DISPLAYS; d++) {
      const struct chs_profile_handles *h = &b->display[d].handles;
      CHECK(h->street == 0x1a && h->dist == 0x1b && h->unit == 0x1c, "6wb %u texts", d);
      CHECK(h->frame3 == 0x26 && h->frame3_text[0] == 0x2a && h->frame3_text[1] == 0x2b, "6wb %u frame 3", d);
      CHECK(b->display[d].area[CHS_AREA_GUIDANCE].poly_flags == (CHS_POLY_FILLED | CHS_POLY_CONCAVE | CHS_POLY_OUTLINE),
            "6wb %u GUIDANCE polygons (kind 2 outline allowed)", d);
    }
    CHECK(b->display[CHS_DISPLAY_CLUSTER].area[CHS_AREA_MAP].poly_flags == (CHS_POLY_FILLED | CHS_POLY_CONCAVE), "6wb cluster MAP polygons");
    CHECK(b->display[CHS_DISPLAY_HUD].area[CHS_AREA_SIDE].bmp.max_segment_ctrl_bytes == 200, "6wb SIDE control segment");
    CHECK(b->display[CHS_DISPLAY_HUD].area[CHS_AREA_MAP].bmp.max_segment_ctrl_bytes == 200, "6wb MAP control segment");
  }
  if (chs_profile_find("bmw-6wa")) {
    for (d = 0; d < CHS_DISPLAYS; d++) {
      const struct chs_profile_handles *h = &chs_profile_find("bmw-6wa")->display[d].handles;
      CHECK(h->frame3 == 0x10 && h->frame3_text[0] == 0x11 && h->frame3_text[1] == 0x12, "6wa %u frame 3", d);
      CHECK(h->junction[0] == 0x13 && h->junction[1] == 0x14, "6wa %u junction", d);
    }
  }
  if (m)
    CHECK(m->display[CHS_DISPLAY_HUD].handles.frame3_text[0] == 0x11 && m->display[CHS_DISPLAY_HUD].handles.frame3_text[1] == 0x12,
          "mini frame 3 texts");
  if (chs_profile_find("supra-mid"))
    CHECK(chs_profile_find("supra-mid")->quirks & CHS_QUIRK_DOUBLE_ANSWER, "supra DOUBLE_ANSWER");
  if (chs_profile_find("mini-digital"))
    CHECK(chs_profile_find("mini-digital")->quirks == (CHS_QUIRK_POLY_FIRST_POINT | CHS_QUIRK_NO_TX0 | CHS_QUIRK_C05_BGR | CHS_QUIRK_KOMBI_NAV | CHS_QUIRK_FRAMES_EXCL),
          "mini-digital quirks");
}

/* MOST units take drawings, never guidance as data: the frame's texts, the buffer, the bar where it shows (FAMILIES.md) */
static void test_drawing_areas(void) {
  unsigned i, d, a;
  const struct chs_profile *m = chs_profile_find("mini-f5x-hud"), *b = chs_profile_find("bmw-6wb");
  const uint8_t roles = (uint8_t)((1u << CHS_TEXT_ROAD) | (1u << CHS_TEXT_DISTANCE) | (1u << CHS_TEXT_UNIT));
  for (i = 0; i < chs_profile_count(); i++) {
    const struct chs_profile *p = chs_profile_at(i);
    for (d = 0; d < CHS_DISPLAYS; d++) {
      const struct chs_profile_display *disp = &p->display[d];
      if (disp->transport != CHS_TRANSPORT_MOST) continue;
      CHECK(disp->area[CHS_AREA_GUIDANCE].kinds == CHS_KIND_DRAWING, "%s %u GUIDANCE kinds %u", p->family, d,
            disp->area[CHS_AREA_GUIDANCE].kinds);
      CHECK(disp->area[CHS_AREA_GUIDANCE].text_roles == roles, "%s %u GUIDANCE text roles", p->family, d);
      for (a = 0; a < CHS_AREAS; a++)
        CHECK(!(disp->area[a].kinds & CHS_KIND_GUIDANCE), "%s %u area %u offers guidance data on MOST", p->family, d, a);
      if (disp->area[CHS_AREA_SIDE].kinds & CHS_KIND_DRAWING)
        CHECK(disp->area[CHS_AREA_SIDE].text_roles == ((1u << CHS_TEXT_LINE1) | (1u << CHS_TEXT_LINE2)), "%s %u SIDE roles", p->family, d);
    }
  }
  if (m) {
    const struct chs_profile_area *g = &m->display[CHS_DISPLAY_HUD].area[CHS_AREA_GUIDANCE];
    CHECK(g->buf_w == 120 && g->buf_h == 72 && g->box.x == 35 && g->box.w == 50 && g->bar == 0, "mini HUD buffer, arrow box, no bar");
  }
  if (b) {
    CHECK(b->display[CHS_DISPLAY_CLUSTER].area[CHS_AREA_GUIDANCE].buf_w == 221 &&
          b->display[CHS_DISPLAY_CLUSTER].area[CHS_AREA_GUIDANCE].buf_h == 158, "6wb plane 221x158");
    for (d = 0; d < CHS_DISPLAYS; d++) CHECK(b->display[d].area[CHS_AREA_GUIDANCE].bar == 1, "6wb %u bar", d);
  }
}

/* Colour tables and tones (docs/HUD_COLOURS.md), polygon shapes, and the drawing defaults every MOST back end starts from */
static void test_colours(void) {
  unsigned i, d, k;
  struct chs_area_info ai;
  const struct chs_profile *m = chs_profile_find("mini-f5x-hud"), *b = chs_profile_find("bmw-6wb");
  const struct chs_profile *dg = chs_profile_find("mini-digital"), *wa = chs_profile_find("bmw-6wa");
  for (i = 0; i < chs_profile_count(); i++) {
    const struct chs_profile *p = chs_profile_at(i);
    for (d = 0; d < CHS_DISPLAYS; d++) {
      const struct chs_profile_display *pd = &p->display[d];
      chs_profile_area_info(p, (uint8_t)d, CHS_AREA_GUIDANCE, &ai);
      CHECK(pd->colours <= 12, "%s %u colours %u", p->family, d, pd->colours);
      if (pd->transport == CHS_TRANSPORT_MOST) {
        for (k = 0; k < 3; k++)
          CHECK(pd->tone_day[k] && pd->tone_night[k] && pd->tone_day[k] < 12 && pd->tone_night[k] < 12,
                "%s %u tone %u", p->family, d, k);
        CHECK(pd->area[CHS_AREA_GUIDANCE].poly_flags & CHS_POLY_FILLED, "%s %u GUIDANCE shapes", p->family, d);
        CHECK(ai.poly_count && ai.poly_flags && ai.poly_points, "%s %u polygons reported", p->family, d);
        CHECK(ai.width && ai.height, "%s %u drawing size %ux%u", p->family, d, ai.width, ai.height);
        CHECK(memcmp(ai.tone_day, pd->tone_day, 3) == 0 && memcmp(ai.tone_night, pd->tone_night, 3) == 0,
              "%s %u tones reported", p->family, d);
        CHECK(ai.colours == pd->colours, "%s %u colours reported", p->family, d);
        for (k = 0; k < ai.colours; k++) {
          /* an entry is a colour (top byte 0) or exactly one flag with the RGB part 0; black stays plain 0 */
          uint32_t e[2];
          unsigned n;
          e[0] = pd->palette_day[k];
          e[1] = pd->palette_night[k];
          for (n = 0; n < 2; n++)
            CHECK(e[n] <= 0xFFFFFFu || e[n] == CHS_COLOUR_TRANSPARENT || e[n] == CHS_COLOUR_UNKNOWN, "%s %u palette %u flag", p->family,
                  d, k);
        }
        for (k = 0; k < ai.colours; k++)
          CHECK(ai.palette_day[k] == pd->palette_day[k] && ai.palette_night[k] == pd->palette_night[k], "%s %u palette %u",
                p->family, d, k);
        for (k = 0; k < 3; k++) {
          CHECK(chs_profile_tone(pd, (uint8_t)k, 0) == pd->tone_day[k], "%s %u day tone %u", p->family, d, k);
          CHECK(chs_profile_tone(pd, (uint8_t)k, 1) == pd->tone_night[k], "%s %u night tone %u", p->family, d, k);
          CHECK(chs_profile_tone(pd, (uint8_t)k, -1) == pd->tone_night[k], "%s %u tone, day/night unknown", p->family, d);
        }
      } else {
        CHECK(pd->colours == 0 && ai.colours == 0, "%s %u: no palette without MOST", p->family, d);
        for (k = 0; k < 3; k++) CHECK(ai.tone_day[k] == 0 && ai.tone_night[k] == 0, "%s %u: no tones without MOST", p->family, d);
      }
    }
  }
  if (m) {
    const struct chs_profile_display *h = &m->display[CHS_DISPLAY_HUD];
    CHECK(h->colours == 12 && h->palette_src == CHS_SRC_PROFILE, "mini HUD table");
    CHECK(h->palette_day[h->tone_day[CHS_TONE_ROUTE]] == 0xFCFCFC && h->palette_night[h->tone_night[CHS_TONE_ROUTE]] == 0xFCFCFC,
          "mini HUD route white");
    CHECK(h->palette_day[h->tone_day[CHS_TONE_EFFECT]] == 0x98FC00 && h->palette_night[h->tone_night[CHS_TONE_EFFECT]] == 0xFC5C00,
          "mini HUD effect green by day, orange at night");
    CHECK(h->palette_day[10] == CHS_COLOUR_TRANSPARENT && h->palette_day[9] == 0, "mini HUD: 10 transparent, 9 real black");
    CHECK(h->palette_day[0] == CHS_COLOUR_TRANSPARENT && h->palette_day[1] == CHS_COLOUR_TRANSPARENT, "mini HUD 0 and 1 transparent");
    chs_profile_area_info(m, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
    CHECK(ai.source == CHS_SRC_PROFILE && ai.width == 120 && ai.height == 72, "mini HUD area from the profile");
  }
  if (b) {
    for (d = 0; d < CHS_DISPLAYS; d++) {
      CHECK(b->display[d].colours == 12 && b->display[d].palette_src == CHS_SRC_GUESSED, "6wb %u table 0, guessed", d);
      chs_profile_area_info(b, (uint8_t)d, CHS_AREA_GUIDANCE, &ai);
      CHECK(ai.source == CHS_SRC_GUESSED, "6wb %u area source guessed (table)", d);
      CHECK(ai.poly_flags & CHS_POLY_OUTLINE, "6wb %u outlines offered", d);
    }
    CHECK(b->display[CHS_DISPLAY_CLUSTER].tone_night[CHS_TONE_EFFECT] == 11, "6wb cluster effect 11 at night");
    CHECK(b->display[CHS_DISPLAY_HUD].tone_day[CHS_TONE_EFFECT] == 11 && b->display[CHS_DISPLAY_HUD].tone_night[CHS_TONE_EFFECT] == 6,
          "6wb HUD effect 11 by day, 6 at night");
    CHECK(b->display[CHS_DISPLAY_CLUSTER].palette_night[11] == 0xC43800, "6wb cluster night effect colour");
    for (d = 0; d < CHS_DISPLAYS; d++) {
      const struct chs_profile_display *w = &b->display[d];
      CHECK(w->palette_day[0] == CHS_COLOUR_TRANSPARENT && w->palette_night[1] == CHS_COLOUR_TRANSPARENT &&
            w->palette_day[10] == CHS_COLOUR_TRANSPARENT && w->palette_night[10] == CHS_COLOUR_TRANSPARENT, "6wb %u transparent 0, 1, 10", d);
      CHECK(w->palette_day[9] == 0 && w->palette_night[9] == 0, "6wb %u index 9 is real black", d);
    }
  }
  if (dg) {
    const struct chs_profile_display *c = &dg->display[CHS_DISPLAY_CLUSTER];
    CHECK(c->colours == 12 && c->palette_day[5] == 0x64F000 && c->palette_night[5] == 0x64F000, "mini-digital one map, 5 green");
    CHECK(c->palette_day[c->tone_day[CHS_TONE_ROUTE]] == 0xFCFCFC && c->palette_day[c->tone_day[CHS_TONE_CONTEXT]] == 0x434343 &&
          c->palette_day[c->tone_day[CHS_TONE_EFFECT]] == 0x64F000 && memcmp(c->tone_day, c->tone_night, 3) == 0,
          "mini-digital tones: route white, context grey, effect green (three tones, not one colour)");
    chs_profile_area_info(dg, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &ai);
    CHECK(ai.source == CHS_SRC_PROFILE && ai.width == 120 && ai.height == 72, "mini-digital drawing size 120x72 from the profile");
    CHECK(ai.arrow.x == 35 && ai.arrow.y == 15 && ai.arrow.w == 50 && ai.arrow.h == 50, "mini-digital arrow box (35,15)-(85,65)");
    CHECK(ai.poly_flags == (CHS_POLY_FILLED | CHS_POLY_OUTLINE) && ai.poly_points == 40, "mini-digital kinds 2 and 3, 40 a batch");
    /* the map: C05 0x83 into junction view 0x13 of frame 3 (TopFrame3), 356x144, 60000 bytes at most */
    CHECK((c->area[CHS_AREA_MAP].kinds & CHS_KIND_BITMAP) && c->area[CHS_AREA_MAP].bmp.surface == 0x13 &&
              c->area[CHS_AREA_MAP].bmp.c05_format == 0x83 && c->area[CHS_AREA_MAP].bmp.nominal.w == 356 &&
              c->area[CHS_AREA_MAP].bmp.nominal.h == 144 && c->area[CHS_AREA_MAP].bmp.max_picture_bytes == 60000,
          "mini-digital map into junction view 0x13");
  }
  if (wa) {
    chs_profile_area_info(wa, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
    CHECK(ai.source == CHS_SRC_GUESSED && ai.width == 170 && ai.height == 120, "6wa HUD drawing size guessed");
    CHECK(ai.colours == 0 && ai.tone_day[CHS_TONE_ROUTE] == 4 && ai.tone_day[CHS_TONE_CONTEXT] == 3 &&
          ai.tone_day[CHS_TONE_EFFECT] == 5, "6wa: no table, tones of 1.5.2");
    chs_profile_area_info(wa, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &ai);
    CHECK(ai.source == CHS_SRC_PROFILE && ai.width == 170 && ai.height == 120, "6wa cluster box far corner, profile");
  }
}

static void test_iap2(void) {
  struct chs_guidance g;
  int rc;

  memset(&g, 0, sizeof g);
  rc = chs_from_iap2(&g, 1, -30, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_TURN && g.direction == CHS_DIR_LEFT && g.sharpness == CHS_SHARP_NORMAL, "iAP2 1 left");
  CHECK(g.source == CHS_NAVSRC_IAP2 && g.raw_type == 1 && g.angle == -30 && g.side == 0, "iAP2 1 fields");

  rc = chs_from_iap2(&g, 2, 30, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_TURN && g.direction == CHS_DIR_RIGHT, "iAP2 2 right");

  rc = chs_from_iap2(&g, 4, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_UTURN && g.direction == CHS_DIR_LEFT, "iAP2 4 U-turn right-hand");
  rc = chs_from_iap2(&g, 4, 0, 1);
  CHECK(rc == CHS_OK && g.direction == CHS_DIR_RIGHT && g.side == 1, "iAP2 4 U-turn left-hand");

  rc = chs_from_iap2(&g, 6, 90, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_ROUNDABOUT && g.junction == 1, "iAP2 6 enter roundabout");
  rc = chs_from_iap2(&g, 7, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_ROUNDABOUT_EXIT && g.junction == 1, "iAP2 7 exit roundabout");

  rc = chs_from_iap2(&g, 8, -40, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_RAMP_OFF && g.direction == CHS_DIR_LEFT, "iAP2 8 off-ramp");
  rc = chs_from_iap2(&g, 9, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_RAMP_ON && g.junction == 0, "iAP2 9 on-ramp");

  rc = chs_from_iap2(&g, 11, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_DEPART, "iAP2 11 start");
  rc = chs_from_iap2(&g, 12, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_ARRIVE, "iAP2 12 arrived");

  rc = chs_from_iap2(&g, 13, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_KEEP && g.direction == CHS_DIR_LEFT, "iAP2 13 keep left");
  rc = chs_from_iap2(&g, 14, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_KEEP && g.direction == CHS_DIR_RIGHT, "iAP2 14 keep right");

  rc = chs_from_iap2(&g, 15, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_FERRY, "iAP2 15 ferry");
  rc = chs_from_iap2(&g, 22, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_RAMP_OFF && g.direction == CHS_DIR_LEFT, "iAP2 22 highway exit left");

  rc = chs_from_iap2(&g, 28, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_ROUNDABOUT && g.exit_number == 1 && g.junction == 1, "iAP2 28 exit 1");
  rc = chs_from_iap2(&g, 46, 0, 0);
  CHECK(rc == CHS_OK && g.exit_number == 19, "iAP2 46 exit 19");

  rc = chs_from_iap2(&g, 47, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_TURN && g.direction == CHS_DIR_LEFT && g.sharpness == CHS_SHARP_SHARP, "iAP2 47 sharp left");
  rc = chs_from_iap2(&g, 50, 0, 0);
  CHECK(rc == CHS_OK && g.direction == CHS_DIR_RIGHT && g.sharpness == CHS_SHARP_SLIGHT, "iAP2 50 slight right");
  rc = chs_from_iap2(&g, 51, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_CONTINUE, "iAP2 51 change highway");
  rc = chs_from_iap2(&g, 53, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_FORK && g.direction == CHS_DIR_RIGHT, "iAP2 53 change highway right");

  rc = chs_from_iap2(&g, 54, 0, 0);
  CHECK(rc == CHS_E_ARG && g.maneuver == CHS_MAN_NONE, "iAP2 54 unknown");
  rc = chs_from_iap2(&g, 1000, 0, 0);
  CHECK(rc == CHS_E_ARG && g.maneuver == CHS_MAN_NONE, "iAP2 1000 unknown");
  CHECK(chs_from_iap2(NULL, 1, 0, 0) == CHS_E_ARG, "iAP2 NULL guidance");
}

static void test_android_auto(void) {
  struct chs_guidance g;
  int rc;

  memset(&g, 0, sizeof g);
  rc = chs_from_android_auto(&g, 1, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_DEPART && g.source == CHS_NAVSRC_ANDROID_AUTO && g.raw_type == 1, "AA 1 depart");
  rc = chs_from_android_auto(&g, 3, -20, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_TURN && g.sharpness == CHS_SHARP_SLIGHT && g.direction == CHS_DIR_LEFT, "AA 3 slight left");
  rc = chs_from_android_auto(&g, 4, 35, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_TURN && g.sharpness == CHS_SHARP_NORMAL && g.direction == CHS_DIR_RIGHT, "AA 4 turn right");
  rc = chs_from_android_auto(&g, 5, -120, 0, 0);
  CHECK(rc == CHS_OK && g.sharpness == CHS_SHARP_SHARP && g.direction == CHS_DIR_LEFT, "AA 5 sharp left");
  rc = chs_from_android_auto(&g, 6, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_UTURN, "AA 6 U-turn");
  rc = chs_from_android_auto(&g, 7, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_RAMP_ON, "AA 7 on-ramp");
  rc = chs_from_android_auto(&g, 8, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_RAMP_OFF, "AA 8 off-ramp");
  rc = chs_from_android_auto(&g, 9, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_FORK, "AA 9 fork");
  rc = chs_from_android_auto(&g, 10, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_MERGE, "AA 10 merge");
  rc = chs_from_android_auto(&g, 11, 0, 2, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_ROUNDABOUT && g.junction == 1 && g.exit_number == 2, "AA 11 roundabout enter");
  rc = chs_from_android_auto(&g, 12, 0, 3, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_ROUNDABOUT_EXIT && g.exit_number == 3, "AA 12 roundabout exit");
  rc = chs_from_android_auto(&g, 13, 0, 1, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_ROUNDABOUT && g.junction == 1, "AA 13 enter and exit");
  rc = chs_from_android_auto(&g, 14, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_CONTINUE, "AA 14 straight");
  rc = chs_from_android_auto(&g, 16, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_FERRY, "AA 16 ferry boat");
  rc = chs_from_android_auto(&g, 19, 0, 0, 0);
  CHECK(rc == CHS_OK && g.maneuver == CHS_MAN_ARRIVE, "AA 19 destination");

  rc = chs_from_android_auto(&g, 0, 0, 0, 0);
  CHECK(rc == CHS_E_ARG && g.maneuver == CHS_MAN_NONE, "AA 0 unknown");
  rc = chs_from_android_auto(&g, 15, 0, 0, 0);
  CHECK(rc == CHS_E_ARG && g.maneuver == CHS_MAN_NONE, "AA 15 unknown");
  rc = chs_from_android_auto(&g, 99, 0, 0, 0);
  CHECK(rc == CHS_E_ARG && g.maneuver == CHS_MAN_NONE, "AA 99 unknown");
  CHECK(chs_from_android_auto(NULL, 1, 0, 0, 0) == CHS_E_ARG, "AA NULL guidance");
}

int main(void) {
  test_lookup();
  test_most_tx();
  test_specific();
  test_drawing_areas();
  test_colours();
  test_iap2();
  test_android_auto();
  if (failures) {
    fprintf(stderr, "test_profiles: %d failure(s)\n", failures);
    return 1;
  }
  printf("test_profiles: all checks passed\n");
  return 0;
}
