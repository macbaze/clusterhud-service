/* detect.c - which family this car's HUDTerminal is, and the picture box (moved from hud.h detectLayout, askSizes, layoutRetry,
 * refusedSwitch, measureBox, fitBox, fitBox2, use6wb).
 *
 * Order: the switch `family` decides; else the family kept from an earlier measurement (state/most_family); else, once the registry
 * names a HUDTerminal: a kept map whose picture is 0x1f is a 6WB (1.5.0, issue #6, BMW F35 6WB: both sizes answered, its kept map
 * was the 6WB's 0x17 0x1a 0x1b 0x1c 0x1f 0x20 0x35); then ImageGetSize (C04) for the 6WB plane 0x1f and the 6WA picture 5, in the
 * 6WB form [h][01] and the F54 form [h], each with transmission type 0 and 4 (1.3.2: nbt-android-auto asked a 6WB's sizes with 4,
 * the BMW navigation's own). Only the instances the navigation created have a size (the F54 answers 0 x 0 for the others, measured
 * 2026-11-13):
 *   0x1f with the plane's 221 x 158 = 6WB even when 5 answers too (1.3.8, a BMW F10 6WB answered 5 with 126 x 126, issue #2);
 *   0x1f alone = 6WB;  5 = the 6WA layout: 120 x 72 is the MINI F54 HUD, 170 x 120 or more a 6WA, any other size generic-most with
 *   the box fitted to it;  every size question at type 0 refused with 0x41 = MINI digital (HMIEmu mini-digital: its terminal takes
 *   type 4 only);  nothing = the 6WA profile as a guess, asked again every 10 s, 6 times, and given up for the 6WB when the cluster
 *   refuses 3 picture calls on the 6WA handles and takes none (1.3.2, a BMW 6WB that answered no size stayed dark with the 6WA
 *   handles, 2026-11-15), or when the BMW navigation is seen drawing on 0x18..0x35.
 * The core gets CHS_CHG_CAPS whenever the family changes.
 */
#include "most_int.h"

static struct most_term *primary(struct most_ctx *c)
{
  return !c->link->host_of[0] && c->link->host_of[1] ? &c->term[1] : &c->term[0];
}

/* The picture handles the layout probe asks about: the 6WB's and the 6WA's first picture buffer, from their profiles
 * (FAMILIES.md rows "Handles"). */
static uint16_t pic_of(const char *family)
{
  const struct chs_profile *p = chs_profile_find(family);
  return p ? p->display[CHS_DISPLAY_HUD].handles.buf_a : 0;
}

static void ask_sizes(struct most_ctx *c)
{
  const uint8_t h6wb = (uint8_t)pic_of("bmw-6wb"), h6wa = (uint8_t)pic_of("bmw-6wa");
  const uint8_t p1[] = { 0, h6wb, 1 }, p2[] = { 0, h6wa, 1 }, p3[] = { 0, h6wb }, p4[] = { 0, h6wa };
  struct most_term *t = primary(c);
  uint8_t tx;
  t->host = c->link->host_of[t->slot];
  for (tx = 0; tx <= 4; tx = (uint8_t)(tx + 4)) {
    term_call(c, t, F_GETSIZE, p1, 3, tx, CALL_SINGLE);
    term_call(c, t, F_GETSIZE, p2, 3, tx, CALL_SINGLE);
    term_call(c, t, F_GETSIZE, p3, 2, tx, CALL_SINGLE);
    term_call(c, t, F_GETSIZE, p4, 2, tx, CALL_SINGLE);
  }
  c->det_ms = 0;
  c->err41 = 0;
}

static void decide(struct most_ctx *c, const char *name, uint8_t source, const char *why)
{
  const struct chs_profile *p = chs_profile_find(name);
  if (!p) p = chs_profile_generic(CHS_TRANSPORT_MOST);
  most_set_profile(c, p, source, why);
  c->det = source == CHS_SRC_GUESSED ? DET_GUESS : DET_DONE;
}

