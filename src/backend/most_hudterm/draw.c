/* draw.c - what goes on a terminal: the apps' drawings (moved from hud.h drawPicture, drawManeuver, drawClear, setText, polygon),
 * frame 3's texts, bitmaps as C05 into the junction view (hudvideo.h of the altscreen-showui branch), and the texts' handles learnt
 * from the navigation (learnTexts).
 *
 * Nothing here decides how anything looks: a drawing comes from an app (or the helper of src/draw linked into it) in the area's own
 * pixels, is fitted to the unit (src/render chs_fit_drawing: point limits of the transmission type in use, convex pieces, the first
 * point off a straight edge), its tones become the unit's palette indexes (day / night), its text lines go to the frame's texts, its
 * bar value to the distance bar where the unit shows one; then the calls 1.5.2 made for a picture go out. With type 0 forced (switch
 * most_tx 0) and the drawing of 1.5.2's arrow the calls of one terminal are, call by call, the ones 1.5.2 sends there (tests/most
 * golden lists). Effects (fill, blink) are the apps': they send the next drawing; refresh_ms tells them what that costs here.
 */
#include "most_int.h"

/* ---- colours ------------------------------------------------------------------------------------------------------------- */
/* The unit's colour index for each tone: the profile's tone_day / tone_night (chs_profile_tone), the very numbers chs_area_info
 * reports, so an app can look the colour up in the palette. The BMW navigation's route colour 4 on 6WA, F54 and 6WB alike (JayJay's
 * 6WB recording: 21B 04 / 0A); context grey 3 (F54; 0x0A, the first choice, is transparent there); effect orange 5 (F54). On a 6WB
 * the effect is 11 (orange FC4400 by day, dark orange C43800 at night on all three cluster tables, docs/HUD_COLOURS.md, issue #54),
 * and on the 6WB's HUD at night or while the HMI has not said, 6 (1.5.2 hudFill: 11 is the route's own orange there). An app that
 * wants another colour names a palette index itself (chs_draw_poly.colour). */
static uint8_t tone_colour(struct most_ctx *c, const struct chs_profile_display *pd, uint8_t tone)
{
  return chs_profile_tone(pd, tone, c->night);
}
static uint8_t colour_of(struct most_ctx *c, const struct chs_profile_display *pd, const struct chs_draw_poly *p)
{
  if (p->colour) return (uint8_t)(p->colour - 1);
  return tone_colour(c, pd, p->tone);
}

/* ---- calls --------------------------------------------------------------------------------------------------------------- */

static void be16(uint8_t *o, uint16_t v)
{
  o[0] = (uint8_t)(v >> 8);
  o[1] = (uint8_t)v;
}
/* handle 0 is no instance ("instance 0 is forbidden", the navigation's trace): a text switched off by hud_text_handles */
static void call_h(struct most_ctx *c, struct most_term *t, uint16_t fkt, uint16_t h)
{
  uint8_t d[2];
  if (!h) return;
  be16(d, h);
  term_call(c, t, fkt, d, 2, MOST_TX_TERM, 0);
}
static void call_hb(struct most_ctx *c, struct most_term *t, uint16_t fkt, uint16_t h, uint8_t b)
{
  uint8_t d[3];
  if (!h) return;
  be16(d, h);
  d[2] = b;
  term_call(c, t, fkt, d, 3, MOST_TX_TERM, 0);
}
static void switch_vis(struct most_ctx *c, struct most_term *t, uint16_t hide, uint16_t show)
{
  uint8_t d[4];
  be16(d, hide);
  be16(d + 2, show);
  term_call(c, t, F_SWITCHVIS, d, 4, MOST_TX_TERM, 0);
}

/* ---- texts --------------------------------------------------------------------------------------------------------------- */
/* 1.3.9 (issue #26: Chinese street names showed as "?????" on a 6WB cluster and its HUD): which coding a 6WB text goes in when it
 * does not fit ISO-8859-15: UTF-16 first (the 6WA's and the MINI's own coding, which showed Cyrillic there), then UTF-8 if the
 * cluster refuses that, then ISO-8859-15 (only what it has; the rest left out, never '?'). Latin-only texts keep 01, JayJay's
 * verified 6WB coding. A family with text_coding 0 always gets UTF-16 (the MINI F54 shows Latin with diacritics and Cyrillic in it,
 * tested in the car with "ZD Bul" in those letters). Switch hud_text_enc: utf16 / utf8 / latin fixed, roman.
 * 1.3.11 (st1ng issue #27, Korea): a text with Hangul refused within 3 s: the texts again with Hangul romanized (Revised
 * Romanization, syllable by syllable, each word capitalised: Gangnamdaero). */
enum { ENC16 = 0, ENC8 = 1, ENCLAT = 2 };

static int is_hangul(uint32_t ch) { return ch >= 0xac00 && ch <= 0xd7a3; }

/* One character of a text for the cluster's font (0: left out). Typographic characters that apps put into street names (Yandex
 * Navi's street names stopped showing while Apple's and Google's did, 2026-11-18; a cluster may refuse a text with a character its
 * font lacks) become their plain forms. A comma: in the distance a point (hud_comma: the comma; ghackt issue #12, "1,5 km" showed
 * as "1 5 km" on an F31), elsewhere a space. */
static uint32_t cluster_char(struct most_ctx *c, uint32_t ch, int dist)
{
  if (ch == ',') return dist ? (c->comma ? ',' : '.') : ' ';
  if (ch < 0x20 || ch == 0x7f || (ch >= 0x80 && ch < 0xa0) || ch > 0xffff) return ' ';
  if (ch == 0xa0 || (ch >= 0x2000 && ch <= 0x200a) || ch == 0x202f || ch == 0x205f || ch == 0x3000) return ' ';
  if (ch == 0xad || (ch >= 0x200b && ch <= 0x200f) || (ch >= 0x202a && ch <= 0x202e) || (ch >= 0x2060 && ch <= 0x2069) || ch == 0xfeff)
    return 0;
  if ((ch >= 0x2010 && ch <= 0x2015) || ch == 0x2212) return '-';
  if (ch == 0x2018 || ch == 0x2019 || ch == 0x201a || ch == 0x2032) return '\'';
  if (ch == 0x201c || ch == 0x201d || ch == 0x201e || ch == 0xab || ch == 0xbb) return '"';
  if (ch == 0x2026) return '.';
  return ch;
}

