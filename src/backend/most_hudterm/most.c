/* most.c - the most-hudterm back end: chs_backend_most.
 *
 * Displays map to HUDTerminal instances through the profile (display[d].most_inst: 0x00 or 0x02); a terminal serves one display.
 * Kept state in $CLUSTERHUD_HOME/state/: most_family, most_handles_00/_02, most_tx_00/_02, most_texts_00, most_marker.
 *
 * The back end draws nothing of its own: it shows the apps' drawings (draw.c), fitted to the unit. Its prefs are about the unit only
 * (looks - fill, blink, colours, outlines - are the apps' settings). Read at open (env.pref); the first two are docs/ARCHITECTURE.md's,
 * the hud_* ones carried over from nbtevo-carplay-advanced 1.5.2 with the same names and values:
 *   family            the family by name (a profile of src/profile), no detection
 *   most_tx           0, 2, 4: that transmission type always, no probation and no fallback; 1 and 3 (the other MOST High types of
 *                     the head unit's DSI) are taken as 2, the type every MOST High call goes with. Pictures (C05) never go as type 0,
 *                     whatever the value: with 0 they go as type 2 and only the other calls on the control channel (term.c)
 *   hud_comma         set: a comma in the distance stays a comma (else a point)
 *   hud_points        "<n>", 3..98: at most n points per polygon instead of the profile's figure (test switch; reported in area_info)
 *   hud_hide          "<handle> ...": up to 8 handles hidden with every picture (an F30 6WB's own bar 0x15 0x16)
 *   hud_text_enc      utf16 / utf8 / latin: that text coding always; roman: Hangul romanised from the start
 *   hud_text_handles  "<street> <distance> <unit>": the text handles instead of the profile's or learnt ones
 */
#include "most_int.h"

#define DEFAULT_HOME CHS_HOME_DEFAULT
#define COMP_BYTES (160u * 1024u)    /* one compressed picture per terminal: the 6WB's slot is 135,540 bytes */
#define SCRATCH_BYTES (512u * 1024u) /* rle32 of a 482 x 211 picture (the 6WB's box up to 0.5.15) needs 406,808 */

static struct most_ctx g_ctx;
static struct most_call g_queue[2][MOST_QUEUE];
static struct most_link *g_next_link;

void chs_most_use_link(struct most_link *l) { g_next_link = l; }

/* ---- helpers ---------------------------------------------------------------------------------------------------------- */

void most_changed(struct most_ctx *c, uint32_t what) { c->pending_chg |= what; }

/* the core's clock, else the monotonic clock (the clear helper runs without a core) */
uint32_t most_now(struct most_ctx *c)
{
  struct timespec ts;
  if (c->env.now_ms) return c->env.now_ms();
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (uint32_t)ts.tv_sec * 1000u + (uint32_t)ts.tv_nsec / 1000000u;
}

static void box_pref(struct most_ctx *c, const char *key, unsigned k);
static void box_user_apply(struct most_ctx *c);

int most_pref_word(struct most_ctx *c, const char *key, char *w, unsigned n)
{
  unsigned i = 0;
  w[0] = 0;
  if (!c->env.pref || c->env.pref(key, w, n) != 0) {
    w[0] = 0;
    return -1;
  }
  while (w[i] && w[i] != '\n' && w[i] != '\r') i++;
  w[i] = 0;
  return 0;
}

/* up to max numbers (decimal or 0x hex) from a switch; returns how many, -1 when not set */
int most_pref_num(struct most_ctx *c, const char *key, uint32_t *v, unsigned max)
{
  char b[96];
  const char *q = b;
  unsigned k = 0;
  if (!c->env.pref || c->env.pref(key, b, sizeof b) != 0) return -1;
  while (*q && k < max) {
    if (*q >= '0' && *q <= '9') {
      uint32_t x = 0;
      if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
        for (q += 2;; q++) {
          int h = *q >= '0' && *q <= '9' ? *q - '0' : *q >= 'a' && *q <= 'f' ? *q - 'a' + 10 : *q >= 'A' && *q <= 'F' ? *q - 'A' + 10 : -1;
          if (h < 0) break;
          x = x << 4 | (uint32_t)h;
        }
      } else {
        while (*q >= '0' && *q <= '9') x = x * 10 + (uint32_t)(*q++ - '0');
      }
      v[k++] = x;
    } else {
      q++;
    }
  }
  return (int)k;
}

const struct chs_profile_display *most_pd(struct most_ctx *c, const struct most_term *t)
{
  if (!c->prof || t->disp >= CHS_DISPLAYS) return 0;
  return &c->prof->display[t->disp];
}

/* Points in one AddPolygon: the profile's figure for the type in use (FAMILIES.md: 40 in a batch, 96 on the control channel, as 1.5.2;
 * mini-digital 10; chs_profile_poly_points, shared with the null back end), the switch hud_points over it; at most 98 (6 + 4 * 98
 * bytes: one record of at most MOST_REC_MAX). */
uint16_t most_poly_points(struct most_ctx *c, struct most_term *t)
{
  if (c->pts_pref) return c->pts_pref > 98 ? 98 : c->pts_pref;
  return chs_profile_poly_points(most_pd(c, t), term_tx(c, t));
}

static const struct chs_profile_area *area_of(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  const struct chs_profile_display *pd = most_pd(c, t);
  return pd && area < CHS_AREAS ? &pd->area[area] : 0;
}

/* Polygons in one picture: the profile's figure, at most what a drawing holds (CHS_DRAW_POLYS; with a colour change before each that
 * is at most 2 x 64 + the dozen calls around them, within the queue of MOST_QUEUE calls). Only GUIDANCE takes polygons: frame 3's
 * pictures (SIDE, MAP) are bitmaps. */
uint16_t most_poly_count(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  return chs_profile_poly_count(most_pd(c, t), area);
}

/* The shapes the profile says the unit takes (every MOST profile names them: 1.5.2's whole filled polygons, kind 3, concave as they
 * come; CHS_POLY_OUTLINE where the unit draws AddPolygon kind 2 - on a 6WB always grey, CHS_QUIRK_KIND2_GREY). */
uint8_t most_poly_flags(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  const struct chs_profile_area *pa = area_of(c, t, area);
  if (!most_poly_count(c, t, area)) return 0;
  return pa->poly_flags;
}

/* The text lines a drawing may fill: the profile's roles that have a handle on this terminal (learnt, kept, switch or profile). */
uint8_t most_text_roles(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  const struct chs_profile_area *pa = area_of(c, t, area);
  uint8_t r = 0, have;
  if (!pa || !(pa->kinds & CHS_KIND_DRAWING)) return 0;
  if (area == CHS_AREA_GUIDANCE)
    have = (uint8_t)((t->map.street ? 1u << CHS_TEXT_ROAD : 0) | (t->map.dist ? 1u << CHS_TEXT_DISTANCE : 0) |
                     (t->map.unit ? 1u << CHS_TEXT_UNIT : 0));
  else if (area == CHS_AREA_SIDE)
    have = (uint8_t)((t->names.side[0] ? 1u << CHS_TEXT_LINE1 : 0) | (t->names.side[1] ? 1u << CHS_TEXT_LINE2 : 0));
  else
    have = 0;
  r = pa->text_roles & have;
  return r;
}

