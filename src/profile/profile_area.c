/* profile_area.c - an area's description from the profile alone, shared by the back ends (package H). See profile_area.h.
 * Integer only, no division by a variable, no allocation (docs/BUILD_RULES.md).
 */
#include "../port/chs_port.h"
#include "profile_area.h"

uint8_t chs_src_weaker(uint8_t a, uint8_t b)
{
  if (!a) a = CHS_SRC_PROFILE;
  if (!b) b = CHS_SRC_PROFILE;
  return a > b ? a : b; /* CHS_SRC_MEASURED 1 < PROFILE 2 < GUESSED 3 */
}

static int has_handles(const struct chs_profile_display *pd) { return pd && pd->handles.frame && pd->handles.buf_a; }

const struct chs_profile_handles *chs_profile_handles_of(const struct chs_profile *p, uint8_t d, uint8_t inst, int layout6wb)
{
  const struct chs_profile *f;
  unsigned i;
  if (p && d < CHS_DISPLAYS && has_handles(&p->display[d])) return &p->display[d].handles;
  for (i = 0; p && i < CHS_DISPLAYS; i++)
    if (p->display[i].transport == CHS_TRANSPORT_MOST && p->display[i].most_inst == inst && has_handles(&p->display[i]))
      return &p->display[i].handles;
  f = chs_profile_find(layout6wb ? "bmw-6wb" : "bmw-6wa");
  return f ? &f->display[CHS_DISPLAY_CLUSTER].handles : 0;
}

void chs_profile_names_of(uint16_t frame, const struct chs_profile_handles *h, struct chs_profile_names *n)
{
  int wide = frame >= 0x17 && frame < 0x26;
  const struct chs_profile *fp = chs_profile_find(wide ? "bmw-6wb" : "bmw-6wa");
  const struct chs_profile_handles *f = fp ? &fp->display[CHS_DISPLAY_HUD].handles : 0;
  n->frame3 = h && h->frame3 ? h->frame3 : f ? f->frame3 : 0;
  n->jv[0] = h && h->junction[0] ? h->junction[0] : f ? f->junction[0] : 0;
  n->jv[1] = h && h->junction[1] ? h->junction[1] : f ? f->junction[1] : 0;
  n->side[0] = h && h->frame3_text[0] ? h->frame3_text[0] : f ? f->frame3_text[0] : 0;
  n->side[1] = h && h->frame3_text[1] ? h->frame3_text[1] : f ? f->frame3_text[1] : 0;
}

uint8_t chs_profile_tone(const struct chs_profile_display *pd, uint8_t tone, int night)
{
  if (!pd || tone > CHS_TONE_EFFECT) return 0;
  return night == 0 ? pd->tone_day[tone] : pd->tone_night[tone];
}

uint16_t chs_profile_poly_points(const struct chs_profile_display *pd, uint8_t tx)
{
  const struct chs_profile_area *pa = pd ? &pd->area[CHS_AREA_GUIDANCE] : 0;
  uint16_t n = pa ? (tx == 4 ? pa->poly_points_batch : pa->poly_points_ctrl) : 0;
  if (!n) n = 96;
  return n > 98 ? 98 : n;
}

uint16_t chs_profile_poly_count(const struct chs_profile_display *pd, uint8_t area)
{
  const struct chs_profile_area *pa;
  if (!pd || area != CHS_AREA_GUIDANCE || pd->transport != CHS_TRANSPORT_MOST) return 0;
  pa = &pd->area[area];
  if (!(pa->kinds & CHS_KIND_DRAWING)) return 0;
  return pa->poly_count && pa->poly_count < CHS_DRAW_POLYS ? pa->poly_count : CHS_DRAW_POLYS;
}

uint16_t chs_profile_refresh_ms(const struct chs_profile_display *pd, uint8_t area, uint8_t tx, uint16_t pace_ms)
{
  uint32_t calls = area == CHS_AREA_GUIDANCE ? 12 : 2;
  if (pd && area < CHS_AREAS && pd->area[area].refresh_ms) return pd->area[area].refresh_ms;
  if (tx == 4) return 100;
  if (tx == 1) return (uint16_t)(calls * 40);
  return (uint16_t)(calls * (pace_ms ? pace_ms : 100));
}