/* handle, coding (00 UTF-16BE, 01 ISO-8859-15, 02 UTF-8), the text (at most 32 characters), its end (00 00 / 00) */
static void set_text(struct most_ctx *c, struct most_term *t, uint16_t h, const char *s)
{
  const struct chs_profile_display *pd = most_pd(c, t);
  uint32_t cp[32], k = 0, i;
  int latin = 1, hangul = 0, enc;
  uint8_t d[2 + 1 + 32 * 3 + 2]; /* the most a text takes: 32 characters of three UTF-8 bytes */
  uint32_t n = 0;
  const uint8_t *q = (const uint8_t *)s;
  if (!h) return;
  while (*q && k < 32) {
    uint32_t ch = *q++, more = 0;
    if (ch >= 0xf0) {
      ch &= 0x07;
      more = 3;
    } else if (ch >= 0xe0) {
      ch &= 0x0f;
      more = 2;
    } else if (ch >= 0xc0) {
      ch &= 0x1f;
      more = 1;
    } else if (ch >= 0x80) {
      ch = ' ';
    }
    for (; more && (*q & 0xc0) == 0x80; more--) ch = ch << 6 | (*q++ & 0x3f);
    ch = more ? ' ' : cluster_char(c, ch, h == t->map.dist);
    if (!ch) continue;
    if (ch > 0xff && ch != 0x20ac) latin = 0;
    cp[k++] = ch;
  }
  /* which coding: Hangul is the one thing that is not Latin and is romanised (switch roman, or after a refusal), so with roman on it
   * does not count against ISO-8859-15 */
  for (i = 0; i < k; i++)
    if (is_hangul(cp[i])) hangul = 1;
  if (t->roman && hangul) {
    latin = 1;
    for (i = 0; i < k; i++)
      if (!is_hangul(cp[i]) && cp[i] > 0xff && cp[i] != 0x20ac) latin = 0;
    hangul = 0;
  }
  if (hangul) t->hangul_ms = most_now(c) | 1u;
  if (pd && pd->text_coding == 1)
    enc = latin ? ENCLAT : t->enc_fixed >= 0 ? t->enc_fixed : t->enc_step;
  else if (pd && pd->text_coding == 2)
    enc = ENC8;
  else
    enc = ENC16;
  be16(d, h);
  n = 2;
  d[n++] = (uint8_t)(enc == ENC16 ? 0 : enc == ENC8 ? 2 : 1);
  {
    /* every coding by src/render's chs_text_encode2 (1.5.2's bytes: ISO-8859-15 leaves out what it lacks, one space between the parts
     * that are kept; Hangul romanised when this terminal was told to). The characters chosen above (commas, 32 at most) go in as
     * UTF-8; the result is cut to 32 characters as 1.5.2 does after romanising. */
    char u8[32 * 3 + 1];
    uint8_t tb[512];
    uint32_t m = 0, chars = 0, o = 0;
    int r;
    for (i = 0; i < k; i++) {
      uint32_t ch = cp[i];
      if (ch < 0x80)
        u8[m++] = (char)ch;
      else if (ch < 0x800) {
        u8[m++] = (char)(0xc0 | ch >> 6);
        u8[m++] = (char)(0x80 | (ch & 0x3f));
      } else {
        u8[m++] = (char)(0xe0 | ch >> 12);
        u8[m++] = (char)(0x80 | (ch >> 6 & 0x3f));
        u8[m++] = (char)(0x80 | (ch & 0x3f));
      }
    }
    u8[m] = 0;
    r = chs_text_encode2(u8, (uint8_t)(enc == ENC16 ? 0 : enc == ENC8 ? 2 : 1), t->roman ? CHS_TEXT_ROMAN : 0, tb, sizeof tb);
    while (r > 0 && o < (uint32_t)r) {
      uint32_t step = enc == ENC16 ? 2 : enc == ENC8 ? (tb[o] < 0x80 ? 1u : tb[o] < 0xe0 ? 2u : 3u) : 1u;
      if (chars == 32) break;
      chars++;
      o += step;
    }
    if (o > (uint32_t)r) o = (uint32_t)r;
    if (enc == ENCLAT)
      while (o > 0 && tb[o - 1] == ' ') o--; /* a cut can leave a space at the end */
    memcpy(d + n, tb, o);
    n += o;
  }
  d[n++] = 0;
  if (enc == ENC16) d[n++] = 0;
  if (pd && pd->text_coding == 1 && enc != ENCLAT) t->wide_ms = most_now(c) | 1u;
  term_call(c, t, F_SETTEXT, d, n, MOST_TX_TERM, 0);
}

/* a SetText on this terminal was refused: if a wide one went out just before, the next coding (auto only) */
void text_refused(struct most_ctx *c, struct most_term *t, uint32_t now)
{
  if (!t->roman && t->hangul_ms && chs_since(now, t->hangul_ms) <= 3000) {
    t->roman = 1;
    t->hangul_ms = 0;
    t->wide_ms = 0;
    t->text_redo = 1;
    most_log(c, 0, "most: 82/%02x refused a text with Hangul: Hangul romanized next (switch hud_text_enc roman)", t->inst);
    return;
  }
  if (t->enc_fixed >= 0 || !t->wide_ms || chs_since(now, t->wide_ms) > 3000 || t->enc_step >= ENCLAT) return;
  t->enc_step++;
  t->wide_ms = 0;
  t->text_redo = 1;
  most_log(c, 0, t->enc_step == ENC8 ? "most: 82/%02x refused a text in UTF-16: UTF-8 next"
                                     : "most: 82/%02x refused a text in UTF-8: ISO-8859-15 only, the rest left out", t->inst);
}

/* ---- the navigation's text handles (1.5.0, issue #28) ---------------------------------------------------------------------- */
/* A HUD-only install starts long after the navigation's set-up, so a cluster whose texts are not on the 6WA profile's 2 / 3 / 4 stays
 * without street and distance. The BMW F06 (analog cluster, windscreen HUD, 82/00 only) refused text 3; its owner found the
 * navigation's texts from the HUD's answers to it while it guided (0x0c, 0x10, 0x0d): street, distance, unit, in that order whenever
 * a maneuver changes, the distance alone in between. Three different handles answered within 500 ms are a maneuver's texts, taken
 * once the middle one is also the one answered most, only while our own texts are refused (2 refusals) and the navigation uses
 * exactly three text handles. Never on a 6WB, over hud_text_handles or over a set-up's map. Kept in state/most_texts_00. */
void text_seen(struct most_term *t, uint16_t h, uint32_t now)
{
  uint32_t i = 0;
  int k;
  while (i < t->ts_k && i < 8 && t->ts_h[i] != h) i++;
  if (i == t->ts_k && t->ts_k < 8) {
    t->ts_h[i] = h;
    t->ts_cnt[i] = 0;
    t->ts_k++;
  } else if (i >= 8) {
    t->ts_k = 9;
  }
  if (i < 8) t->ts_cnt[i]++;
  for (k = 0; k < 2; k++) {
    t->ts_last[k] = t->ts_last[k + 1];
    t->ts_last_ms[k] = t->ts_last_ms[k + 1];
  }
  t->ts_last[2] = h;
  t->ts_last_ms[2] = now;
  if (++t->ts_last_n >= 3 && t->ts_last[0] != t->ts_last[1] && t->ts_last[1] != t->ts_last[2] && t->ts_last[0] != t->ts_last[2] &&
      now - t->ts_last_ms[0] <= 500) {
    for (k = 0; k < 3; k++) t->ts_order[k] = t->ts_last[k];
    t->ts_burst = 1;
  }
}