/* The distance bar a drawing's bar value goes to: where the profile says the unit shows it (bmw-6wb: 0x227 on 0x35), on the set-up's
 * bar when one was learnt, else the profile's. 0: no bar here (CHS_QUIRK_NO_BAR: the F54 takes it and shows nothing). */
uint16_t most_bar_handle(struct most_ctx *c, struct most_term *t)
{
  const struct chs_profile_area *pa = area_of(c, t, CHS_AREA_GUIDANCE);
  const struct chs_profile_handles *h;
  if (c->mini_bar && c->mini && pa && (pa->kinds & CHS_KIND_DRAWING)) { /* switch mini_bar: the set-up's bar, else 0x16 */
    if (t->map.bar) return t->map.bar;
    h = most_handles(c, t);
    return h ? h->bar[1] : 0;
  }
  if (!pa || !pa->bar || (c->prof->quirks & CHS_QUIRK_NO_BAR)) return 0;
  if (t->map.bar) return t->map.bar;
  h = most_handles(c, t);
  return h ? h->bar[0] : 0;
}

/* Rows of the lane band under the picture buffer (switch lane_cells, families with lane cells: bmw-6wb, mini-f5x-hud), 0 none */
uint8_t most_lane_rows(struct most_ctx *c, struct most_term *t)
{
  const struct chs_profile_area *pa = area_of(c, t, CHS_AREA_GUIDANCE);
  return c->lane_cells && pa && pa->lane_cell[0] && pa->lane_cell[1] ? pa->lane_rows : 0;
}

/* The picture buffer a GUIDANCE drawing may use, in its own pixels: as measured (C04 on buffer A; not on the 6WB cluster, whose plane
 * has its own mapping), else the profile's, else the smallest that holds the arrow box (guessed: the 6WA "170x120 or larger"). */
void most_buffer(struct most_ctx *c, struct most_term *t, uint16_t *w, uint16_t *h, uint8_t *src)
{
  const struct chs_profile_area *pa = area_of(c, t, CHS_AREA_GUIDANCE);
  if (t->box_user && t->ubuf_w && t->ubuf_h) { /* hud_box mini / 6wa: their buffer, whatever was measured */
    *w = t->ubuf_w;
    *h = t->ubuf_h;
    *src = CHS_SRC_PROFILE;
  } else if (t->buf_w && t->buf_h && !(c->set6wb && t->inst != 2)) {
    *w = t->buf_w;
    *h = t->buf_h;
    *src = CHS_SRC_MEASURED;
  } else if (pa && pa->buf_w && pa->buf_h) {
    *w = pa->buf_w;
    *h = pa->buf_h;
    *src = t->box_src == CHS_SRC_GUESSED ? CHS_SRC_GUESSED : CHS_SRC_PROFILE;
  } else {
    int32_t x1 = (int32_t)t->box.x + t->box.w, y1 = (int32_t)t->box.y + t->box.h;
    *w = (uint16_t)(x1 > 0 ? x1 : 0);
    *h = (uint16_t)(y1 > 0 ? y1 : 0);
    *src = t->box_src == CHS_SRC_PROFILE && pa && pa->box.w ? CHS_SRC_PROFILE : CHS_SRC_GUESSED;
  }
  if (t->box_user) { /* the user's box always fits in what the app may draw on */
    int32_t x1 = (int32_t)t->box.x + t->box.w, y1 = (int32_t)t->box.y + t->box.h;
    if (x1 > *w) *w = (uint16_t)x1;
    if (y1 > *h) *h = (uint16_t)y1;
  }
  *h = (uint16_t)(*h + most_lane_rows(c, t)); /* the lane band continues the area downwards */
}

/* The default handles of a terminal: its display's in the profile (the display bound to it, else the one with its instance), else the
 * 6WA's (or the 6WB's in the 6WB layout) for a family without them (chs_profile_handles_of, shared with the null back end). */
const struct chs_profile_handles *most_handles(struct most_ctx *c, const struct most_term *t)
{
  return chs_profile_handles_of(c->prof, t->disp, t->inst, c->set6wb);
}

/* a terminal with nothing learnt or kept: the profile's handles */
void most_term_defaults(struct most_ctx *c, struct most_term *t)
{
  const struct chs_profile_handles *h = most_handles(c, t);
  most_map_defaults(&t->map, h);
  most_names_of(&t->map, h, &t->names);
  t->visible = t->map.bufB;
}

struct most_term *most_term_of_display(struct most_ctx *c, uint8_t d)
{
  unsigned i;
  if (d >= CHS_DISPLAYS) return 0;
  for (i = 0; i < 2; i++)
    if (c->term[i].disp == d) return &c->term[i];
  return 0;
}

static uint8_t slot_of(uint8_t inst) { return inst == 2 ? 1 : 0; }

/* Displays to terminals. A display's instance missing from the registry while the other one is there: that one is drawn on
 * (hud.h: "no 82/00 but an 82/02"). */
void most_bind_terms(struct most_ctx *c)
{
  unsigned d, i;
  for (i = 0; i < 2; i++) c->term[i].disp = 0xFF;
  for (d = 0; d < CHS_DISPLAYS; d++) {
    const struct chs_profile_display *pd = &c->prof->display[d];
    uint8_t s;
    struct most_term *t;
    if (pd->transport != CHS_TRANSPORT_MOST || (pd->most_inst != 0 && pd->most_inst != 2)) continue;
    s = slot_of(pd->most_inst);
    if (c->link->registry && !c->link->host_of[s] && c->link->host_of[1 - s] && c->term[1 - s].disp == 0xFF) s = (uint8_t)(1 - s);
    t = &c->term[s];
    if (t->disp != 0xFF) continue;
    t->disp = (uint8_t)d;
    t->used = 1;
    t->pace_ms = pd->pace_ms;
    if (!t->tx_kept) {
      t->tx = pd->most_tx == 0xFF ? 4 : MOST_TX_HIGH(pd->most_tx) ? MOST_TX_ASYNC : pd->most_tx;
      t->tx_state = TXS_PROBE;
    }
    if (t->box_src != CHS_SRC_MEASURED) {
      const struct chs_box *b = &pd->area[CHS_AREA_GUIDANCE].box;
      if (b->w && b->h) {
        t->box = *b;
        /* a guess of the profile's (the 6WB HUD's "?" box, the documented guess of profile_internal.h) is reported as such */
        t->box_src = pd->area[CHS_AREA_GUIDANCE].src ? pd->area[CHS_AREA_GUIDANCE].src : CHS_SRC_PROFILE;
      } else {
        /* no box in the profile (generic-most, bmw-l6bo, the 6WA's HUD): the 6WA cluster's (70,20)-(170,120), as hud.h drew in,
         * until a measurement fits one */
        const struct chs_profile *wa = chs_profile_find("bmw-6wa");
        if (wa) t->box = wa->display[CHS_DISPLAY_CLUSTER].area[CHS_AREA_GUIDANCE].box;
        t->box_src = CHS_SRC_GUESSED;
      }
    }
  }
  box_user_apply(c);
  for (i = 0; i < 2; i++) c->term[i].host = c->link->host_of[i];
}