void detect_start(struct most_ctx *c)
{
  char w[40], b[64];
  if (!most_pref_word(c, "family", w, sizeof w) && w[0]) {
    const struct chs_profile *p = chs_profile_find(w);
    if (!p) {
      most_log(c, 0, "most: family \"%s\" unknown: generic-most", w);
      p = chs_profile_generic(CHS_TRANSPORT_MOST);
    }
    c->family_fixed = 1;
    most_set_profile(c, p, CHS_SRC_PROFILE, "switch family");
    c->det = DET_DONE;
    return;
  }
  if (c->clear_only) c->family_fixed = 1; /* the helper sends nothing but the clear */
  if (most_state_read(c, "most_family", b, sizeof b) > 0) {
    char name[32];
    unsigned i = 0;
    while (b[i] && b[i] != ' ' && b[i] != '\n' && i + 1 < sizeof name) {
      name[i] = b[i];
      i++;
    }
    name[i] = 0;
    if (chs_profile_find(name)) {
      most_set_profile(c, chs_profile_find(name), CHS_SRC_MEASURED, "kept from an earlier start");
      c->det = DET_DONE;
      return;
    }
  }
  most_set_profile(c, chs_profile_generic(CHS_TRANSPORT_MOST), CHS_SRC_GUESSED, "nothing known yet");
  c->det = c->clear_only ? DET_DONE : DET_WAIT;
}

static void use6wb(struct most_ctx *c, const char *why)
{
  decide(c, "bmw-6wb", CHS_SRC_MEASURED, why);
}

void detect_step(struct most_ctx *c)
{
  uint32_t now = most_now(c);
  struct most_term *t;
  if (!c->loaded && c->link->registered && (c->link->host_of[0] || c->link->host_of[1])) {
    c->loaded = 1;
    term_load_state(c, &c->term[0]);
    term_load_state(c, &c->term[1]);
  }
  if (c->det == DET_DONE) {
    t = primary(c);
    /* the BMW navigation drew on 6WB handles: this cluster is a 6WB */
    if (c->seen6wb && !c->set6wb && !c->family_fixed && !t->shown && t->map_known < 2) use6wb(c, "the BMW navigation draws on 0x18..0x35");
    return;
  }
  if (!c->link->registered || !(c->link->host_of[0] || c->link->host_of[1])) return;
  t = primary(c);
  if (c->det == DET_WAIT) {
    if (t->map_known && t->map.bufA == pic_of("bmw-6wb")) {
      use6wb(c, "the kept set-up's picture is 0x1f");
      return;
    }
    ask_sizes(c);
    c->det = DET_ASK;
    return;
  }
  if (c->det == DET_ASK) {
    if (!term_idle(t)) {
      term_pump(c, t);
      return;
    }
    if (!c->det_ms) c->det_ms = now | 1u;
    if (!(c->size1f && c->size5) && chs_since(now, c->det_ms) < 1500) return;
    most_log(c, 1, "most: layout probe: ImageGetSize gave a size for 0x1f %u, for 5 %u", c->size1f, c->size5);
    if (c->plane1f)
      use6wb(c, c->size5 ? "ImageGetSize: 0x1f is the 221 x 158 plane, 5 answered too" : "ImageGetSize: 0x1f is the 221 x 158 plane");
    else if (c->size1f && !c->size5)
      use6wb(c, "ImageGetSize");
    else if (c->size5) {
      if (c->w5 >= 170 && c->h5 >= 120)
        decide(c, "bmw-6wa", CHS_SRC_MEASURED, "ImageGetSize: picture 5 holds the 6WA box");
      else if (c->w5 == 120 && c->h5 == 72)
        decide(c, "mini-f5x-hud", CHS_SRC_MEASURED, "ImageGetSize: picture 5 is the F54's 120 x 72");
      else
        decide(c, "generic-most", CHS_SRC_MEASURED, "ImageGetSize: picture 5 of another size");
    } else if (c->err41 >= 4) {
      decide(c, "mini-digital", CHS_SRC_MEASURED, "ImageGetSize at type 0 refused with 0x41");
    } else {
      decide(c, "bmw-6wa", CHS_SRC_GUESSED, "not answered: the 6WA profile for now (asked again; a 6WB if the 6WA handles are refused)");
      c->det_reprobe_ms = now | 1u;
      c->det_reprobes = 0;
    }
    return;
  }
  /* DET_GUESS: layoutRetry and refusedSwitch */
  if (c->plane1f || (c->size1f && !c->size5)) {
    use6wb(c, "ImageGetSize, asked again");
    return;
  }
  if (c->size5) {
    decide(c, c->w5 == 120 && c->h5 == 72 ? "mini-f5x-hud" : "bmw-6wa", CHS_SRC_MEASURED, "ImageGetSize, asked again");
    return;
  }
  if (t->map_known < 2 && !t->pic_taken && t->pic_refused >= 3) {
    most_log(c, 0, "most: the cluster refused %u picture calls on the 6WA handles and took none: the 6WB layout", t->pic_refused);
    t->pic_refused = t->pic_taken = 0;
    use6wb(c, "the 6WA handles were refused");
    return;
  }
  if (c->seen6wb && !t->shown && t->map_known < 2) {
    use6wb(c, "the BMW navigation draws on 0x18..0x35");
    return;
  }
  if (c->det_reprobes < 6 && chs_since(now, c->det_reprobe_ms) >= 10000 && term_idle(t)) {
    c->det_reprobe_ms = now | 1u;
    c->det_reprobes++;
    ask_sizes(c);
  }
}