int learn_texts(struct most_ctx *c, struct most_term *t)
{
  uint32_t best = 0, i;
  int clear = 1;
  char txt[40];
  unsigned n;
  if (t->texts_learnt || c->set6wb || t->map_known || t->text_fixed || t->text_no < 2 || !t->ts_burst || t->ts_k != 3) return 0;
  for (i = 1; i < 3; i++)
    if (t->ts_cnt[i] > t->ts_cnt[best]) best = i;
  for (i = 0; i < 3; i++)
    if (i != best && t->ts_cnt[i] >= t->ts_cnt[best]) clear = 0;
  if (!clear || t->ts_h[best] != t->ts_order[1]) {
    if (!t->ts_said) {
      t->ts_said = 1;
      most_log(c, 1, "most: the navigation's texts on %u %u %u, the one updated most is not the middle one: not taken",
               (unsigned)t->ts_order[0], (unsigned)t->ts_order[1], (unsigned)t->ts_order[2]);
    }
    return 0;
  }
  t->map.street = t->ts_order[0];
  t->map.dist = t->ts_order[1];
  t->map.unit = t->ts_order[2];
  t->texts_learnt = 1;
  n = chs_dec(txt, t->map.street);
  txt[n++] = ' ';
  n += chs_dec(txt + n, t->map.dist);
  txt[n++] = ' ';
  n += chs_dec(txt + n, t->map.unit);
  txt[n++] = '\n';
  txt[n] = 0;
  if (t->slot == 0) most_state_write(c, "most_texts_00", txt);
  most_log(c, 1, "most: texts on street %u, distance %u, unit %u (learnt from the BMW navigation's texts)", (unsigned)t->map.street,
           (unsigned)t->map.dist, (unsigned)t->map.unit);
  return 1;
}

/* ---- drawings ------------------------------------------------------------------------------------------------------------ */

static uint16_t other_buf(const struct most_term *t, uint16_t b) { return b == t->map.bufA ? t->map.bufB : t->map.bufA; }

/* AddPolygon kinds: 3 filled in the fill colour (0x21B), 2 a closed line in the line colour (0x218) and the line width (0x219). A
 * profile with CHS_POLY_OUTLINE lets outlines through (mini-digital: kinds 2 and 3; bmw-6wb, where kind 2 is always grey 9C9C9C,
 * CHS_QUIRK_KIND2_GREY: the colour is ignored there, so no 0x218 is sent). The width is 1.5.1's for the 6WB's outlines (JayJay: 6 looks right, 0x16 far
 * too thick); a picture without outlines keeps 1.5.2's width 0 and sends no line colour. */
#define KIND_FILLED 3
#define KIND_LINE 2
#define LINE_WIDTH 6

static int ready(struct most_ctx *c, struct most_term *t)
{
  return (c->det == DET_DONE || c->det == DET_GUESS) && t->host && c->link->registered && !t->measuring && !t->measure_due &&
         t->tx_state != TXS_FAILED;
}

static int set_limit(struct chs_limit *lim, int r, uint8_t what, int32_t l, int32_t asked)
{
  if (lim) {
    memset(lim, 0, sizeof *lim);
    lim->what = what;
    lim->limit = l;
    lim->asked = asked;
  }
  return r;
}

/* How the unit takes polygons in a GUIDANCE drawing now: the whole buffer, points per polygon by the transmission type in use */
static void fit_of(struct most_ctx *c, struct most_term *t, struct chs_fit *f)
{
  uint16_t w, h;
  uint8_t src, flags = most_poly_flags(c, t, CHS_AREA_GUIDANCE);
  memset(f, 0, sizeof *f);
  most_buffer(c, t, &w, &h, &src);
  f->box.w = w;
  f->box.h = h;
  f->max_points = most_poly_points(c, t);
  f->max_polys = most_poly_count(c, t, CHS_AREA_GUIDANCE);
  f->convex_only = (uint8_t)!(flags & CHS_POLY_CONCAVE);
  f->straight_first = (uint8_t)((c->prof->quirks & CHS_QUIRK_POLY_FIRST_POINT) != 0);
  f->outline_only = (uint8_t)!(flags & CHS_POLY_FILLED);
}

/* characters of a UTF-8 text (bytes that do not continue one); -1 when it has no end within its 96 bytes */
static int text_chars_of(const char *s, unsigned cap)
{
  unsigned i;
  int n = 0;
  for (i = 0; i < cap && s[i]; i++)
    if (((uint8_t)s[i] & 0xc0) != 0x80) n++;
  return i < cap ? n : -1;
}

/* Everything the unit cannot take is refused with its limit, nothing is changed silently (include/clusterhud.h chs_draw). */
static int check_drawing(struct most_ctx *c, struct most_term *t, uint8_t area, const struct chs_drawing *d, struct chs_limit *lim)
{
  const struct chs_profile_display *pd = most_pd(c, t);
  uint8_t roles = most_text_roles(c, t, area), flags = most_poly_flags(c, t, area);
  uint16_t maxp = most_poly_count(c, t, area);
  unsigned i, ncol = pd && pd->colours ? (pd->colours > 12 ? 12u : pd->colours) : 12u;
  int maxc = pd && area < CHS_AREAS && pd->area[area].text_chars ? pd->area[area].text_chars : 32; /* 1.5.2: at most 32 a text */
  int n, r;
  if (lim) memset(lim, 0, sizeof *lim);
  if (d->n_poly > CHS_DRAW_POLYS || d->n_pt > CHS_DRAW_POINTS || d->n_text > CHS_DRAW_TEXTS) return CHS_E_ARG;
  for (i = 0; i < d->n_text; i++) {
    const struct chs_draw_text *x = &d->text[i];
    if (x->role >= 8 || !(roles & (1u << x->role))) return set_limit(lim, CHS_E_UNSUPPORTED, CHS_LIM_TEXT, roles, x->role);
    n = text_chars_of(x->text, sizeof x->text);
    if (n < 0) return CHS_E_ARG;
    if (n > maxc) return set_limit(lim, CHS_E_TOO_BIG, CHS_LIM_TEXT, maxc, n);
  }
  if (d->bar != CHS_DRAW_NO_BAR && !(area == CHS_AREA_GUIDANCE && most_bar_handle(c, t))) return CHS_E_UNSUPPORTED;
  if (d->n_poly > maxp) return set_limit(lim, CHS_E_TOO_BIG, CHS_LIM_POLYS, maxp, d->n_poly);
  for (i = 0; i < d->n_poly; i++) {
    const struct chs_draw_poly *p = &d->poly[i];
    int filled = (p->flags & CHS_DRAW_FILLED) != 0;
    if ((uint32_t)p->first + p->n > d->n_pt || p->n < 3 || p->tone > CHS_TONE_EFFECT) return CHS_E_ARG;
    if (p->colour && (unsigned)(p->colour - 1) >= ncol) return CHS_E_ARG;
    if ((filled && !(flags & CHS_POLY_FILLED)) || (!filled && !(flags & CHS_POLY_OUTLINE))) return CHS_E_UNSUPPORTED;
  }
  if (!d->n_poly) return CHS_OK;
  {
    struct chs_fit f;
    fit_of(c, t, &f);
    r = chs_fit_check(d, &f, lim);
    if (r != CHS_OK) return r;
    r = chs_fit_drawing(d, &f, &c->drawing); /* what will go out must fit as well (pieces over the polygon count) */
    if (r < 0) return lim && !lim->what ? set_limit(lim, r, CHS_LIM_POLYS, f.max_polys, d->n_poly) : r;
  }
  return CHS_OK;
}