void most_set_profile(struct most_ctx *c, const struct chs_profile *p, uint8_t source, const char *why)
{
  unsigned i;
  int changed_family = c->prof != p && !(c->prof == &c->gen && p && chs_seq(p->family, c->gen.family));
  if (!p) return;
  if (chs_seq(p->family, "generic-most")) {
    c->gen = *p;
    p = &c->gen;
  }
  c->prof = p;
  c->source = source;
  c->set6wb = (uint8_t)chs_seq(p->family, "bmw-6wb");
  c->mini = (uint8_t)chs_seq(p->family, "mini-f5x-hud");
  most_log(c, 1, "most: family %s (%s, %s)", p->family,
           source == CHS_SRC_MEASURED ? "measured" : source == CHS_SRC_PROFILE ? "profile" : "guessed", why);
  for (i = 0; i < 2; i++) {
    struct most_term *t = &c->term[i];
    /* CHS_QUIRK_TEXT_FIRST: the family's frames 11-13 layout (hudhandles.h textFirst), known before the set-up shows it: the
     * picture buffers are the set-up's fifth and sixth pictures */
    t->learn.text_first_known = (uint8_t)((p->quirks & CHS_QUIRK_TEXT_FIRST) != 0);
    if (t->learn.text_first_known && !t->learn.pics) t->learn.text_first = 1;
        if (changed_family && (t->shown || t->side_shown)) { /* the layout changed under it: drawn again (hud.h redrawSoon) */
      draw_forget(c, t);
      t->redraw_due = 1;
    }
    if (t->box_src == CHS_SRC_GUESSED) t->box_src = 0;
  }
  most_bind_terms(c);
  for (i = 0; i < 2; i++)
    if (c->term[i].disp < CHS_DISPLAYS && c->term[i].map_known < 2) {
      if (!c->term[i].map_known) { /* the family's handles (a guess replaced, or the 6WB layout), the text switches over them */
        most_term_defaults(c, &c->term[i]);
        term_text_override(c, &c->term[i]);
      }
      c->term[i].measure_due = 1;
    }
  if (source == CHS_SRC_MEASURED && !c->family_fixed) {
    char t[48];
    chs_scopy(t, p->family, sizeof t);
    chs_scat(t, " measured\n", sizeof t);
    most_state_write(c, "most_family", t);
  }
  most_changed(c, CHS_CHG_CAPS);
}