static void measure_late(struct most_ctx *c, struct most_term *t, uint16_t h, uint16_t w, uint16_t ht);

void detect_on_size(struct most_ctx *c, struct most_term *t, uint16_t h, uint16_t w, uint16_t ht)
{
  if (h == pic_of("bmw-6wa")) {
    t->pic5 = (uint32_t)w << 16 | ht;
    t->bars_hid = 0; /* the compact HUD's bars are known by this size */
  }
  if (t == primary(c)) {
    if (w && ht && h == pic_of("bmw-6wa")) {
      c->size5 = 1;
      c->w5 = w;
      c->h5 = ht;
    }
    if (w && ht && h == pic_of("bmw-6wb")) {
      c->size1f = 1;
      c->w1f = w;
      c->h1f = ht;
      if (w == 221 && ht == 158) c->plane1f = 1;
    }
  }
  if (t->measuring && h == t->meas_h) {
    t->meas_w = w;
    t->meas_ht = ht;
    t->meas_ok = 1;
  } else
    measure_late(c, t, h, w, ht);
  if (t->bmp_meas == 1 && w && ht) {
    uint16_t surf = 0;
    if (t->disp < CHS_DISPLAYS) {
      const struct chs_profile_display *pd = most_pd(c, t);
      surf = pd ? (uint16_t)pd->area[CHS_AREA_MAP].bmp.surface : 0;
      if (!surf && pd) surf = (uint16_t)pd->area[CHS_AREA_SIDE].bmp.surface;
    }
    if (!surf) surf = t->names.jv[0];
    if (h == surf) {
      t->bmp_w = w;
      t->bmp_h = ht;
      t->bmp_meas = 2;
      most_log(c, 1, "most: 82/%02x picture surface %u is %u x %u", t->inst, (unsigned)h, (unsigned)w, (unsigned)ht);
      most_changed(c, CHS_CHG_PROBE);
    }
  }
}

void detect_on_size_error(struct most_ctx *c, struct most_term *t, uint8_t code)
{
  if (t->measuring) t->meas_err++;
  if (c->det == DET_ASK && t == primary(c) && code == 0x41) c->err41++;
  if (t->bmp_meas == 1 && ++t->bmp_err >= 2) {
    t->bmp_meas = 3;
    most_changed(c, CHS_CHG_PROBE);
  }
}

/* ---- the arrow box ------------------------------------------------------------------------------------------------- */