/* the text of a role in a drawing, "" when it has none (a drawing is the whole picture) */
static const char *text_of(const struct chs_drawing *d, uint8_t role)
{
  unsigned i;
  const char *s = "";
  for (i = 0; i < d->n_text && i < CHS_DRAW_TEXTS; i++)
    if (d->text[i].role == role) s = d->text[i].text;
  return s;
}

/* the fitted polygons and the palette indexes they go in: a picture is drawn again only when this changes */
static uint32_t key_of(struct most_ctx *c, const struct chs_profile_display *pd, const struct chs_drawing *d)
{
  uint32_t h = 2166136261u;
  unsigned i, j;
#define MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
  MIX(d->n_poly);
  for (i = 0; i < d->n_poly; i++) {
    const struct chs_draw_poly *p = &d->poly[i];
    MIX(colour_of(c, pd, p));
    MIX(p->flags & CHS_DRAW_FILLED);
    MIX(p->n);
    for (j = 0; j < p->n && p->first + j < d->n_pt; j++) {
      MIX((uint16_t)d->pt[p->first + j].x);
      MIX((uint16_t)d->pt[p->first + j].y);
    }
  }
#undef MIX
  return h;
}

/* one picture into buffer buf (emptied first), in the drawing's order; the fill colour as the BMW navigation sets it first */
static void draw_picture(struct most_ctx *c, struct most_term *t, uint16_t buf, const struct chs_drawing *dr)
{
  const struct chs_profile_display *pd = most_pd(c, t);
  uint8_t cur = tone_colour(c, pd, CHS_TONE_ROUTE), lcur = 0xFF, lines = 0;
  unsigned i, j, maxp = most_poly_points(c, t);
  for (i = 0; i < dr->n_poly; i++)
    if (!(dr->poly[i].flags & CHS_DRAW_FILLED)) lines = 1;
  call_h(c, t, F_REMOVEALL, buf);
  call_hb(c, t, F_LINEWIDTH, buf, lines ? LINE_WIDTH : 0);
  call_hb(c, t, F_FILLCOLOR, buf, cur);
  for (i = 0; i < dr->n_poly; i++) {
    uint8_t d[6 + 4 * 99];
    const struct chs_draw_poly *p = &dr->poly[i];
    unsigned k = p->n, first = p->first, line = !(p->flags & CHS_DRAW_FILLED), close;
    uint8_t col = colour_of(c, pd, p);
    if (k < 3 || k > 98 || first + k > dr->n_pt) continue;
    if (line && col != lcur && !(c->prof->quirks & CHS_QUIRK_KIND2_GREY)) { /* KIND2_GREY (6WB): kind 2 is always grey, the line
                                                                               * colour would change nothing: not sent (0.5.11) */
      lcur = col;
      call_hb(c, t, F_LINECOLOR, buf, col);
    } else if (!line && col != cur) {
      cur = col;
      call_hb(c, t, F_FILLCOLOR, buf, col);
    }
    /* a line is closed by its first point again (1.5.1's outlines), where that point still fits the unit's limit */
    close = line && k + 1 <= maxp ? 1u : 0u;
    be16(d, buf);
    be16(d + 2, (uint16_t)i);
    d[4] = line ? KIND_LINE : KIND_FILLED;
    d[5] = (uint8_t)(k + close);
    for (j = 0; j < k + close; j++) {
      const struct chs_pt *q = &dr->pt[first + (j < k ? j : 0)];
      be16(d + 6 + 4 * j, (uint16_t)q->x);
      be16(d + 8 + 4 * j, (uint16_t)q->y);
    }
    term_call(c, t, F_POLYGON, d, 6 + 4 * (k + close), MOST_TX_TERM, 0);
  }
}

/* The buffer now shown: SwitchVisibility [hide][show], as the navigation does on every family. Up to 0.5.10 a 6WB also got
 * SetVisibility 1 / 0 of both planes after it (nbtevo-carplay-advanced 1.3.2, a precaution copied from nbt-android-auto's sender,
 * which draws with SetVisibility alone and never sends the swap): nothing showed the 6WB needed both, and it cost two calls a
 * picture, four with the HUD copy. */
static void show_buf(struct most_ctx *c, struct most_term *t, uint16_t old, uint16_t now)
{
  switch_vis(c, t, old, now);
}

/* PR #39: the compact HUD's native bars overlay the speed when no navigation set-up supplies their handles (an F30 6WB with a
 * 126 x 77 buffer 5). Only a positive size answer on this terminal identifies them. IN CODE: 0x15 / 0x16 and the 126 x 77 size
 * (a generic-most terminal; FAMILIES.md has no row for this HUD, its bars are the mini-f5x-hud row's numbers). */
static int compact_bars(struct most_ctx *c, struct most_term *t)
{
  const struct most_map *m = &t->map;
  return !c->set6wb && t->pic5 == (126u << 16 | 77) && m->frame == 1 && m->street == 2 && m->dist == 3 && m->unit == 4 &&
         m->bufA == 5 && m->bufB == 6 && (!m->bar || m->bar == 0x15 || m->bar == 0x16);
}

static const uint16_t *text_handle(struct most_term *t, unsigned k)
{
  return k == 0 ? &t->map.street : k == 1 ? &t->map.dist : &t->map.unit;
}

/* 1 while one of the terminal's bitmap areas shows a picture or one is going out: the bar stays hidden then */
static int bmp_up(const struct most_term *t)
{
  unsigned a;
  for (a = 0; a < CHS_AREAS; a++)
    if (t->bmp_shown[a]) return 1;
  return t->bs.active == 1;
}

/* The bar hidden with one call, unless it is known hidden already (last_bar -1). */
static void bar_off(struct most_ctx *c, struct most_term *t)
{
  uint16_t bh = most_bar_handle(c, t);
  if (bh && t->last_bar != -1) call_hb(c, t, F_SETVIS, bh, 0);
  t->last_bar = -1;
}

/* The distance bar: PotentiometerSetValue 0x227 [handle][i32 value][02] (docs FAMILIES bmw-6wb, JayJay's 6WB sender), shown with
 * 204; hidden with 204 when the drawing has no bar or a bitmap is up. Sent only when it changes (0.5.11; up to 0.5.10 the value and
 * its 204 went again with every whole picture): last_bar is the value sent, -1 hidden, -2 not known (a new terminal, after a
 * forget), where the first drawing sends what it wants once. The frame's own bar of a unit that shows no value of ours, and the
 * compact HUD's bars, are hidden once in the same way (bars_hid). */