static void read_prefs(struct most_ctx *c)
{
  char w[24];
  uint32_t v[3];
  int i;
  c->pref_tx = -1;
  if (!most_pref_word(c, "most_tx", w, sizeof w) && w[0] >= '0' && w[0] <= '4' && !w[1]) {
    c->pref_tx = (int8_t)(w[0] - '0');
    if (MOST_TX_HIGH(c->pref_tx) && c->pref_tx != MOST_TX_ASYNC) {
      most_log(c, 1, "most: transmission type %d (switch most_tx %d: MOST High always goes as type %d)", MOST_TX_ASYNC, c->pref_tx, MOST_TX_ASYNC);
      c->pref_tx = MOST_TX_ASYNC;
    } else
      most_log(c, 1, "most: transmission type %d (switch most_tx)", c->pref_tx);
  }
  /* most_mix (on by default): on MOST High only the bitmap goes MOST High, the small calls on the control channel, as the BMW
   * navigation and Wayglass send them (2026-12-10: arrows seconds late with everything on type 1 while driving); most_mix 0:
   * every call with the MOST High type (2026-12-09 parked, type 1 redrew the guidance in 480 ms against type 0's 1200 ms) */
  c->tx_mix = 1;
  if (most_pref_word(c, "most_mix", w, sizeof w) == 0 && (w[0] == '0' || w[0] == '2') && !w[1]) c->tx_mix = (uint8_t)(w[0] - '0');
  if (!c->tx_mix) most_log(c, 1, "most: every call with the MOST High type (switch most_mix 0)");
  if (c->tx_mix == 2) most_log(c, 1, "most: small calls on type 0 beside the pictures as well (switch most_mix 2)");
  c->sel_poll = (uint8_t)(most_pref_word(c, "hud_sel_poll", w, sizeof w) == 0);
  /* navi_color_table 0..3 (bmw-6wb): the value coded in the cluster coding (9C8), block 3000 byte 42, mask 0x06 (NaviColorTable,
   * 2 bits), which the head unit cannot read but an installer app can read and write: 1 -> table 1, 2 -> table 2, 3 and 0 -> table 0 (the
   * cluster firmware's mapping, docs/HUD_COLOURS.md). The cluster and its HUD read the same coding byte: it picks the colour table
   * chs_area_info reports on both and the HUD's effect colour at night (most_tone). Without it: table 0, reported as guessed. */
  c->pref_ctab = -1;
  if (most_pref_word(c, "navi_color_table", w, sizeof w) == 0 && w[0] >= '0' && w[0] <= '3' && !w[1]) {
    c->pref_ctab = (int8_t)(w[0] == '3' ? 0 : w[0] - '0');
    most_log(c, 1, "most: bmw-6wb NaviColorTable %c: colour table %d (switch navi_color_table)", w[0], c->pref_ctab);
  }
  /* lane_cells 1 (bmw-6wb, mini-f5x-hud; off by default, untried with this service): a lane band under the picture (chs_area_info
   * lane_rows) whose polygons go into the unit's lane cells (6WB 0x23 / 0x24, MINI 9 / 10) instead of the picture buffer */
  c->lane_cells = (uint8_t)(most_pref_word(c, "lane_cells", w, sizeof w) == 0 && w[0] == '1' && !w[1]);
  if (c->lane_cells) most_log(c, 1, "most: lanes in the unit's own lane cells where the family has them (switch lane_cells)");
  /* mini_bar 1 (mini-f5x-hud, off by default): the distance bar 0x16 with PotentiometerSetRange 0..500 first. A MINI build drew it
   * in a car that way; our own F54 measurement saw 0x227 on 0x16 (and 0x09, 0x0a, 0x02, 0x15) taken and nothing shown, without
   * the range call (hence CHS_QUIRK_NO_BAR) */
  c->mini_bar = (uint8_t)(most_pref_word(c, "mini_bar", w, sizeof w) == 0 && w[0] == '1' && !w[1]);
  if (c->mini_bar) most_log(c, 1, "most: mini-f5x-hud distance bar 0x16 with its range 0..500 (switch mini_bar)");
  c->knav_off = (uint8_t)(most_pref_word(c, "kombi_nav", w, sizeof w) == 0 && w[0] == '0');
  if (c->knav_off) most_log(c, 0, "most: switch kombi_nav 0: the cluster's navigation view is not selected before pictures");
  c->pref_col = 0;
  if (most_pref_num(c, "bmp_colours", v, 1) == 1 && v[0] >= 1 && v[0] <= 255) { /* 1: no cut, all 32768 colours of RGB555 */
    c->pref_col = (uint8_t)v[0];
    most_log(c, 1, "most: bitmaps in %u colours (switch bmp_colours; 1 = no cut)", (unsigned)c->pref_col);
  }
  /* bmp_bits "R G B" (each 1..8): the bits a 32-bit (0x81, 6WB) picture keeps of each channel when no colour count cuts it; "8 8 8"
   * sends every colour (the profile's: 6WB 4 4 4, 4096 colours) */
  c->pref_bits = 0;
  if (most_pref_num(c, "bmp_bits", v, 3) == 3 && v[0] >= 1 && v[0] <= 8 && v[1] >= 1 && v[1] <= 8 && v[2] >= 1 && v[2] <= 8) {
    c->pref_bits = (uint16_t)(v[0] << 8 | v[1] << 4 | v[2]);
    most_log(c, 1, "most: 32-bit bitmaps with %u %u %u bits a channel (switch bmp_bits)", (unsigned)v[0], (unsigned)v[1], (unsigned)v[2]);
  }
  /* bmp_smooth 0 / 1: the 0x81 picture's smoothing before its cut off / on, whatever the profile says (0.5.12) */
  c->pref_smooth = 0;
  if (most_pref_word(c, "bmp_smooth", w, sizeof w) == 0 && (w[0] == '0' || w[0] == '1') && !w[1]) {
    c->pref_smooth = (uint8_t)(w[0] == '1' ? 2 : 1);
    most_log(c, 1, "most: 32-bit bitmaps smoothed before the cut: %s (switch bmp_smooth)", w[0] == '1' ? "on" : "off");
  }
  /* on by default since 0.5.2 (F54 2026-12-11: ~110 ms a picture instead of ~200, drawn cleanly); bmp_b2b 0 waits for the clear's
   * answer as before */
  c->pref_b2b = (uint8_t)!(most_pref_word(c, "bmp_b2b", w, sizeof w) == 0 && w[0] == '0' && !w[1]);
  if (!c->pref_b2b) most_log(c, 1, "most: a bitmap's clear answered before its picture (switch bmp_b2b 0)");
  /* batch_tx1 (test switch, untested in a car; nbtevo-carplay-advanced issue #46 branch, its hud_tx 1): type 4 batches go as our own
   * 0x300 block in one MOST High message (type 2), without the J5's batching and its timer (link_dsi.c) */
  c->link->batch_tx1 = (uint8_t)(most_pref_word(c, "batch_tx1", w, sizeof w) == 0 && w[0] == '1' && !w[1]);
  if (c->link->batch_tx1) most_log(c, 1, "most: type 4 batches as our own 0x300 blocks, transmission type 2 (switch batch_tx1)");
  /* tester switch: a C05 replaces the slot's whole picture (HMIEmu 2026-12-11: MINI digital, 6WA, 6WB, 200 in a row without a
   * clear), so after the first picture the RemoveAll is left out: one call per picture instead of two */
  {
    uint32_t n = 0;
    char *q = w;
    if (most_pref_word(c, "most_trace", w, sizeof w) == 0)
      while (*q >= '0' && *q <= '9') n = n * 10u + (uint32_t)(*q++ - '0');
    c->trace_left = n;
    if (n) most_log(c, 1, "most: DEV: the next %u HUD terminal calls and answers are logged (switch most_trace)", (unsigned)n);
  }
  /* 0x81 pictures as a layer of the changed pixels over the last whole one: always on (a switch value 0 is not taken), a layer is sent while it is at most 4 * 1006
   * bytes (four MOST High frames) and smaller than the whole picture; switch bmp_delta "<bytes> [map 0|1] [seconds]": a number = the
   * limit in bytes, the second number 0 leaves the map (video) out, the third is how often at least a whole picture goes as a new base
   * (default 10, 0 = only when a layer would not do). The new base brings the picture back after the HUD lost it: its off / on button
   * removes every picture and leaves frame 0x26 hidden (car, 6WB HUD of a BMW F33, issue 89), and a layer alone over nothing shows
   * only the pixels that changed. */
  c->pref_delta = 4u * 1006u;
  c->delta_map = 1;
  c->delta_base_s = 10;
  {
    int n = most_pref_num(c, "bmp_delta", v, 3);
    /* forced on: a 0 (off) is not taken; the number is only the size limit */
    if (n >= 1 && v[0]) c->pref_delta = v[0] > 60000u ? 60000u : v[0];
    if (n >= 2) c->delta_map = v[1] != 0;
    if (n == 3) c->delta_base_s = (uint16_t)(v[2] > 600u ? 600u : v[2]);
  }
  if (c->pref_delta) {
    static const uint32_t zero[16];
    struct chs_picture zp = { 0, 0, 4, 4, 16, zero, 0, 0, 0 };
    int n = chs_c05_rle32x(&zp, 0, 0, c->empty32, sizeof c->empty32, 0);
    if (n > 0)
      c->empty_n = (uint16_t)n;
    else
      c->pref_delta = 0;
  }
  if (c->pref_delta)
    most_log(c, 1, "most: 0x81 pictures of the junction view%s as a layer of what changed over the last whole one while it is at most %u bytes, a whole one at least every %u s (switch bmp_delta)",
             c->delta_map ? " and of the map" : "", (unsigned)c->pref_delta, (unsigned)c->delta_base_s);
  /* 0x83 pictures of the MINI F54 HUD as a layer: off by default (not seen in a car); switch bmp_delta16 "<bytes>" (same format as bmp_delta, "1" = the default size 4 * 1006) */
  c->pref_delta16 = 0;
  if (most_pref_num(c, "bmp_delta16", v, 1) == 1 && v[0]) c->pref_delta16 = v[0] == 1 ? 4u * 1006u : v[0] > 60000u ? 60000u : v[0];
  if (c->pref_delta16) most_log(c, 1, "most: 0x83 pictures as a layer of what changed over the last whole one while it is at most %u bytes (switch bmp_delta16)", (unsigned)c->pref_delta16);
  c->pref_layer = (uint8_t)(most_pref_word(c, "bmp_layer", w, sizeof w) == 0 && w[0] == '1' && !w[1]);
  if (c->pref_layer) most_log(c, 1, "most: DEV: a picture smaller than the box goes to the second surface, shown over the first (switch bmp_layer)");
  /* bmp_swap: every picture whole into the hidden surface of the pair, then shown with its frame (CHS_QUIRK_BMP_SWAP, the 6WB's);
   * "0" off (the 0.5.15 way: one surface, layers over it), "1" on for every family with two surfaces */
  c->pref_swap = -1;
  if (most_pref_word(c, "bmp_swap", w, sizeof w) == 0 && (w[0] == '0' || w[0] == '1') && !w[1]) {
    c->pref_swap = (int8_t)(w[0] - '0');
    most_log(c, 1, "most: pictures used in turn on two surfaces %s (switch bmp_swap)", c->pref_swap ? "on" : "off");
  }
  c->pref_noclear = (uint8_t)(most_pref_word(c, "bmp_noclear", w, sizeof w) == 0 && w[0] == '1' && !w[1]);
  if (c->pref_noclear) most_log(c, 1, "most: no clear before a bitmap once its slot shows one (switch bmp_noclear)");
  c->pref_bmp_tx4 = (uint8_t)(most_pref_word(c, "bmp_tx", w, sizeof w) == 0 && w[0] == '4' && !w[1]);
  if (c->pref_bmp_tx4) most_log(c, 1, "most: bitmaps in the type 4 batches, not MOST High (switch bmp_tx 4)");
  c->pref_seg = 0;
  if (most_pref_num(c, "bmp_seg", v, 1) == 1 && v[0] >= 16 && v[0] <= MOST_SEG_HIGH_MAX) {
    c->pref_seg = (uint16_t)v[0];
    most_log(c, 1, "most: bitmap segments of %u bytes on MOST High (switch bmp_seg)", (unsigned)c->pref_seg);
  }
  c->pref_seg_max = 0;
  if (most_pref_num(c, "bmp_seg_max", v, 1) == 1 && v[0] >= MOST_SEG_MAX_MIN && v[0] <= MOST_SEG_HIGH_MAX) {
    c->pref_seg_max = (uint16_t)v[0];
    most_log(c, 1, "most: bitmap segments of at most %u bytes (switch bmp_seg_max)", (unsigned)c->pref_seg_max);
  }
  /* call_wait (tester option "Wait time"): the next single call goes when the answer comes or after this many ms, whichever is first
   * (default: the profile's pace_ms, 100 ms everywhere); the F54 answers a C05 in about 100 ms (2026-12-11) */
  c->pref_wait = 0;
  if (most_pref_num(c, "call_wait", v, 1) == 1 && v[0] >= 1 && v[0] <= 1000) {
    c->pref_wait = (uint16_t)v[0];
    most_log(c, 1, "most: single calls %u ms apart at most, answered or not (switch call_wait)", (unsigned)c->pref_wait);
  }
  /* hud_fill, hud_blink, hud_colour, hud_outline and hud_convex of 1.5.2 are about looks: the apps' settings now. hud_box and
   * hud_box_2 are about the unit (where its picture shows whole): read here, as 1.5.x read them */
  box_pref(c, "hud_box", 0);
  box_pref(c, "hud_box_2", 1);
  c->comma = (uint8_t)(most_pref_word(c, "hud_comma", w, sizeof w) == 0);
  c->pts_pref = 0;
  if (most_pref_num(c, "hud_points", v, 1) == 1 && v[0] >= 3 && v[0] <= 98) {
    c->pts_pref = (uint16_t)v[0];
    most_log(c, 1, "most: at most %u points per polygon (switch hud_points)", (unsigned)v[0]);
  }
  for (i = 0; i < 2; i++) c->term[i].enc_fixed = -1;
  if (!most_pref_word(c, "hud_text_enc", w, sizeof w)) {
    int8_t e = -1;
    if (w[0] == 'u' && w[3] == '1') e = 0;          /* utf16 */
    else if (w[0] == 'u' && w[3] == '8') e = 1;     /* utf8 */
    else if (w[0] == 'u' && w[4] == '1') e = 0;     /* utf-16 */
    else if (w[0] == 'u' && w[4] == '8') e = 1;     /* utf-8 */
    else if (w[0] == 'l' || w[0] == 'i') e = 2;     /* latin, iso */
    else if (w[0] == 'r') c->term[0].roman = c->term[1].roman = 2;
    c->term[0].enc_fixed = c->term[1].enc_fixed = e;
  }
}