/* Where BMW's own arrow sits (chs_area_info.arrow, a hint for the app's layout; the drawing may use the whole buffer). The box from the buffer's own size (ghackt's rule, issues #9 and #12): a buffer smaller than the 6WA box gets a square of 25/36 of
 * its shorter side (at most 100), centred across, two thirds down the room left. 120 x 72 gives (35,15)-(85,65), the F54's MINI
 * box; a buffer that holds the 6WA box gets the 6WA box. 0 x 0 is what the F54 answers for a handle that is no instance (2026-11-13):
 * nothing changes. The 6WB's HUD terminal 82/02 (1.3.9, fitBox2): a buffer smaller than the plane's 221 x 158 gets the 4:5 box as
 * large as fits with 1/8 left free, centred. Divisions by constants only. */
void fit_box(struct most_ctx *c, struct most_term *t, uint32_t w, uint32_t h)
{
  if (!w && !h) {
    most_log(c, 1, "most: 82/%02x picture buffer is 0 x 0 (not created, or not a picture here): the box stays", t->inst);
    return;
  }
  if (w < 24 || h < 24 || w > 1023 || h > 1023) {
    most_log(c, 1, "most: 82/%02x picture buffer %u x %u: not used, the box stays", t->inst, (unsigned)w, (unsigned)h);
    return;
  }
  if (c->set6wb) {
    int W, H, dw, dh;
    if (t->inst != 2 || (w >= 221 && h >= 158)) return; /* the cluster's plane, or the full plane: the box stays */
    W = (int)(w - (w >> 3));
    H = (int)(h - (h >> 3));
    if (H * 4 <= W * 5) {
      dh = H;
      dw = H * 4 / 5;
    } else {
      dw = W;
      dh = W * 5 / 4;
    }
    t->box.x = (int16_t)(((int)w - dw) >> 1);
    t->box.y = (int16_t)(((int)h - dh) >> 1);
    t->box.w = (uint16_t)dw;
    t->box.h = (uint16_t)dh;
    t->box_src = CHS_SRC_MEASURED;
    most_log(c, 1, "most: 82/02 arrow box (%d,%d) %ux%u, fitted to its %u x %u buffer", t->box.x, t->box.y, t->box.w, t->box.h,
             (unsigned)w, (unsigned)h);
    most_changed(c, CHS_CHG_CAPS);
    return;
  }
  if (w >= 170 && h >= 120) {
    t->box.x = 70;
    t->box.y = 20;
    t->box.w = 100;
    t->box.h = 100;
  } else {
    uint32_t sd = (w < h ? w : h) * 25 / 36;
    if (sd > 100) sd = 100;
    t->box.x = (int16_t)((w - sd) / 2);
    t->box.y = (int16_t)((h - sd + 1) * 2 / 3);
    t->box.w = (uint16_t)sd;
    t->box.h = (uint16_t)sd;
  }
  t->box_src = CHS_SRC_MEASURED;
  most_log(c, 1, "most: 82/%02x arrow box (%d,%d) %ux%u, fitted to the %u x %u buffer", t->inst, t->box.x, t->box.y, t->box.w,
           t->box.h, (unsigned)w, (unsigned)h);
  if (c->prof == &c->gen) c->gen.display[t->disp < CHS_DISPLAYS ? t->disp : 0].area[CHS_AREA_GUIDANCE].box = t->box;
  most_changed(c, CHS_CHG_CAPS);
}

/* ImageGetSize on the picture buffer, in the F54's form [handle] and the 6WB's [handle][01] (a cluster refuses the form it does
 * not take). A series (FreZZZeR, nbtevo PR #37: a HUD that starts late answered nothing to the one question at the service's start,
 * and its box stayed the guess): the first ask waits up to 2 s with drawing held, as before; when it is not answered, up to 4 more
 * go 1, 2, 5 and 10 s later without holding anything, and an answer that comes late is still taken until the terminal's picture
 * buffer changes (a new series: other handles, the terminal at another device). */
static const uint16_t kMeasGap[4] = { 1000, 2000, 5000, 10000 };