static void set_bar(struct most_ctx *c, struct most_term *t, const struct chs_drawing *in)
{
  uint16_t bh = most_bar_handle(c, t);
  int want = in->bar != CHS_DRAW_NO_BAR && !bmp_up(t);
  if (!t->bars_hid) {
    /* The frame's distance bar (its handle known from the set-up) on a unit that shows no value of ours: it would show whatever the
     * cluster has (an F30 6WB showed a bar over the speed, PR #13): hidden. */
    if (!bh && t->map.bar) call_hb(c, t, F_SETVIS, t->map.bar, 0);
    if (compact_bars(c, t)) {
      call_hb(c, t, F_SETVIS, 0x15, 0);
      call_hb(c, t, F_SETVIS, 0x16, 0);
    }
    t->bars_hid = 1;
  }
  if (!bh) return;
  if (want) {
    if (t->last_bar != in->bar) {
      uint8_t d[7];
      be16(d, bh);
      d[2] = d[3] = d[4] = 0;
      d[5] = in->bar;
      d[6] = 2;
      term_call(c, t, F_BARVALUE, d, 7, MOST_TX_TERM, 0);
    }
    if (t->last_bar < 0) call_hb(c, t, F_SETVIS, bh, 1);
    t->last_bar = in->bar;
  } else {
    bar_off(c, t);
  }
}

/* A whole picture: into the hidden buffer, shown, the old one emptied, the texts, the frame (1.5.2 drawManeuver's order). */
static void draw_full(struct most_ctx *c, struct most_term *t, const struct chs_drawing *fitted, const struct chs_drawing *in)
{
  uint16_t hidden = other_buf(t, t->visible);
  unsigned i;
  draw_picture(c, t, hidden, fitted);
  show_buf(c, t, t->visible, hidden);
  call_h(c, t, F_REMOVEALL, t->visible);
  t->visible = hidden;
  if (t->fresh) {
    for (i = 0; i < 3; i++) call_hb(c, t, F_SETVIS, *text_handle(t, i), 1);
    t->fresh = 0;
  }
  /* the texts that changed (all of them after a clear, a forget or a redraw: last_text is emptied there). 1.5.2 set all three with
   * every new maneuver; a drawing that only changes its look (an app's fill or blink) leaves them alone */
  for (i = 0; i < 3; i++) {
    const char *s = text_of(in, (uint8_t)(CHS_TEXT_ROAD + i));
    if (t->last_text[i][0] == 1 || !chs_seq(s, t->last_text[i])) set_text(c, t, *text_handle(t, i), s);
    chs_scopy(t->last_text[i], s, sizeof t->last_text[i]);
  }
  call_hb(c, t, F_SETVIS, t->map.frame, 1);
  set_bar(c, t, in);
  for (i = 0; i < t->n_hide; i++) call_hb(c, t, F_SETVIS, t->hide[i], 0);
  t->shown = 1;
  t->dirty = 1;
}

/* CHS_QUIRK_FRAMES_EXCL (MINI digital): the guidance frame (TopFrame 1) and frame 3 with the junction view are top frames that
 * exclude each other. Both shown, they took turns on a car's cluster (2026-12-12: the CarPlay map in the junction view blinked
 * off and on at its picture rate while the arrow was drawn; the plugin's sample video, which hides frame 1, blinked only before
 * its first SetVisibility). While a MAP picture is up the guidance frame is hidden and not drawn; the kept drawing comes back
 * when the map goes. */
static int map_holds_frames(const struct most_ctx *c, const struct most_term *t)
{
  return c->prof && (c->prof->quirks & CHS_QUIRK_FRAMES_EXCL) && t->bmp_shown[CHS_AREA_MAP];
}

static void guidance_frame_off(struct most_ctx *c, struct most_term *t)
{
  if (!t->shown) return;
  call_hb(c, t, F_SETVIS, t->map.frame, 0);
  t->shown = 0;
  t->fresh = 1;
  t->last_key = 0xFFFFFFFFu;
  t->last_text[0][0] = t->last_text[1][0] = t->last_text[2][0] = 1;
  t->last_text[0][1] = t->last_text[1][1] = t->last_text[2][1] = 0;
  most_log(c, 1, "most: 82/%02x guidance frame hidden: the map holds the cluster's top frame", t->inst);
}

/* The kept GUIDANCE drawing onto the terminal: fitted again (the transmission type may have changed its limits), the whole picture
 * when its polygons or their colours changed (or force), else only the texts and the bar that changed. */
static int draw_apply(struct most_ctx *c, struct most_term *t, int force)
{
  const struct chs_profile_display *pd = most_pd(c, t);
  const struct chs_drawing *in = &c->kept[t->slot];
  struct chs_drawing *dr = &c->drawing;
  struct chs_fit f;
  uint32_t key;
  int r;
  unsigned i;
  if (map_holds_frames(c, t)) {
    guidance_frame_off(c, t);
    term_end_group(t);
    return CHS_OK; /* kept: drawn again when the map goes (draw_bitmap_clear) */
  }
  fit_of(c, t, &f);
  if (in->n_poly) {
    r = chs_fit_drawing(in, &f, dr);
    if (r < 0) {
      most_log(c, 0, "most: 82/%02x the drawing does not fit the unit any more (%d): taken down", t->inst, r);
      t->have_d = 0;
      if (t->shown) draw_clear(c, t);
      return r;
    }
  } else {
    dr->n_poly = dr->n_pt = 0;
  }
  key = key_of(c, pd, dr);
  if (force || !t->shown || key != t->last_key) {
    draw_full(c, t, dr, in);
    most_log(c, 2, "most: 82/%02x picture of %u polygons", t->inst, (unsigned)dr->n_poly);
  } else {
    for (i = 0; i < 3; i++) {
      const char *s = text_of(in, (uint8_t)(CHS_TEXT_ROAD + i));
      if (chs_seq(s, t->last_text[i])) continue;
      set_text(c, t, *text_handle(t, i), s);
      chs_scopy(t->last_text[i], s, sizeof t->last_text[i]);
    }
    set_bar(c, t, in);
  }
  term_end_group(t);
  t->last_key = key;
  t->drawn_night = c->night;
  return CHS_OK;
}

/* the state the BMW navigation leaves the terminal in at the end of a route */
void draw_clear(struct most_ctx *c, struct most_term *t)
{
  uint16_t bh = most_bar_handle(c, t);
  call_hb(c, t, F_SETVIS, t->map.frame, 0);
  call_h(c, t, F_REMOVEALL, t->map.bufA);
  call_h(c, t, F_REMOVEALL, t->map.bufB);
  if (t->visible != t->map.bufB) {
    switch_vis(c, t, t->map.bufA, t->map.bufB);
    t->visible = t->map.bufB;
  }
  set_text(c, t, t->map.street, "");
  set_text(c, t, t->map.dist, "");
  set_text(c, t, t->map.unit, "");
  call_hb(c, t, F_SETVIS, t->map.street, 0);
  if (bh && t->last_bar != -1) call_hb(c, t, F_SETVIS, bh, 0);
  term_end_group(t);
  t->shown = 0;
  t->fresh = 1;
  t->last_key = 0xFFFFFFFFu;
  t->last_bar = -1;
  t->last_text[0][0] = t->last_text[1][0] = t->last_text[2][0] = 1; /* not known: sent with the next picture */
  t->last_text[0][1] = t->last_text[1][1] = t->last_text[2][1] = 0;
}