/* hud_box (k 0: the terminal drawn on; 82/00, or 82/02 when it is the only one) and hud_box_2 (k 1: 82/02 next to 82/00, the 6WB's
 * HUD copies), 1.5.x's switches with the same forms (hud.h chooseBox / readBox2):
 *   hud_box   "mini" (35,15)-(85,65) in a 120 x 72 buffer, "6wa" (70,20)-(170,120) in 170 x 120, "<x> <y> <size>" (ghackt's form, a
 *             square), "<x0> <y0> <x1> <y1>" (PR #13);
 *   hud_box_2 "full" (the 82/00 terminal's box unchanged) or "<x0> <y0> <x1> <y1>" (each side more than 8).
 * For a car whose cluster answers no size (F25 X3 issue #9: 0 x 0, hud_box mini verified there; MINI digital) and the profile's box
 * does not fit. The box then stays whatever a measurement says. */
static void box_pref(struct most_ctx *c, const char *key, unsigned k)
{
  char w[16];
  uint32_t v[4];
  int n;
  struct chs_box *b = &c->ubox[k];
  b->x = b->y = 0;
  b->w = b->h = 0;
  c->ubuf_w[k] = c->ubuf_h[k] = 0;
  if (k) c->ubox2_full = 0;
  if (most_pref_word(c, key, w, sizeof w) != 0 || !w[0]) return;
  if (!k && (w[0] == 'm' || w[0] == '6')) {
    int mini = w[0] == 'm';
    b->x = mini ? 35 : 70;
    b->y = mini ? 15 : 20;
    b->w = b->h = mini ? 50 : 100;
    c->ubuf_w[k] = mini ? 120 : 170;
    c->ubuf_h[k] = mini ? 72 : 120;
  } else if (k && w[0] == 'f') {
    c->ubox2_full = 1;
    most_log(c, 1, "most: 82/02 copies in the 82/00 terminal's box (switch hud_box_2 full)");
    return;
  } else if (w[0] >= '0' && w[0] <= '9') {
    n = most_pref_num(c, key, v, 4);
    if (!k && n == 3 && v[2] >= 10 && v[2] <= 400 && v[0] < 1000 && v[1] < 1000) {
      b->x = (int16_t)v[0];
      b->y = (int16_t)v[1];
      b->w = b->h = (uint16_t)v[2];
    } else if (n == 4 && v[2] > v[0] + (k ? 8u : 0u) && v[3] > v[1] + (k ? 8u : 0u) && v[2] < 1000 && v[3] < 1000) {
      b->x = (int16_t)v[0];
      b->y = (int16_t)v[1];
      b->w = (uint16_t)(v[2] - v[0]);
      b->h = (uint16_t)(v[3] - v[1]);
    }
  }
  if (b->w)
    most_log(c, 1, "most: arrow box (%d,%d) %ux%u (switch %s)", b->x, b->y, b->w, b->h, key);
  else
    most_log(c, 1, "most: switch %s '%s' not understood: ignored", key, w);
}

/* the user's box on the bound terminals (after most_bind_terms set the profile's) */
static void box_user_apply(struct most_ctx *c)
{
  unsigned i;
  for (i = 0; i < 2; i++) {
    struct most_term *t = &c->term[i];
    unsigned k = i == 1 && c->term[0].disp != 0xFF ? 1u : 0u;
    t->box_user = 0;
    t->ubuf_w = t->ubuf_h = 0;
    if (t->disp == 0xFF) continue;
    if (k && c->ubox2_full) {
      t->box = c->term[0].box;
      t->box_user = 1;
    } else if (c->ubox[k].w) {
      t->box = c->ubox[k];
      t->ubuf_w = c->ubuf_w[k];
      t->ubuf_h = c->ubuf_h[k];
      t->box_user = 1;
    }
    if (t->box_user) t->box_src = CHS_SRC_PROFILE;
  }
}

/* ---- the interface ---------------------------------------------------------------------------------------------------- */