uint8_t chs_profile_text_roles(const struct chs_profile *p, uint8_t d, uint8_t area)
{
  const struct chs_profile_display *pd;
  const struct chs_profile_handles *h;
  struct chs_profile_names n;
  uint8_t have = 0;
  if (!p || d >= CHS_DISPLAYS || area >= CHS_AREAS) return 0;
  pd = &p->display[d];
  if (!(pd->area[area].kinds & CHS_KIND_DRAWING)) return 0;
  if (pd->transport != CHS_TRANSPORT_MOST) return pd->area[area].text_roles;
  h = chs_profile_handles_of(p, d, pd->most_inst, strcmp(p->family, "bmw-6wb") == 0);
  if (!h) return 0;
  if (area == CHS_AREA_GUIDANCE) {
    have = (uint8_t)((h->street ? 1u << CHS_TEXT_ROAD : 0) | (h->dist ? 1u << CHS_TEXT_DISTANCE : 0) |
                     (h->unit ? 1u << CHS_TEXT_UNIT : 0));
  } else if (area == CHS_AREA_SIDE) {
    chs_profile_names_of(h->frame, h, &n);
    have = (uint8_t)((n.side[0] ? 1u << CHS_TEXT_LINE1 : 0) | (n.side[1] ? 1u << CHS_TEXT_LINE2 : 0));
  }
  return pd->area[area].text_roles & have;
}

void chs_profile_area_info(const struct chs_profile *p, uint8_t d, uint8_t area, struct chs_area_info *out)
{
  const struct chs_profile_display *pd;
  const struct chs_profile_area *pa;
  unsigned i, r, nc;
  uint8_t tx;
  memset(out, 0, sizeof *out);
  out->source = CHS_SRC_PROFILE;
  if (!p || d >= CHS_DISPLAYS || area >= CHS_AREAS) return;
  pd = &p->display[d];
  pa = &pd->area[area];
  out->installed = pa->kinds;
  if (pd->transport != CHS_TRANSPORT_MOST) {
    /* the unit draws by itself (SOME/IP): the profile's figures as they are, no palette */
    out->width = pa->box.w;
    out->height = pa->box.h;
    out->text_slots = pa->text_slots;
    out->text_chars = pa->text_chars;
    out->text_roles = pa->text_roles;
    out->bar = pa->bar;
    out->lanes = pa->lanes;
    out->poly_flags = pa->poly_flags;
    out->poly_points = pa->poly_points_batch;
    out->poly_count = pa->poly_count;
    out->refresh_ms = pa->refresh_ms;
    return;
  }
  if (!(pa->kinds & CHS_KIND_DRAWING)) return; /* a MOST area without drawings: its kinds only (bitmaps: chs_bitmap_probe) */
  tx = pd->most_tx == 0xFF ? 4 : pd->most_tx;
  if (area == CHS_AREA_GUIDANCE) {
    /* the whole picture buffer, until measured the profile's (or the box's far corner); BMW's arrow box inside it */
    out->width = pa->buf_w ? pa->buf_w : (uint16_t)(pa->box.x + pa->box.w > 0 ? pa->box.x + pa->box.w : 0);
    out->height = pa->buf_h ? pa->buf_h : (uint16_t)(pa->box.y + pa->box.h > 0 ? pa->box.y + pa->box.h : 0);
    out->arrow = pa->box;
    out->source = chs_src_weaker(out->source, pa->src);
    if (pa->bar && !(p->quirks & CHS_QUIRK_NO_BAR)) {
      const struct chs_profile_handles *h = chs_profile_handles_of(p, d, pd->most_inst, strcmp(p->family, "bmw-6wb") == 0);
      out->bar = (uint8_t)(h && h->bar[0]);
    }
  }
  /* other areas (SIDE): texts on frame 3 only, no polygons, size 0 x 0 (FAMILIES.md "What apps send"); frame 3's surface size is
   * the bitmap's (chs_bitmap_probe) */
  out->text_roles = chs_profile_text_roles(p, d, area);
  for (r = out->text_roles, i = 0; r; r >>= 1) i += r & 1u;
  out->text_slots = pa->text_slots ? pa->text_slots : (uint8_t)i;
  out->text_chars = pa->text_chars ? pa->text_chars : 32; /* FAMILIES "Text length: 32 characters a line" (1.5.2) */
  out->lanes = pa->lanes;
  out->poly_count = chs_profile_poly_count(pd, area);
  out->poly_flags = out->poly_count ? pa->poly_flags : 0;
  out->poly_points = out->poly_count ? chs_profile_poly_points(pd, tx) : 0;
  out->refresh_ms = chs_profile_refresh_ms(pd, area, tx, pd->pace_ms);
  if (out->poly_count) {
    /* the unit's colour table and the tones, where polygons are drawn */
    nc = pd->colours > 12 ? 12u : pd->colours;
    out->colours = (uint8_t)nc;
    for (i = 0; i < nc; i++) {
      out->palette_day[i] = pd->palette_day[i];
      out->palette_night[i] = pd->palette_night[i];
    }
    for (i = 0; i < 3; i++) {
      out->tone_day[i] = pd->tone_day[i];
      out->tone_night[i] = pd->tone_night[i];
    }
    /* a table picked by coding the head unit cannot read (6WB) is a guess: the area says so. A table from the profile does not
     * weaken a measured size (the size is what source mostly answers for) */
    if (nc && pd->palette_src == CHS_SRC_GUESSED) out->source = CHS_SRC_GUESSED;
  }
}