void draw_forget(struct most_ctx *c, struct most_term *t)
{
  unsigned a;
  (void)c;
  if (t->shown || t->side_shown) t->dirty = 1;
  for (a = 0; a < CHS_AREAS; a++)
    if (t->bmp_shown[a]) t->dirty = 1;
  t->shown = 0;
  t->fresh = 1;
  t->last_key = 0xFFFFFFFFu;
  t->last_bar = -2; /* not known: what BMW's navigation left */
  t->bars_hid = 0;
  t->side_shown = 0;
  t->last_text[0][0] = t->last_text[1][0] = t->last_text[2][0] = 1; /* not known: sent with the next picture */
  t->last_text[0][1] = t->last_text[1][1] = t->last_text[2][1] = 0;
  for (a = 0; a < CHS_AREAS; a++) t->bmp_shown[a] = 0;
  t->bs.active = 0;
  term_drop_queue(t);
}

/* ---- SIDE: frame 3's two texts ------------------------------------------------------------------------------------------- */

static void side_send(struct most_ctx *c, struct most_term *t, const char *const *s)
{
  unsigned i;
  if (!t->side_shown) {
    call_hb(c, t, F_SETVIS, t->names.frame3, 1);
    for (i = 0; i < 2; i++) call_hb(c, t, F_SETVIS, t->names.side[i], 1);
  }
  for (i = 0; i < 2; i++) {
    if (!t->side_shown || !chs_seq(s[i], t->side_line[i])) set_text(c, t, t->names.side[i], s[i]);
    if (s[i] != t->side_line[i]) chs_scopy(t->side_line[i], s[i], sizeof t->side_line[i]);
  }
  term_end_group(t);
  t->side_shown = 1;
  t->dirty = 1;
}

void draw_side_clear(struct most_ctx *c, struct most_term *t)
{
  unsigned i;
  t->side_n = 0;
  if (!t->side_shown && !t->dirty) return;
  for (i = 0; i < 2; i++) set_text(c, t, t->names.side[i], "");
  for (i = 0; i < 2; i++) call_hb(c, t, F_SETVIS, t->names.side[i], 0);
  if (!t->bmp_shown[CHS_AREA_SIDE] && !t->bmp_shown[CHS_AREA_MAP]) call_hb(c, t, F_SETVIS, t->names.frame3, 0);
  term_end_group(t);
  t->side_shown = 0;
  t->side_line[0][0] = t->side_line[1][0] = 0;
}

/* ---- the back end's show_drawing --------------------------------------------------------------------------------------- */

int draw_show(struct most_ctx *c, struct most_term *t, uint8_t area, const struct chs_drawing *d, struct chs_limit *lim)
{
  int r;
  if (area != CHS_AREA_GUIDANCE && area != CHS_AREA_SIDE) return CHS_E_UNSUPPORTED;
  r = check_drawing(c, t, area, d, lim);
  if (r != CHS_OK) return r;
  if (area == CHS_AREA_SIDE) {
    const char *s[2];
    s[0] = text_of(d, CHS_TEXT_LINE1);
    s[1] = text_of(d, CHS_TEXT_LINE2);
    t->side_n = 1;
    if (factory_of(c, t) || !ready(c, t)) {
      chs_scopy(t->side_line[0], s[0], sizeof t->side_line[0]);
      chs_scopy(t->side_line[1], s[1], sizeof t->side_line[1]);
      t->side_shown = 0;
      t->redraw_due = 1;
      return CHS_OK;
    }
    side_send(c, t, s);
    term_pump(c, t);
    return CHS_OK;
  }
  /* GUIDANCE: kept (a redraw after a type change, learnt handles or a refused coding fits it again); latest wins while the
   * previous picture is still going out */
  c->kept[t->slot] = *d;
  t->have_d = 1;
  if (factory_of(c, t) || !ready(c, t)) {
    t->redraw_due = 1;
    return CHS_OK;
  }
  if (!term_idle(t)) {
    t->draw_due = 1;
    return CHS_OK;
  }
  t->draw_due = 0;
  draw_apply(c, t, 0);
  term_pump(c, t);
  return CHS_OK;
}

/* 1 while the area's drawing still goes out or waits to (the core keeps a newer one until then) */
int draw_busy(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  (void)c;
  if (area == CHS_AREA_GUIDANCE) return t->have_d && (t->draw_due || !term_idle(t));
  if (area == CHS_AREA_SIDE) return t->side_n && !term_idle(t);
  return 0;
}

/* Time one average drawing takes here at the pacing in use (chs_area_info.refresh_ms): GUIDANCE about 12 calls (two polygons and a
 * colour change, the buffer swap, three texts, the frame), SIDE two texts. Type 4: the picture is one batch, about 100 ms; type 1
 * about 40 ms a call (emulated MINI: 3 single MOST High calls in 111 ms); type 0 one call per pace_ms when the unit answers slower
 * (MINI: about 100 ms a call, car), 110 ms without a figure (the MINI's bitmap: about 2 s for 18 calls). */
uint16_t draw_refresh_ms(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  /* a drawing of calls goes with the type of its calls (most_mix: type 0 while the terminal is on MOST High) */
  return chs_profile_refresh_ms(most_pd(c, t), area, term_call_tx(c, t, term_tx(c, t), 0), t->pace_ms); /* shared with the null back end */
}

/* every tick: redraws the terminal owes (a type change, learnt handles, a refused coding, factory output over, day / night), and the
 * drawing that waited for the previous one to go out */
void draw_step(struct most_ctx *c, struct most_term *t)
{
  uint32_t now = most_now(c);
  if (t->disp >= CHS_DISPLAYS) return;
  term_take_learnt(c, t);
  if (t->text_redo) { /* a wide text refused (1.3.9): the texts again in the next coding */
    t->text_redo = 0;
    if (t->have_d || t->side_n) t->redraw_due = 1;
  }
  if (learn_texts(c, t) && t->have_d) t->redraw_due = 1; /* the navigation's own text handles (1.5.0, issue #28) */
  if (c->clear_only) t->measure_due = 0;
  /* the 6WB cluster's plane has its own mapping (the profile's 221 x 158) and its answer is not taken (measure_apply, most_buffer):
   * not asked at all since 0.5.11, which held drawing up to 2 s and queued 8 calls at each start for nothing */
  if (t->measure_due && c->set6wb && t->inst != 2) t->measure_due = 0;
  /* the size question only once the terminal is reachable: registered, the registry naming its device */
  if ((c->det == DET_DONE || c->det == DET_GUESS) && t->host && c->link->registered && c->link->registry && t->measure_due &&
      !t->shown && !factory_of(c, t) && t->tx_state != TXS_FAILED)
    measure_start(c, t);
  measure_step(c, t);
  if (t->bs.active == 2 && term_idle(t)) { /* the picture is out: its figures for bitmap_probe */
    t->bs.active = 0;
    t->bmp_calls = (uint16_t)t->bs.calls;
    t->bmp_ms = (uint16_t)(chs_since(now, t->bs.start_ms) > 65535 ? 65535 : chs_since(now, t->bs.start_ms));
    most_changed(c, CHS_CHG_PROBE);
  }
  if (factory_of(c, t) || !ready(c, t)) return;
  if (t->redraw_due) {
    t->redraw_due = 0;
    if (t->have_d) {
      t->shown = 0;
      t->fresh = 1;
      t->draw_due = 0;
      t->last_text[0][0] = t->last_text[1][0] = t->last_text[2][0] = 1;
      t->last_text[0][1] = t->last_text[1][1] = t->last_text[2][1] = 0;
      draw_apply(c, t, 1);
    }
    if (t->side_n && !t->side_shown) { /* frame 3's texts again (after a type change) */
      const char *s[2];
      s[0] = t->side_line[0];
      s[1] = t->side_line[1];
      side_send(c, t, s);
    }
  } else if (t->have_d && t->draw_due && term_idle(t)) {
    t->draw_due = 0;
    draw_apply(c, t, 0);
  } else if (t->have_d && t->shown && t->drawn_night != c->night && term_idle(t)) {
    draw_apply(c, t, 0); /* day / night: drawn again where a tone's colour changed */
  }
  if (t->bmp_redo && !t->bs.active) {
    uint8_t a = (uint8_t)(t->bmp_redo - 1);
    t->bmp_redo = 0;
    draw_bitmap_again(c, t, a);
  }
}