static int most_open(const struct chs_env *env, void **ctx)
{
  struct most_ctx *c = &g_ctx;
  const char *home;
  unsigned i;
  if (c->opened) return -1;
  memset(c, 0, sizeof *c);
  if (env) c->env = *env;
  home = getenv("CLUSTERHUD_HOME");
  chs_scopy(c->home, home && *home ? home : DEFAULT_HOME, sizeof c->home);
  c->night = -1;
  c->hud_btn = -1;
  c->pref_ctab = -1;
  for (i = 0; i < 2; i++) {
    c->term[i].q = g_queue[i];
    term_init(c, &c->term[i], (uint8_t)i);
  }
  c->link = g_next_link ? g_next_link : most_link_default();
  g_next_link = 0;
  if (!c->link || c->link->open(c->link, &c->env) != 0) {
    most_log(c, 1, "most: no MOST service (%s)", c->link ? c->link->name : "no link");
    return -1;
  }
  if (!c->comp) {
    c->comp_n = COMP_BYTES;
    c->comp = (uint8_t *)malloc(2 * COMP_BYTES);
    c->scratch = (uint8_t *)malloc(SCRATCH_BYTES);
    c->scratch_n = c->scratch ? SCRATCH_BYTES : 0;
    if (!c->comp) c->comp_n = 0;
  }
  read_prefs(c);
  c->clear_only = (uint8_t)(g_most_clear_mode != 0);
  detect_start(c);
  c->opened = 1;
  most_log(c, 1, "most: open over %s", c->link->name);
  *ctx = c;
  return 0;
}

static void most_close(void *ctx)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  uint32_t t0 = most_now(c);
  unsigned i, k;
  /* a brief flush of what is queued (the core's last clear()), at most 300 ms */
  for (k = 0; k < 60 && chs_since(most_now(c), t0) < 300; k++) {
    struct most_rx rx;
    int busy = 0;
    while (c->link->poll(c->link, &rx)) term_on_rx(c, &rx);
    for (i = 0; i < 2; i++) {
      term_pump(c, &c->term[i]);
      if (c->term[i].qn) busy = 1;
    }
    if (!busy) break;
    usleep(5000);
  }
  most_state_unlink(c, "most_marker");
  c->link->close(c->link);
  free(c->dl_base);
  c->dl_base = 0;
  free(c->dl_lay);
  c->dl_lay = 0;
  free(c->comp);
  free(c->scratch);
  c->comp = c->scratch = 0;
  c->opened = 0;
}

static void most_tick(void *ctx)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_rx rx;
  unsigned i, round;
  if (!c->attached_logged && c->link->registered) {
    c->attached_logged = 1;
    most_log(c, 1, "most: MOST client registered, device %04x", c->link->self);
  }
  if (c->link->registry && (c->term[0].host != c->link->host_of[0] || c->term[1].host != c->link->host_of[1])) {
    uint16_t was[2];
    was[0] = c->term[0].host;
    was[1] = c->term[1].host;
    most_log(c, 1, "most: registry: 82/00 at %04x, 82/02 at %04x", c->link->host_of[0], c->link->host_of[1]);
    most_bind_terms(c);
    /* a terminal at another device, or back: its picture buffer's size is asked again (a new series, PR #37) */
    for (i = 0; i < 2; i++)
      if (c->term[i].host && c->term[i].host != was[i] && c->term[i].map_known) c->term[i].measure_due = 1;
    most_changed(c, CHS_CHG_CAPS);
  }
  for (round = 0; round < 8; round++) {
    int n = 0;
    while (c->link->poll(c->link, &rx)) {
      term_on_rx(c, &rx);
      n++;
    }
    detect_step(c);
    factory_step(c);
    for (i = 0; i < 2; i++) {
      draw_step(c, &c->term[i]);
      term_pump(c, &c->term[i]);
    }
    if (!n) break;
  }
  /* call_wait below the core's tick: the waits run here, at most 40 ms a tick, so 10 or 20 ms really are 10 or 20 ms */
  if (c->pref_wait && c->pref_wait < 50) {
    uint32_t t0 = most_now(c);
    for (round = 0; round < 16; round++) {
      int left = -1, l;
      for (i = 0; i < 2; i++)
        if ((l = term_wait_left(c, &c->term[i])) >= 0 && (left < 0 || l < left)) left = l;
      if (left < 0 || chs_since(most_now(c), t0) + left > 40) break;
      if (left > 0) usleep((unsigned)left * 1000u);
      while (c->link->poll(c->link, &rx)) term_on_rx(c, &rx);
      for (i = 0; i < 2; i++) term_pump(c, &c->term[i]);
    }
  }
  if (c->pending_chg && c->env.changed) {
    uint32_t w = c->pending_chg;
    c->pending_chg = 0;
    c->env.changed(c->env.core, w);
  }
}

static uint8_t available(struct most_ctx *c, struct most_term *t)
{
  return (uint8_t)(t && t->host && c->link->registered && (c->det == DET_DONE || c->det == DET_GUESS) && t->tx_state != TXS_FAILED);
}

static void most_caps(void *ctx, struct chs_caps *caps)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  unsigned d, a;
  chs_scopy(caps->family, c->prof->family, sizeof caps->family);
  if (c->night >= 0) caps->night = (uint8_t)c->night;
  for (d = 0; d < CHS_DISPLAYS; d++) {
    const struct chs_profile_display *pd = &c->prof->display[d];
    struct chs_display_caps *dc = &caps->display[d];
    struct most_term *t = most_term_of_display(c, (uint8_t)d);
    uint8_t av, any = 0;
    if (pd->transport != CHS_TRANSPORT_MOST || !t) continue;
    if (c->link->registry && !t->host) continue; /* the registry is known and has no terminal for it: not installed */
    av = available(c, t);
    for (a = 0; a < CHS_AREAS; a++) {
      struct chs_area_caps *ac = &dc->area[a];
      /* video_* are not offered on MOST; guidance as data is never drawn here (the apps send drawings) */
      uint8_t k = pd->area[a].kinds & (uint8_t)~(CHS_KIND_VIDEO | CHS_KIND_GUIDANCE);
      ac->installed = k;
      ac->allowed = k;
      ac->available = av ? k : 0;
      /* pictures never go as type 0: none while type 2 does not carry them on this terminal (0.5.17) */
      if ((k & CHS_KIND_BITMAP) && !draw_bmp_ok(c, t, (uint8_t)a)) ac->available &= (uint8_t)~CHS_KIND_BITMAP;
      ac->shares = pd->area[a].shares;
      any |= k;
    }
    dc->installed = (uint8_t)(any != 0);
    dc->allowed = dc->installed;
    dc->available = (uint8_t)(dc->installed && av);
    dc->transport = CHS_TRANSPORT_MOST;
    dc->most_tx = term_tx(c, t);
    dc->factory = t->factory_last;
    dc->source = c->source;
    dc->either_or = pd->either_or;
    dc->width = pd->width;
    dc->height = pd->height;
  }
}

/* The palette index a tone is drawn in: the profile's (chs_profile_tone), except the bmw-6wb HUD's effect at night (and while day /
 * night is not known) on colour table 2, where 6 is white and 5 the dark orange (D43C00) next to the route's FC5C00: 5 there. On
 * tables 0 and 1 it stays 6 (dark orange on table 0, white on table 1, which has no dark orange at night). */
uint8_t most_tone(const struct most_ctx *c, const struct chs_profile_display *pd, uint8_t tone, int night)
{
  uint8_t v = chs_profile_tone(pd, tone, night);
  if (c->set6wb && c->prof && pd == &c->prof->display[CHS_DISPLAY_HUD] && tone == CHS_TONE_EFFECT && night != 0 && c->pref_ctab == 2)
    return 5;
  return v;
}

static const struct chs_profile *most_profile(void *ctx) { return ((struct most_ctx *)ctx)->prof; }