static void measure_ask(struct most_ctx *c, struct most_term *t)
{
  uint8_t f[3];
  f[0] = (uint8_t)(t->meas_h >> 8);
  f[1] = (uint8_t)t->meas_h;
  f[2] = 1;
  term_call(c, t, F_GETSIZE, f, 2, MOST_TX_TERM, 0);
  term_call(c, t, F_GETSIZE, f, 3, MOST_TX_TERM, 0);
  term_end_group(t);
}

void measure_start(struct most_ctx *c, struct most_term *t)
{
  t->measure_due = 0;
  t->measuring = 1;
  t->meas_h = t->map.bufA;
  t->meas_ok = 0;
  t->meas_err = 0;
  t->meas_ms = 0;
  t->meas_tries = 1;
  t->meas_listen = 1;
  t->meas_next = 0;
  measure_ask(c, t);
}

static void measure_apply(struct most_ctx *c, struct most_term *t)
{
  t->meas_listen = 0;
  t->meas_next = 0;
  most_log(c, 1, "most: 82/%02x picture buffer %u is %u x %u%s", t->inst, (unsigned)t->meas_h, (unsigned)t->meas_w,
           (unsigned)t->meas_ht, t->meas_tries > 1 || !t->measuring ? " (asked again)" : "");
  if (c->set6wb && t->inst != 2) return; /* the 6WB plane has its own mapping: the profile's 221 x 158 */
  /* the whole buffer is what a drawing may use (chs_area_info.width / height); sizes fit_box would not use are not taken either */
  if (t->meas_w >= 24 && t->meas_ht >= 24 && t->meas_w <= 1023 && t->meas_ht <= 1023 &&
      (t->buf_w != t->meas_w || t->buf_h != t->meas_ht)) {
    t->buf_w = t->meas_w;
    t->buf_h = t->meas_ht;
    most_changed(c, CHS_CHG_CAPS);
  }
  fit_box(c, t, t->meas_w, t->meas_ht);
  if (t->shown) t->redraw_due = 1; /* the kept drawing again, in the new box */
}

/* a size answer outside the first window: taken when it is a usable size of the buffer the series asks about */
static void measure_late(struct most_ctx *c, struct most_term *t, uint16_t h, uint16_t w, uint16_t ht)
{
  if (!t->meas_listen || t->measuring || t->meas_ok || h != t->meas_h || h != t->map.bufA) return;
  if (w < 24 || ht < 24 || w > 1023 || ht > 1023) return;
  t->meas_w = w;
  t->meas_ht = ht;
  t->meas_ok = 1;
  measure_apply(c, t);
}

void measure_step(struct most_ctx *c, struct most_term *t)
{
  uint32_t now = most_now(c);
  if (!t->measuring) {
    if (!t->meas_listen || t->meas_ok || !t->meas_next || chs_since(now, t->meas_next) < 0 || !term_idle(t)) return;
    if (t->meas_h != t->map.bufA || !t->host) {
      t->meas_listen = 0;
      t->meas_next = 0;
      return;
    }
    t->meas_tries++;
    t->meas_next = t->meas_tries < 5 ? (now + kMeasGap[t->meas_tries - 1]) | 1u : 0;
    most_log(c, 1, "most: 82/%02x: the picture buffer %u's size asked again (%u of 5)", t->inst, (unsigned)t->meas_h,
             (unsigned)t->meas_tries);
    measure_ask(c, t);
    return;
  }
  if (!term_idle(t)) return;
  if (!t->meas_ms) t->meas_ms = now | 1u;
  if (!t->meas_ok && t->meas_err < 2 && chs_since(now, t->meas_ms) < 2000) return;
  if (!t->meas_ok) {
    t->measuring = 0;
    t->meas_next = (now + kMeasGap[0]) | 1u;
    most_log(c, 1, "most: 82/%02x: %s for the picture buffer %u's size: the box stays for now (asked again up to 4 times)",
             t->inst, t->meas_err ? "refused" : "no answer", (unsigned)t->meas_h);
    return;
  }
  measure_apply(c, t);
  t->measuring = 0;
}