/* ---- bitmaps: C05 into the junction view ---------------------------------------------------------------------------------- */
/* C05 [handle u16][x s16][y s16][format][segment k from 1][segments][00] + data (tools/hud_c05.py). The car's MINI sequence
 * (hudvideo.h): 220 0013, the C05 calls, then 204 0010 01, 204 0013 01, 20e 0014 0013; at the end 204 0013 00, 204 0010 00.
 * hudvideo.h also hid frame 1 (the guidance) while a picture was up; here the core decides what covers what (extended_covers). */

static const struct chs_profile_bitmap *bmp_of(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  const struct chs_profile_display *pd = most_pd(c, t);
  return pd && area < CHS_AREAS ? &pd->area[area].bmp : 0;
}

static uint16_t surface_of(struct most_term *t, const struct chs_profile_bitmap *b)
{
  return b && b->surface ? (uint16_t)b->surface : t->names.jv[0];
}

/* Segment size and type of a bitmap's C05 calls on this terminal:
 *  - type 4 and CHS_QUIRK_BATCH_NO_C05 (the 6WB refuses C05 in a batch with ErrorAck (handle, 03)) or bmp.most_tx 1 (MINI digital;
 *    not with the switch bmp_tx 4): type 1, single MOST High messages of max_segment_high_bytes (6WB, MINI digital: 57344, one block,
 *    HMIEmu 2026-12-11), else max_segment_bytes for type 1, else 2002;
 *  - type 4 otherwise: in the batch, 390 data bytes (one record of at most 400);
 *  - type 1, 2 or 3 forced: as the first, with that type;
 *  - the control channel: max_segment_ctrl_bytes (6WB 200), else max_segment_bytes when the profile's figure is for it (bmp.most_tx 0:
 *    the MINI's 438, car), else 200 for a family whose profile gives none (generic-most). */
static uint32_t bmp_seg_rule(struct most_ctx *c, struct most_term *t, const struct chs_profile_bitmap *b, uint8_t *tx);

/* The rule below, held to the bmp_seg_max preference when that is smaller (any transmission type). For emulators whose MOST bridge
 * drops long messages: IDEmu's master mode loses every message of 497 bytes and more on channel 25, so the MINI's 438-byte
 * control-channel segments are near that edge there; 400 leaves room. A car needs no limit. */
uint32_t bmp_seg_bytes(struct most_ctx *c, struct most_term *t, const struct chs_profile_bitmap *b, uint8_t *tx)
{
  uint32_t seg = bmp_seg_rule(c, t, b, tx);
  return c->pref_seg_max && c->pref_seg_max < seg ? c->pref_seg_max : seg;
}

static uint32_t bmp_seg_rule(struct most_ctx *c, struct most_term *t, const struct chs_profile_bitmap *b, uint8_t *tx)
{
  uint8_t ttx = term_tx(c, t);
  /* the profile's figure only when it is for type 1 (bmp.most_tx 1): the MINI's 438 is the control channel's, and with it type 1
   * sent 17 calls of 438 bytes, ~104 ms each, as on type 0 (F54, 2026-12-09) */
  uint32_t big = b->max_segment_high_bytes && b->max_segment_high_bytes <= MOST_SEG_HIGH_MAX ? b->max_segment_high_bytes
                 : b->most_tx == 1 && b->max_segment_bytes && b->max_segment_bytes <= 2002 ? b->max_segment_bytes
                                                                                         : 2002;
  if ((ttx == 4 && ((c->prof->quirks & CHS_QUIRK_BATCH_NO_C05) || (b->most_tx == 1 && !c->pref_bmp_tx4))) || MOST_TX_HIGH(ttx)) {
    *tx = ttx == 4 ? 1 : ttx;
    return c->pref_seg ? c->pref_seg : big;
  }
  *tx = MOST_TX_TERM;
  if (ttx == 4) return MOST_REC_MAX - 10;
  if (b->max_segment_ctrl_bytes) return b->max_segment_ctrl_bytes;
  return b->most_tx == 0 && b->max_segment_bytes ? b->max_segment_bytes : 200;
}

static int limit(struct chs_limit *lim, uint8_t what, int32_t l, int32_t asked)
{
  if (lim) {
    memset(lim, 0, sizeof *lim);
    lim->what = what;
    lim->limit = l;
    lim->asked = asked;
  }
  return CHS_E_TOO_BIG;
}