/* What a drawing may be here. GUIDANCE: the whole picture buffer (polygons, the frame's three texts, the bar where the unit shows it),
 * BMW's arrow box as a hint, the limits of the transmission type in use (they change when it falls back: CHS_CHG_CAPS). SIDE: frame
 * 3's texts (its pictures are bitmaps: no polygons). Never GUIDANCE as data: this unit draws nothing by itself. */
/* Starts from what the profile says (chs_profile_area_info: the same figures the null back end reports for this family) and puts in
 * what this terminal has measured or learnt: the buffer and arrow box, the text handles, the bar, the limits of the type in use. */
static int most_area_info(void *ctx, uint8_t d, uint8_t a, struct chs_area_info *out)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  const struct chs_profile_display *pd;
  const struct chs_profile_area *pa;
  struct most_term *t;
  unsigned i, r;
  uint8_t src;
  if (d >= CHS_DISPLAYS || a >= CHS_AREAS) return CHS_E_ARG;
  t = most_term_of_display(c, d);
  if (!t) return CHS_E_UNSUPPORTED;
  pd = &c->prof->display[d];
  pa = &pd->area[a];
  chs_profile_area_info(c->prof, d, a, out);
  out->installed = pa->kinds & (uint8_t)~(CHS_KIND_VIDEO | CHS_KIND_GUIDANCE);
  out->allowed = out->installed;
  out->available = available(c, t) ? out->installed : 0;
  if ((out->installed & CHS_KIND_BITMAP) && !draw_bmp_ok(c, t, a)) out->available &= (uint8_t)~CHS_KIND_BITMAP; /* never as type 0 */
  src = c->source;
  if (!(out->installed & CHS_KIND_DRAWING)) {
    out->source = src;
    return CHS_OK;
  }
  if (a == CHS_AREA_GUIDANCE) {
    uint8_t bsrc;
    most_buffer(c, t, &out->width, &out->height, &bsrc);
    src = bsrc == CHS_SRC_MEASURED ? bsrc : t->box_src ? t->box_src : c->source;
    out->arrow = t->box;
    out->bar = (uint8_t)(most_bar_handle(c, t) != 0);
    out->lane_rows = most_lane_rows(c, t);
  }
  /* bmw-6wb: the colour table of the coded NaviColorTable (switch navi_color_table) in place of the profile's table 0, and the tones
   * as most_tone draws them; from the coding, so no longer a guess */
  if (c->set6wb && c->pref_ctab >= 0 && out->colours && d < 2) {
    for (i = 0; i < out->colours && i < 12; i++) {
      out->palette_day[i] = chs_bmw_6wb_palette[d][c->pref_ctab][0][i];
      out->palette_night[i] = chs_bmw_6wb_palette[d][c->pref_ctab][1][i];
    }
  }
  if (out->colours)
    for (i = 0; i < 3; i++) {
      out->tone_day[i] = most_tone(c, pd, (uint8_t)i, 0);
      out->tone_night[i] = most_tone(c, pd, (uint8_t)i, 1);
    }
  /* a palette picked by coding the head unit cannot read is never more than a guess, whatever was measured */
  if (out->colours && pd->palette_src == CHS_SRC_GUESSED && !(c->set6wb && c->pref_ctab >= 0)) src = CHS_SRC_GUESSED;
  out->source = src;
  out->text_roles = most_text_roles(c, t, a);
  for (r = out->text_roles, i = 0; r; r >>= 1) i += r & 1u;
  out->text_slots = pa->text_slots ? pa->text_slots : (uint8_t)i;
  out->poly_flags = most_poly_flags(c, t, a);
  out->poly_count = most_poly_count(c, t, a);
  out->poly_points = out->poly_count ? most_poly_points(c, t) : 0; /* limits follow the type in use */
  out->refresh_ms = draw_refresh_ms(c, t, a);
  return CHS_OK;
}

/* the colour count of a picture's median cut, the same rule for 0x81 and 0x83 pictures (0x81 had none up to 0.5.10) */
uint8_t most_bmp_colours(const struct most_ctx *c, const struct chs_profile_bitmap *b, const struct chs_picture *p)
{
  if (c->pref_col) return c->pref_col == 1 ? 0 : c->pref_col;
  if (!p) return 0;
  if (p->colours) return p->colours == 1 ? 0 : p->colours;
  return b->colours;
}

/* a 0x81 picture's fixed cut (bits kept a channel, 0xRGB) when no count cuts it: the switch bmp_bits, else the profile's */
uint16_t most_bmp_bits(const struct most_ctx *c, const struct chs_profile_bitmap *b)
{
  if (b->c05_format != 0x81) return 0;
  return c->pref_bits ? (c->pref_bits == 0x888 ? 0 : c->pref_bits) : b->rgb_bits;
}

/* whether a 0x81 picture is smoothed before its fixed cut: the switch bmp_smooth, else the profile's */
uint8_t most_bmp_smooth(const struct most_ctx *c, const struct chs_profile_bitmap *b)
{
  if (b->c05_format != 0x81) return 0;
  return c->pref_smooth ? (uint8_t)(c->pref_smooth == 2) : b->smooth;
}

static void fill_probe(struct most_ctx *c, struct most_term *t, const struct chs_profile_bitmap *b, struct chs_bitmap_info *out)
{
  uint8_t tx;
  uint32_t seg, est;
  memset(out, 0, sizeof *out);
  if (!b->supported) return;
  seg = bmp_seg_bytes(c, t, b, &tx); /* type 2, or 4 in the batch; 0: type 2 does not carry pictures here and none goes as type 0 */
  if (!seg) return;
  out->supported = 1;
  out->source = CHS_SRC_PROFILE;
  out->native_format = b->native_format;
  out->colours = most_bmp_colours(c, b, 0);
  out->transparency = b->transparency;
  out->replaces = b->replaces;
  out->slots = b->slots;
  out->nominal = b->nominal;
  out->x_min = b->x_min;
  out->y_min = b->y_min;
  out->x_max = b->x_max;
  out->y_max = b->y_max;
  out->extended = b->extended;
  out->nominal_covers = b->nominal_covers;
  out->extended_covers = b->extended_covers;
  out->max_picture_bytes = b->max_picture_bytes;
  out->video = 0; /* video_* are not offered on MOST: an app sends pictures */
  out->most_tx = tx == MOST_TX_TERM ? term_tx(c, t) : tx;
  out->max_segment_bytes = seg;
  if (t->bmp_meas == 2 && !b->nominal_fixed) {
    out->nominal.x = 0;
    out->nominal.y = 0;
    out->nominal.w = t->bmp_w;
    out->nominal.h = t->bmp_h;
    out->source = CHS_SRC_MEASURED;
  }
  if (t->bmp_calls) { /* the last picture sent */
    out->calls_per_picture = t->bmp_calls;
    out->ms_per_picture = t->bmp_ms;
  } else {
    /* an average picture compresses to about a quarter of its 16-bit size; one call a segment plus 4 to show it; the control
     * channel takes a call about every 110 ms (the MINI: about 2 s at 18 calls, car), type 1 about 40 ms (emulated MINI: 3
     * segments in 111 ms), a type 4 batch of two segments about 100 ms */
    uint32_t calls, ms;
    est = (uint32_t)out->nominal.w * out->nominal.h * (b->c05_format == 0x81 ? 4u : 2u) / 4u;
    calls = seg ? chs_udiv(est + seg - 1, seg) + 4 : 0;
    ms = MOST_TX_HIGH(tx) ? calls * 40 : term_tx(c, t) == 4 ? calls * 50 : calls * 110;
    out->calls_per_picture = (uint16_t)(calls > 65535 ? 65535 : calls);
    out->ms_per_picture = (uint16_t)(ms > 65535 ? 65535 : ms);
  }
}

static int most_bitmap_probe(void *ctx, uint8_t d, uint8_t a, struct chs_bitmap_info *out)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_term *t;
  const struct chs_profile_bitmap *b;
  uint16_t surf;
  uint8_t q[3];
  if (d >= CHS_DISPLAYS || a >= CHS_AREAS) return CHS_E_ARG;
  t = most_term_of_display(c, d);
  if (!t) {
    memset(out, 0, sizeof *out);
    return 1;
  }
  b = &c->prof->display[d].area[a].bmp;
  fill_probe(c, t, b, out);
  if (!out->supported || t->bmp_meas >= 2 || b->nominal_fixed) return 1;
  if (t->bmp_meas == 1) return 0;
  if (!available(c, t)) return 1;
  /* ImageGetSize on the surface, both forms (the F54 answers [h], the 6WB [h][01]) */
  surf = b->surface ? (uint16_t)b->surface : t->names.jv[0];
  q[0] = (uint8_t)(surf >> 8);
  q[1] = (uint8_t)surf;
  q[2] = 1;
  t->bmp_meas = 1;
  t->bmp_err = 0;
  term_call(c, t, F_GETSIZE, q, 2, MOST_TX_TERM, 0);
  term_call(c, t, F_GETSIZE, q, 3, MOST_TX_TERM, 0);
  term_end_group(t);
  term_pump(c, t);
  return 0;
}

static int most_factory_active(void *ctx, uint8_t d)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_term *t = most_term_of_display(c, d);
  return t ? t->factory_last : 0;
}

static int most_show_drawing(void *ctx, uint8_t d, uint8_t a, const struct chs_drawing *dr, struct chs_limit *lim)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_term *t = most_term_of_display(c, d);
  if (!t || a >= CHS_AREAS || !dr) return CHS_E_ARG;
  if (!(c->prof->display[d].area[a].kinds & CHS_KIND_DRAWING)) return CHS_E_UNSUPPORTED;
  return draw_show(c, t, a, dr, lim);
}

static int most_show_bitmap(void *ctx, uint8_t d, uint8_t a, const struct chs_picture *p, struct chs_limit *lim)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_term *t = most_term_of_display(c, d);
  if (!t || a >= CHS_AREAS || !p) return CHS_E_ARG;
  if (!(c->prof->display[d].area[a].kinds & CHS_KIND_BITMAP)) return CHS_E_UNSUPPORTED;
  if (!available(c, t)) return CHS_E_BUSY;
  return draw_bitmap(c, t, a, p, lim);
}

static int most_video_start(void *ctx, uint8_t d, uint8_t a, const struct chs_video *v)
{
  (void)ctx, (void)d, (void)a, (void)v;
  return CHS_E_UNSUPPORTED;
}
static int most_video_push(void *ctx, uint8_t d, uint8_t a, const struct chs_video *v)
{
  (void)ctx, (void)d, (void)a, (void)v;
  return CHS_E_UNSUPPORTED;
}
static void most_video_stop(void *ctx, uint8_t d, uint8_t a) { (void)ctx, (void)d, (void)a; }

static int most_busy(void *ctx, uint8_t d, uint8_t a)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_term *t = most_term_of_display(c, d);
  if (!t) return 0;
  return t->bs.active || draw_busy(c, t, a) ? 1 : 0;
}

static void most_clear(void *ctx, uint8_t d, uint8_t a)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_term *t = most_term_of_display(c, d);
  if (!t || a >= CHS_AREAS) return;
  if (a == CHS_AREA_GUIDANCE) {
    t->have_d = 0;
    t->draw_due = 0;
    if (!t->side_n) t->redraw_due = 0;
    if (t->shown || t->dirty) draw_clear(c, t);
  } else {
    if (a == CHS_AREA_SIDE && (t->side_shown || t->side_n)) draw_side_clear(c, t);
    draw_bitmap_clear(c, t, a);
  }
  if (!t->shown && !t->side_shown && !t->bmp_shown[0] && !t->bmp_shown[1] && !t->bmp_shown[2]) t->dirty = 0;
  term_pump(c, t);
}

static void most_forget(void *ctx, uint8_t d)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_term *t = most_term_of_display(c, d);
  if (t) draw_forget(c, t);
}

/* What tools/most_clear needs if the service dies: per terminal drawn on, its instance, device and handles. */
static void most_leave_marker(void *ctx)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  char m[200];
  unsigned i, n = 0;
  m[0] = 0;
  for (i = 0; i < 2; i++) {
    const struct most_term *t = &c->term[i];
    char line[96];
    unsigned k;
    if (t->disp >= CHS_DISPLAYS || !t->host) continue;
    k = chs_scopy(line, "most ", sizeof line);
    k += chs_dec(line + k, t->inst);
    line[k++] = ' ';
    k += chs_dec(line + k, t->host);
    line[k++] = ' ';
    line[k] = 0;
    most_map_format(&t->map, line + k, sizeof line - k);
    chs_scat(m, line, sizeof m);
    n++;
  }
  if (n) most_state_write(c, "most_marker", m);
}

/* CHS_M_SEEN: a MOST message the HMI plugin saw. Through the same path as our link's messages (term.c observe), so the three
 * factory signs, the navigation's set-up answers and CarPlay's night mode work as they would if our client saw the bus. The
 * service's own calls come back this way too (the HMI sees them as well): is_ours() drops them by function, length and hash. */
static void most_seen(void *ctx, const struct chs_seen *m)
{
  struct most_ctx *c = (struct most_ctx *)ctx;
  struct most_rx rx;
  if (!c->opened) return;
  rx.src = m->src;
  rx.dst = m->dst;
  rx.fb = m->fb;
  rx.inst = m->inst;
  rx.op = m->op;
  rx.normal = 1; /* the sender forwards only normal messages, never the send status of one of its own */
  rx.fkt = m->fkt;
  rx.n = m->n;
  rx.full = m->full;
  rx.hash = m->hash;
  rx.d = m->d;
  term_on_seen(c, &rx);
}

const struct chs_backend chs_backend_most = {
  .name = "most-hudterm",
  .open = most_open,
  .close = most_close,
  .tick = most_tick,
  .caps = most_caps,
  .profile = most_profile,
  .area_info = most_area_info,
  .bitmap_probe = most_bitmap_probe,
  .factory_active = most_factory_active,
  .show_guidance = 0, /* guidance data is never drawn on MOST: the apps send drawings */
  .show_drawing = most_show_drawing,
  .show_bitmap = most_show_bitmap,
  .video_start = most_video_start,
  .video_push = most_video_push,
  .video_stop = most_video_stop,
  .busy = most_busy,
  .clear = most_clear,
  .forget = most_forget,
  .navi_here = 0,
  .leave_marker = most_leave_marker,
  .seen = most_seen,
};