int draw_bitmap(struct most_ctx *c, struct most_term *t, uint8_t area, const struct chs_picture *p, struct chs_limit *lim)
{
  const struct chs_profile_bitmap *b = bmp_of(c, t, area);
  struct chs_box box;
  int ext = (p->flags & CHS_BMP_EXTENDED) != 0;
  int32_t xmin, ymin, xmax, ymax;
  uint32_t max, seg, segs, need;
  uint8_t *out;
  int r;
  uint8_t tx;
  uint8_t d[3];
  if (!b || !b->supported) return CHS_E_UNSUPPORTED;
  if (t->bs.active) return CHS_E_BUSY;
  if (!p->w || !p->h || !p->argb) return CHS_E_ARG;
  /* the box the picture has to sit in: nominal (as measured when the profile has none), or the extended one */
  box = b->nominal;
  if (!box.w && t->bmp_meas == 2) {
    box.x = 0;
    box.y = 0;
    box.w = t->bmp_w;
    box.h = t->bmp_h;
  }
  if (ext && b->extended.w) box = b->extended;
  if (!box.w || !box.h) return CHS_E_UNSUPPORTED;
  xmin = ext && b->x_min ? b->x_min : box.x;
  ymin = ext && b->y_min ? b->y_min : box.y;
  if (xmin < box.x) xmin = box.x;
  if (ymin < box.y) ymin = box.y;
  xmax = box.x + (int32_t)box.w;
  ymax = box.y + (int32_t)box.h;
  if (p->x < xmin) return limit(lim, CHS_LIM_X, xmin, p->x);
  if (p->y < ymin) return limit(lim, CHS_LIM_Y, ymin, p->y);
  if ((int32_t)p->w > (int32_t)box.w) return limit(lim, CHS_LIM_WIDTH, box.w, p->w);
  if ((int32_t)p->h > (int32_t)box.h) return limit(lim, CHS_LIM_HEIGHT, box.h, p->h);
  if (p->x + (int32_t)p->w > xmax) return limit(lim, CHS_LIM_WIDTH, xmax - p->x, p->w);
  if (p->y + (int32_t)p->h > ymax) return limit(lim, CHS_LIM_HEIGHT, ymax - p->y, p->h);
  need = (uint32_t)p->w * p->h * (b->c05_format == 0x81 ? 4u : 2u);
  if (need > c->scratch_n) return limit(lim, CHS_LIM_BYTES, (int32_t)c->scratch_n, (int32_t)need);
  out = c->comp + (t->slot ? c->comp_n : 0);
  max = b->max_picture_bytes && b->max_picture_bytes < c->comp_n ? b->max_picture_bytes : c->comp_n;
  r = b->c05_format == 0x81 ? chs_c05_rle32s(p, most_bmp_colours(c, b, p), most_bmp_bits(c, b), most_bmp_smooth(c, b), out, max, c->scratch)
                            : chs_c05_rle16x(p, most_bmp_colours(c, b, p),
                                                                    (uint8_t)((c->prof->quirks & CHS_QUIRK_C05_BGR) != 0), out, max, c->scratch);
  if (r < 0) return limit(lim, CHS_LIM_BYTES, (int32_t)max, -r);
  if (r == 0) return CHS_E_ARG;
  seg = bmp_seg_bytes(c, t, b, &tx);
  segs = chs_udiv((uint32_t)r + seg - 1, seg);
  if (segs > 255) return limit(lim, CHS_LIM_BYTES, (int32_t)(255 * seg), r); /* the segment count is one byte */
  memset(&t->bs, 0, sizeof t->bs);
  t->bs.surf = surface_of(t, b);
  t->bs.other = t->bs.surf == t->names.jv[0] ? t->names.jv[1] : t->names.jv[0];
  t->bs.area = area;
  t->bs.fmt = b->c05_format ? b->c05_format : 0x83;
  t->bs.segs = (uint8_t)segs;
  t->bs.tx = tx;
  t->bs.show = (uint8_t)!t->bmp_shown[area];
  t->bs.x = p->x;
  t->bs.y = p->y;
  t->bs.len = (uint32_t)r;
  t->bs.seg = seg;
  t->bs.buf = out;
  t->bs.start_ms = most_now(c);
  t->bs.active = 1;
  if (area == CHS_AREA_MAP && c->prof && (c->prof->quirks & CHS_QUIRK_FRAMES_EXCL)) guidance_frame_off(c, t);
  bar_off(c, t); /* one call when a C05 starts (none when hidden already); kept hidden while a bitmap is up */
  if (c->pref_noclear && t->bmp_shown[area]) {
    t->bs.calls = 0;  /* bmp_noclear: the C05 replaces the slot's picture by itself */
  } else {
    t->bs.calls = 1;
    be16(d, t->bs.surf);
    term_call(c, t, F_REMOVEALL, d, 2, MOST_TX_TERM, 0);
  }
  t->bmp_shown[area] = 1;
  t->dirty = 1;
  draw_bitmap_feed(c, t);
  term_pump(c, t);
  return CHS_OK;
}

/* The last picture once more (after a transmission-type fallback): its compressed copy in segments of the type now in use, shown
 * as a new one. */
void draw_bitmap_again(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  const struct chs_profile_bitmap *b = bmp_of(c, t, area);
  uint32_t seg, segs;
  uint8_t tx, d[2];
  if (!b || !b->supported || !t->bs.len || !t->bs.buf) return;
  seg = bmp_seg_bytes(c, t, b, &tx);
  segs = chs_udiv(t->bs.len + seg - 1, seg);
  if (segs > 255) return;
  t->bs.segs = (uint8_t)segs;
  t->bs.seg = seg;
  t->bs.tx = tx;
  t->bs.area = area;
  t->bs.next = 0;
  t->bs.show = 1;
  t->bs.calls = 1;
  t->bs.start_ms = most_now(c);
  t->bs.active = 1;
  be16(d, t->bs.surf);
  term_call(c, t, F_REMOVEALL, d, 2, MOST_TX_TERM, 0);
  t->bmp_shown[area] = 1;
  t->dirty = 1;
  most_log(c, 1, "most: 82/%02x picture sent again on the new transmission type (%u segments)", t->inst, (unsigned)segs);
  draw_bitmap_feed(c, t);
}

/* the next C05 calls of the picture going out, a few at a time (the queue holds one picture's calls, not a whole 222-call MINI one) */
void draw_bitmap_feed(struct most_ctx *c, struct most_term *t)
{
  struct most_bmpstream *s = &t->bs;
  while (s->active == 1 && t->qn < 8 && s->next < s->segs) {
    uint8_t h[10];
    uint32_t off = (uint32_t)s->next * s->seg, n = s->len - off < s->seg ? s->len - off : s->seg;
    int last = s->next + 1 == s->segs;
    uint8_t flags = (uint8_t)(CALL_BMP | (s->tx != MOST_TX_TERM ? CALL_SINGLE : 0));
    be16(h, s->surf);
    be16(h + 2, (uint16_t)s->x);
    be16(h + 4, (uint16_t)s->y);
    h[6] = s->fmt;
    h[7] = (uint8_t)(s->next + 1);
    h[8] = s->segs;
    h[9] = 0;
    if (term_call_ext(c, t, F_BITMAP, h, 10, s->buf + off, n, s->tx, flags)) return;
    s->next++;
    s->calls++;
    if (last) {
      if (s->show) {
        call_hb(c, t, F_SETVIS, t->names.frame3, 1);
        call_hb(c, t, F_SETVIS, s->surf, 1);
        switch_vis(c, t, s->other, s->surf);
        s->calls += 3;
      }
      term_end_group(t);
      s->active = 2;
    }
  }
}

void draw_bitmap_clear(struct most_ctx *c, struct most_term *t, uint8_t area)
{
  const struct chs_profile_bitmap *b = bmp_of(c, t, area);
  uint16_t surf = surface_of(t, b);
  if (!t->bmp_shown[area] && !t->dirty) return;
  if (t->bs.active && t->bs.area == area) {
    t->bs.active = 0;
    term_drop_queue(t);
  }
  call_h(c, t, F_REMOVEALL, surf);
  call_hb(c, t, F_SETVIS, surf, 0);
  if (!t->side_shown) call_hb(c, t, F_SETVIS, t->names.frame3, 0);
  term_end_group(t);
  t->bmp_shown[area] = 0;
  if (area == CHS_AREA_MAP && c->prof && (c->prof->quirks & CHS_QUIRK_FRAMES_EXCL) && t->have_d) t->redraw_due = 1; /* the arrow back */
  else if (t->have_d && t->shown && !bmp_up(t)) t->draw_due = 1; /* the bar back, if the drawing has one */
}
