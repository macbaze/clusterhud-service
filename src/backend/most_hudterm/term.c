/* term.c - one HUDTerminal instance (82/00 or 82/02): its queue of calls, pacing, transmission type, the answers, kept state.
 *
 * Transmission type (docs/ARCHITECTURE.md "most-hudterm"): type 4 by default; the calls of one picture go out as one batch of at most
 * MOST_BATCH_MAX bytes of records and the batch waits for its answers. A batch refused (an error to 0x300, or only errors) or
 * unanswered for 3 s while the type is on probation makes the terminal try type 1 (one MOST High message a call; the profile's
 * fallback 1, every family since 0.2.1: the F54 refused type 4 and drew with type 1, car 2026-12-09), itself on probation: the first
 * call answered without an error decides it; an error answer or no answer in 3 s falls back to type 0 (the control channel, one call
 * at a time, the next after the answer or pace_ms). The decided type is kept in state/most_tx_XX next to the handle map.
 * CHS_QUIRK_NO_TX0: after type 1 also failed the terminal is unavailable and tried again from type 4 10 s later. The switch most_tx
 * forces a type.
 * Car history of the types: hud.h sent everything with type 0 (car-verified on F54, 6WA, 6WB); issue #41 (a MINI F56 with a
 * 6WB-only cluster drew only with type 4, as the BMW navigation's own calls) added the switch hud_tx in 2.0.0.
 */
#include "most_int.h"

/* ---- state files -------------------------------------------------------------------------------------------------------- */

static void state_path(struct most_ctx *c, const char *name, char *p, unsigned n)
{
  chs_scopy(p, c->home, n);
  chs_scat(p, "/state", n);
  if (name) {
    chs_scat(p, "/", n);
    chs_scat(p, name, n);
  }
}

int most_state_read(struct most_ctx *c, const char *name, char *buf, unsigned n)
{
  char p[224];
  int fd;
  ssize_t r;
  buf[0] = 0;
  state_path(c, name, p, sizeof p);
  fd = open(p, O_RDONLY);
  if (fd < 0) return -1;
  r = read(fd, buf, n - 1);
  close(fd);
  if (r < 0) r = 0;
  buf[r] = 0;
  return (int)r;
}

int most_state_write(struct most_ctx *c, const char *name, const char *text)
{
  char p[224];
  int fd;
  ssize_t w;
  unsigned len = chs_slen(text);
  mkdir(c->home, CHS_DIR_MODE);
  state_path(c, 0, p, sizeof p);
  if (mkdir(p, CHS_DIR_MODE) == 0) chs_shared(p, CHS_DIR_MODE);
  state_path(c, name, p, sizeof p);
  fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, CHS_FILE_MODE);
  if (fd < 0) {
    most_log(c, 0, "most: cannot write %s", p);
    return -1;
  }
  chs_shared(p, CHS_FILE_MODE);
  w = write(fd, text, len);
  close(fd);
  return w == (ssize_t)len ? 0 : -1;
}

void most_state_unlink(struct most_ctx *c, const char *name)
{
  char p[224];
  state_path(c, name, p, sizeof p);
  unlink(p);
}

static void slot_name(char *o, const char *base, uint8_t inst)
{
  unsigned l = chs_scopy(o, base, 24);
  o[l] = '0';
  o[l + 1] = (char)('0' + inst);
  o[l + 2] = 0;
}

/* ---- set-up ------------------------------------------------------------------------------------------------------------- */

void term_init(struct most_ctx *c, struct most_term *t, uint8_t slot)
{
  struct most_call *q = t->q;
  (void)c;
  memset(t, 0, sizeof *t);
  t->q = q;
  t->slot = slot;
  t->inst = (uint8_t)(slot ? 2 : 0);
  t->disp = 0xFF;
  t->tx = 4;
  t->enc_fixed = -1;
  t->last_key = 0xFFFFFFFFu;
  t->last_bar = -2; /* not known */
  t->drawn_night = -1;
  t->last_text[0][0] = t->last_text[1][0] = t->last_text[2][0] = 1; /* not known */
  t->fresh = 1;
  most_term_defaults(c, t);
}

/* hud_text_handles (ghackt, issue #9): "<street> <distance> <unit>" for a cluster whose texts the set-up did not give (the F25 X3:
 * 0x0c 0x12 0x0f, verified by its owner). On a 6WB every guidance instance is 0x17 or above: handles below that are a 6WA cluster's
 * (issue #10, 1.2.11: a BMW F36 with a 6WB tried issue #9's F25 workaround, which moved the texts where the 6WB has nothing). */
void term_text_override(struct most_ctx *c, struct most_term *t)
{
  uint32_t th[3];
  char b[48];
  int i;
  if (most_pref_num(c, "hud_text_handles", th, 3) == 3 && th[0] < 0x100 && th[1] < 0x100 && th[2] < 0x100) {
    for (i = 0; i < 3; i++)
      if (c->set6wb && th[i] && th[i] < 0x17) {
        most_log(c, 1, "most: hud_text_handles %u %u %u ignored: 6WA instances on a 6WB", (unsigned)th[0], (unsigned)th[1],
                 (unsigned)th[2]);
        return;
      }
    t->map.street = (uint16_t)th[0];
    t->map.dist = (uint16_t)th[1];
    t->map.unit = (uint16_t)th[2];
    t->text_fixed = 1;
    most_log(c, 1, "most: 82/%02x texts on %u %u %u (switch hud_text_handles)", t->inst, (unsigned)th[0], (unsigned)th[1],
             (unsigned)th[2]);
    return;
  }
  /* learnt from the navigation's texts in an earlier session (learn_texts, issue #28) */
  if (!t->map_known && !c->set6wb && t->slot == 0 && most_state_read(c, "most_texts_00", b, sizeof b) > 0) {
    {
      unsigned v[3] = { 0, 0, 0 }, k = 0;
      const char *q = b;
      while (*q && k < 3) {
        if (*q >= '0' && *q <= '9') {
          while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (unsigned)(*q++ - '0');
          k++;
        } else {
          q++;
        }
      }
      if (k == 3 && v[0] && v[1] && v[2] && v[0] < 0x100 && v[1] < 0x100 && v[2] < 0x100) {
        t->map.street = (uint16_t)v[0];
        t->map.dist = (uint16_t)v[1];
        t->map.unit = (uint16_t)v[2];
        most_log(c, 1, "most: 82/%02x texts on %u %u %u (learnt from the BMW navigation's texts)", t->inst, v[0], v[1], v[2]);
      }
    }
  }
}

/* the terminal gets these handles; what is on show is cleared first (on the old ones) */
void term_use_map(struct most_ctx *c, struct most_term *t, const struct most_map *m, uint8_t how, const char *why)
{
  if (t->shown) draw_clear(c, t);
  t->map = *m;
  t->bars_hid = 0; /* new handles: their bars hidden again (draw.c set_bar) */
  most_names_of(&t->map, most_handles(c, t), &t->names);
  t->visible = t->map.bufB; /* drawClear's rule: buffer B is the one shown when nothing is drawn */
  t->map_known = how;
  t->measure_due = 1;
  most_log(c, 1, "most: handles on 82/%02x: panel %u street %u distance %u unit %u picture %u/%u bar %u (%s)", t->inst,
           (unsigned)m->frame, (unsigned)m->street, (unsigned)m->dist, (unsigned)m->unit, (unsigned)m->bufA,
           (unsigned)m->bufB, (unsigned)m->bar, why);
  term_text_override(c, t);
}

void term_load_state(struct most_ctx *c, struct most_term *t)
{
  char name[24], b[80];
  struct most_map m;
  uint32_t hide[8];
  int nh, i;
  slot_name(name, "most_handles_", t->inst);
  if (t->map_known < 2 && most_state_read(c, name, b, sizeof b) > 0 && most_map_parse(b, &m))
    term_use_map(c, t, &m, 1, "kept from an earlier start");
  else if (!t->map_known) {
    most_term_defaults(c, t);
    term_text_override(c, t);
  }
  slot_name(name, "most_tx_", t->inst);
  if (most_state_read(c, name, b, sizeof b) > 0 && (b[0] == '0' || b[0] == '1' || b[0] == '4')) {
    t->tx = (uint8_t)(b[0] - '0');
    t->tx_state = TXS_OK;
    t->tx_kept = 1;
  }
  /* hud_hide (PR #13, FreZZZeR): handles made invisible on every picture, for a surface the cluster shows itself over other
   * content (an F30 6WB puts its own distance bar on 0x15/0x16 over the speed: "21 22", car-verified). */
  nh = most_pref_num(c, "hud_hide", hide, 8);
  t->n_hide = 0;
  for (i = 0; i < nh; i++)
    if (hide[i] && hide[i] < 0x10000) t->hide[t->n_hide++] = (uint16_t)hide[i];
}

/* The type one call goes with (switch most_mix, on by default; 0 = off): while the terminal is on a MOST High type, only the segments of a
 * bitmap (CALL_BMP) take it; the small calls (polygons, texts, frame switches, the bar) go on the control channel, call by call, as
 * the BMW navigation and Wayglass send them (MOST High only for ImageAddBitmap). Car 2026-12-10, F54 with most_tx 1: the arrow came
 * seconds late. Not for a family that refuses type 0 (CHS_QUIRK_NO_TX0), and not while type 1 is on probation (the first call
 * answered on it decides it, then the mix starts); with the switch most_tx it mixes at once. */
uint8_t term_call_tx(const struct most_ctx *c, const struct most_term *t, uint8_t tx, uint8_t flags)
{
  if (!MOST_TX_HIGH(tx) || !c->tx_mix || (flags & CALL_BMP)) return tx;
  if (c->pref_tx < 0 && t->tx_state != TXS_OK) return tx;
  if (c->prof && (c->prof->quirks & CHS_QUIRK_NO_TX0)) return tx;
  return 0;
}

uint8_t term_tx(const struct most_ctx *c, const struct most_term *t)
{
  if (c->pref_tx >= 0) return (uint8_t)c->pref_tx;
  return t->tx;
}

/* ---- queue -------------------------------------------------------------------------------------------------------------- */

static struct most_call *q_at(struct most_term *t, unsigned i)
{
  unsigned k = t->qh + i;
  if (k >= MOST_QUEUE) k -= MOST_QUEUE;
  return &t->q[k];
}

int term_call_ext(struct most_ctx *c, struct most_term *t, uint16_t fkt, const uint8_t *d, uint32_t n, const uint8_t *ext,
                  uint32_t ext_n, uint8_t tx, uint8_t flags)
{
  struct most_call *k;
  if (!t->q) return -1;
  if (t->qn >= MOST_QUEUE || n > MOST_CALL_DATA) {
    most_log(c, 0, "most: 82/%02x queue full, call %03x dropped (the picture is drawn again)", t->inst, fkt);
    t->redraw_due = 1;
    return -1;
  }
  k = q_at(t, t->qn);
  k->fkt = fkt;
  k->n = (uint16_t)n;
  k->tx = tx;
  k->flags = flags;
  k->area = 0;
  k->ext = ext;
  k->ext_n = ext_n;
  if (n) memcpy(k->d, d, n);
  t->qn++;
  return 0;
}

int term_call(struct most_ctx *c, struct most_term *t, uint16_t fkt, const uint8_t *d, uint32_t n, uint8_t tx, uint8_t flags)
{
  return term_call_ext(c, t, fkt, d, n, 0, 0, tx, flags);
}

void term_end_group(struct most_term *t)
{
  if (t->qn) q_at(t, t->qn - 1)->flags |= CALL_END;
}

void term_drop_queue(struct most_term *t)
{
  unsigned keep = t->inf.kind == INF_SINGLE && t->qn ? 1u : 0u; /* the call on the wire stays until its answer */
  t->qn = (uint16_t)keep;
}

int term_idle(const struct most_term *t)
{
  return t->qn == 0 && t->inf.kind == INF_NONE;
}

/* ---- our calls, for telling them from another client's (hud.h isOurs) ----------------------------------------------------- */
/* Our calls come back to every subscriber with the head unit's node address as the source (0x2000, shared by the service and BMW's
 * navigation), and copies of the cluster's answers to them reach other devices (CHS_M_SEEN): a call equal (terminal, function and
 * payload) to one of the last 256 we sent is ours, not the BMW navigation (like NBT-AAD's RecentCalls; one picture can be more than
 * 32 calls). The terminal is the request's destination, or the answer's source (an answer comes from the cluster). */
static unsigned note_sent(struct most_ctx *c, const struct most_term *t, const struct most_call *call)
{
  uint32_t h = 2166136261u, i;
  unsigned k = c->recent_n & 255u;
  for (i = 0; i < call->n; i++) h = (h ^ call->d[i]) * 16777619u;
  for (i = 0; i < call->ext_n; i++) h = (h ^ call->ext[i]) * 16777619u;
  c->recent[k].fkt = call->fkt;
  c->recent[k].n = (uint16_t)(call->n + call->ext_n);
  c->recent[k].dst = t->host;
  c->recent[k].inst = t->inst;
  c->recent[k].h = h;
  c->recent[k].t = most_now(c) | 1u;
  c->recent_n++;
  return k;
}

/* A call that did not go out cannot come back as an echo: its entry would make the same call of another client (the BMW
 * navigation) within 5 s look like ours (FreZZZeR, nbtevo PR #37). */
static void unnote(struct most_ctx *c, unsigned k)
{
  c->recent[k & 255u].t = 0;
}

/* Only calls that change what the terminal shows count as another client drawing; getters (ImageGetSize 0xC04 and the like) do
 * not. Another client's size question on 0x1f made the service take a 6WA for a 6WB, and one on another handle paused our picture
 * as a warning over it (FreZZZeR, nbtevo PR #37: its list). */
static int changes_hud(uint16_t fkt)
{
  switch (fkt) {
  case 0x200: case 0x203: case 0x204: case 0x20E: case 0x210: case 0x218: case 0x219: case 0x21B: case 0x21C: case 0x21D:
  case 0x21E: case 0x21F: case 0x220: case 0x227: case 0x229: case 0x22B: case 0xC03: case 0xC05: case 0xC06: case 0xC07:
  case 0xC09:
    return 1;
  default:
    return 0;
  }
}

/* direct: our own link delivered rx (the echo comes once). Then an echo of our frame's SetVisibility uses its entry up: BMW's navigation
 * can send the same call from the same node address right after ours, and that one must count as its own (PR 3). Not for messages
 * forwarded by another process: there one call of ours comes as its echo and again as copies of the cluster's answer. */
static int is_ours(struct most_ctx *c, const struct most_term *t, const struct most_rx *rx, int direct)
{
  uint32_t now = most_now(c);
  uint16_t host = rx->op <= 8 ? rx->dst : rx->src; /* a request goes to the terminal's host, an answer comes from it */
  unsigned i;
  for (i = 0; i < 256; i++)
    if (c->recent[i].t && c->recent[i].dst == host && c->recent[i].inst == rx->inst &&
        c->recent[i].fkt == rx->fkt && c->recent[i].n == rx->full && c->recent[i].h == rx->hash &&
        chs_since(now, c->recent[i].t) < 5000) {
      if (direct && rx->op <= 8 && rx->fkt == F_SETVIS && rx->n == 3 && (uint16_t)(rx->d[0] << 8 | rx->d[1]) == t->map.frame)
        c->recent[i].t = 0;
      return 1;
    }
  return 0;
}

/* ---- sending ------------------------------------------------------------------------------------------------------------ */

static int send_single(struct most_ctx *c, struct most_term *t, const struct most_call *k, uint8_t tx)
{
  uint32_t n = k->n + k->ext_n;
  const uint8_t *p = k->d;
  if (k->ext_n) {
    if (n > sizeof c->tmp) return -1;
    memcpy(c->tmp, k->d, k->n);
    memcpy(c->tmp + k->n, k->ext, k->ext_n);
    p = c->tmp;
  }
  {
    unsigned r = note_sent(c, t, k);
    int rc;
    t->sent++;
    rc = c->link->send(c->link, t->host, MOST_FB_HUD, t->inst, k->fkt, MOST_OP_START_RA, p, n, tx);
    if (rc < 0) unnote(c, r);
    return rc;
  }
}

static void tx4_reset(struct most_term *t)
{
  t->tx4_first_ms = 0;
  t->tx4_taken = 0;
  t->tx4_na = 0;
}

static int is_pic_call(uint16_t fkt)
{
  return fkt == F_POLYGON || fkt == F_REMOVEALL || fkt == F_SWITCHVIS;
}

/* CHS_QUIRK_KOMBI_NAV (MINI digital, unit 6690): its junction view 0x13 and guidance frames show only while the cluster's
 * KombiSelection is "navigation" (0x0400). The head unit sets it with E0/0 702 Set, exactly 2 bytes, big-endian 04 00: the
 * graphics unit hands it to its function processor (link 1B36), which sends KombiSelection back (link 1A1D; HMIEmu, read from the
 * 6690 / 668e images and run 2026-12-12). 00 04 takes the view away. Without it the pictures draw only when the cluster happens to
 * be in its navigation view (tester's MINI digital: the sample video ran twice out of many). Sent before the first call of a
 * picture run (a C05, polygon or buffer swap queued; not the set-up) and again every 30 s while pictures go (the driver or the cluster may switch the view). Switch kombi_nav 0: never. */
static void kombi_nav(struct most_ctx *c, struct most_term *t, uint32_t now)
{
  static const uint8_t nav[2] = { 0x04, 0x00 };
  if (!c->prof || !(c->prof->quirks & CHS_QUIRK_KOMBI_NAV) || c->knav_off || !t->host || !c->link || !c->link->send) return;
  if (t->knav_ms && chs_since(now, t->knav_ms) < 30000) return;
  { /* only for pictures: the terminal's set-up at the service's start leaves the cluster's view alone */
    uint16_t i;
    for (i = 0; i < t->qn; i++) {
      uint16_t f = q_at(t, i)->fkt;
      if (f == F_BITMAP || f == F_POLYGON || f == F_SWITCHVIS) break;
    }
    if (i == t->qn) return;
  }
  if (!t->knav_ms) most_log(c, 0, "most: %04x: the cluster's navigation view selected (E0/0 702 Set 0400) before our pictures", t->host);
  t->knav_ms = now | 1u;
  c->link->send(c->link, t->host, MOST_FB_KOMBI, 0, F_KOMBISEL, MOST_OP_SET, nav, 2, 0);
}

/* type 4 decided by the answers as they come (a batch_async link, see most_int.h) */
static int tx4_async(const struct most_ctx *c, const struct most_term *t)
{
  return c->link->batch_async && !c->link->batch_tx1 && t->tx == 4 && t->tx_state == TXS_PROBE && c->pref_tx < 0;
}

static void tx_ok(struct most_ctx *c, struct most_term *t)
{
  char name[24];
  if (t->tx_state == TXS_OK || c->pref_tx >= 0) return;
  t->tx_state = TXS_OK;
  slot_name(name, "most_tx_", t->inst);
  most_state_write(c, name, t->tx == 4 ? "4\n" : t->tx == 1 ? "1\n" : "0\n");
  most_log(c, 1, "most: 82/%02x takes transmission type %u", t->inst, t->tx);
}

/* a type 4 batch, or a type 1 call on probation, refused or unanswered */
static void tx_failed(struct most_ctx *c, struct most_term *t, const char *why)
{
  const struct chs_profile_display *pd = most_pd(c, t);
  char name[24];
  t->inf.kind = INF_NONE;
  t->qn = 0;
  tx4_reset(t);
  if (c->pref_tx >= 0) {
    most_log(c, 0, "most: 82/%02x: batch %s; type %d forced by the switch most_tx, kept", t->inst, why, c->pref_tx);
    return;
  }
  if (t->tx_state == TXS_OK) {
    most_log(c, 1, "most: 82/%02x: batch %s (type already decided)", t->inst, why);
    if (t->bs.active) { /* the rest of the queue is gone: a picture with holes is not finished */
      t->bs.active = 0;
      most_log(c, 1, "most: 82/%02x: picture dropped", t->inst);
    }
    return;
  }
  if (t->tx == 4 && pd && pd->most_tx_fallback == 1) {
    t->tx = 1; /* on probation, decided by the first answer (term_pump) */
    t->tx_state = TXS_PROBE;
    most_log(c, 0, "most: 82/%02x: batch %s: type 1 on probation", t->inst, why);
  } else if (c->prof->quirks & CHS_QUIRK_NO_TX0) {
    t->tx = pd && pd->most_tx != 0xFF ? pd->most_tx : 4; /* tried again from the start */
    t->tx_state = TXS_FAILED;
    t->tx_fail_ms = most_now(c);
    most_log(c, 0, "most: 82/%02x: %s; this family takes no type 0: unavailable, tried again in 10 s", t->inst, why);
  } else {
    t->tx = 0;
    t->tx_state = TXS_OK;
    slot_name(name, "most_tx_", t->inst);
    most_state_write(c, name, "0\n");
    most_log(c, 0, "most: 82/%02x: %s: type 0 from now on (kept)", t->inst, why);
  }
  /* the size questions that went with the refused or unanswered batch are asked again on the new type */
  if (t->measuring && !t->meas_ok) {
    t->measuring = 0;
    t->measure_due = 1;
  }
  if (t->bmp_meas == 1) t->bmp_meas = 0;
  /* the picture in the junction view goes again on the new type, from its compressed copy (still in the slot's buffer) */
  if (t->bs.len && t->bs.area < CHS_AREAS && t->bmp_shown[t->bs.area]) t->bmp_redo = (uint8_t)(t->bs.area + 1);
  draw_forget(c, t);
  t->redraw_due = 1;
  most_changed(c, CHS_CHG_CAPS);
}

/* Builds and sends one batch from the head of the queue; returns the calls taken. */
static unsigned send_batch(struct most_ctx *c, struct most_term *t)
{
  uint8_t *r = c->tmp;
  uint32_t len = 0;
  unsigned taken = 0;
  struct most_inflight *f = &t->inf;
  f->expect = 0;
  while (taken < t->qn && taken < 64) {
    struct most_call *k = q_at(t, taken);
    uint32_t dn = k->n + k->ext_n;
    if ((k->tx != MOST_TX_TERM) || (k->flags & CALL_SINGLE) || dn > MOST_REC_MAX) break;
    if (len + 4 + dn > MOST_BATCH_MAX) break;
    r[len] = (uint8_t)(k->fkt >> 4);
    r[len + 1] = (uint8_t)((k->fkt & 15) << 4 | MOST_OP_START_RA);
    r[len + 2] = (uint8_t)(dn >> 8);
    r[len + 3] = (uint8_t)dn;
    memcpy(r + len + 4, k->d, k->n);
    if (k->ext_n) memcpy(r + len + 4 + k->n, k->ext, k->ext_n);
    len += 4 + dn;
    f->rk[taken] = (uint8_t)note_sent(c, t, k);
    f->fk[taken] = k->fkt;
    taken++;
    if (k->flags & CALL_END) break;
  }
  if (!taken) return 0;
  t->qh = (uint16_t)(t->qh + taken >= MOST_QUEUE ? t->qh + taken - MOST_QUEUE : t->qh + taken);
  t->qn = (uint16_t)(t->qn - taken);
  t->sent += taken;
  f->kind = INF_BATCH;
  f->expect = (uint16_t)taken;
  f->got = 0;
  f->refused = 0;
  f->busy = 0;
  f->answered = 0;
  f->sent_ms = most_now(c);
  if (c->link->send_batch(c->link, t->host, t->inst, r, len) < 0) {
    unsigned i;
    for (i = 0; i < taken; i++) unnote(c, f->rk[i]);
  }
  /* the packetizer flush right after the batch's calls: the J5 sends them now, not at its timer (most_int.h, link_dsi.c) */
  if (c->link->flush && !c->link->batch_tx1) c->link->flush(c->link, t->host, t->inst, f->fk[taken - 1]);
  if (c->link->batch_async && !c->link->batch_tx1) {
    /* not waited for as a whole: the next batch goes now; on probation the answers decide as they come (term_pump) */
    unsigned i;
    if (tx4_async(c, t) && !t->tx4_first_ms)
      for (i = 0; i < taken; i++)
        if (is_pic_call(f->fk[i])) {
          t->tx4_first_ms = f->sent_ms ? f->sent_ms : 1;
          break;
        }
    f->kind = INF_NONE;
  }
  return taken;
}

static void pop(struct most_term *t)
{
  if (!t->qn) return;
  t->qh = (uint16_t)(t->qh + 1 >= MOST_QUEUE ? 0 : t->qh + 1);
  t->qn--;
}

int term_wait_left(struct most_ctx *c, struct most_term *t)
{
  const struct most_inflight *f = &t->inf;
  int32_t e;
  if (!c->pref_wait || !t->host || f->kind != INF_SINGLE || f->answered || t->qn < 2) return -1;
  if (f->tx == 1 && t->tx_state == TXS_PROBE && c->pref_tx < 0) return -1; /* type 1 on probation waits for its answer */
  e = chs_since(most_now(c), f->sent_ms);
  return e >= (int32_t)c->pref_wait ? 0 : (int)(c->pref_wait - e);
}

/* Sends what the pacing allows now. Never waits. */
void term_pump(struct most_ctx *c, struct most_term *t)
{
  unsigned budget = 64;
  uint32_t now = most_now(c);
  uint16_t pace = c->pref_wait ? c->pref_wait : t->pace_ms ? t->pace_ms : MOST_PACE_MS;
  if (!t->host || !c->link->registered) return;
  if (tx4_async(c, t)) {
    /* type 4 on probation over DSI (issue #46 branch, txSwitch): a picture call taken decides it; 3 refused as not available (0x41)
     * or none answered in 8 s, and none taken, fail it */
    if (t->tx4_taken) {
      tx_ok(c, t);
    } else if (t->tx4_na >= 3) {
      tx_failed(c, t, "3 picture calls refused as not available (0x41)");
      return;
    } else if (t->tx4_first_ms && chs_since(now, t->tx4_first_ms) >= MOST_TX4_SILENT_MS) {
      tx_failed(c, t, "no picture call answered in 8 s");
      return;
    }
  }
  while (budget--) {
    struct most_inflight *f = &t->inf;
    if (f->kind == INF_SINGLE) {
      if (f->answered && f->busy && f->retries < 5 && !c->pref_wait) { /* call_wait: an answer may be the previous call's */
        /* 0x40 busy: the same call again, up to 5 times 10 ms apart (altscreen-showui "#pace ack") */
        if (chs_since(now, f->ans_ms) < 10) return;
        f->retries++;
        f->answered = 0;
        f->busy = 0;
        f->sent_ms = now;
        if (t->qn) send_single(c, t, q_at(t, 0), f->tx);
        return;
      }
      if (f->tx == 1 && t->tx_state == TXS_PROBE && c->pref_tx < 0) { /* type 1 on probation: the first answer decides */
        if (f->answered && f->err) {
          tx_failed(c, t, "a type 1 call refused");
          return;
        }
        if (f->answered) {
          tx_ok(c, t);
        } else if (chs_since(now, f->sent_ms) >= 3000) {
          tx_failed(c, t, "a type 1 call not answered in 3 s");
          return;
        } else {
          return;
        }
      }
      if (f->answered || chs_since(now, f->sent_ms) >= pace ||
          (c->pref_b2b && f->fkt == F_REMOVEALL && t->qn >= 2 && q_at(t, 1)->fkt == F_BITMAP)) {
        /* bmp_b2b: the clear's answer is not waited for (it comes while the picture is on its way and is ignored) */
        f->kind = INF_NONE;
        pop(t);
        continue;
      }
      return;
    }
    if (f->kind == INF_BATCH) {
      if (f->refused) {
        tx_failed(c, t, "refused");
        return;
      }
      if (f->got >= f->expect) {
        if (f->got && f->busy == f->got && t->tx_state != TXS_OK)
          tx_failed(c, t, "answered only with errors");
        else
          tx_ok(c, t);
        f->kind = INF_NONE;
        continue;
      }
      if (chs_since(now, f->sent_ms) >= 3000) {
        if (!f->got) {
          tx_failed(c, t, "not answered in 3 s");
          return;
        }
        tx_ok(c, t);
        f->kind = INF_NONE;
        continue;
      }
      return;
    }
    if (t->tx_state == TXS_FAILED) { /* NO_TX0: type 4 tried again after 10 s (nothing is queued while it failed) */
      if (chs_since(now, t->tx_fail_ms) < 10000) return;
      t->tx_state = TXS_PROBE;
      tx4_reset(t);
      t->redraw_due = 1;
      most_changed(c, CHS_CHG_CAPS);
    }
    if (!t->qn) {
      draw_bitmap_feed(c, t);
      if (!t->qn) return;
    }
    if (t->disp < CHS_DISPLAYS && factory_of(c, t)) {
      /* BMW's own output holds the display: what we had queued is dropped (the core draws again when it ends) */
      t->qn = 0;
      t->bs.active = 0;
      return;
    }
    kombi_nav(c, t, now);
    {
      struct most_call *k = q_at(t, 0);
      uint8_t tx = k->tx == MOST_TX_TERM ? term_call_tx(c, t, term_tx(c, t), k->flags) : k->tx;
      if (tx == 4 && k->tx == MOST_TX_TERM && !(k->flags & CALL_SINGLE) && k->n + k->ext_n <= MOST_REC_MAX) {
        send_batch(c, t);
        return; /* one batch at a time, its answers pace the next */
      }
      f->kind = INF_SINGLE;
      f->tx = tx;
      f->fkt = k->fkt;
      f->retries = 0;
      f->answered = 0;
      f->busy = 0;
      f->refused = 0;
      f->sent_ms = now;
      send_single(c, t, k, tx);
    }
  }
}

/* ---- answers and what passes on the bus ---------------------------------------------------------------------------------- */

static struct most_term *term_of_inst(struct most_ctx *c, uint8_t inst)
{
  return inst == 0 ? &c->term[0] : inst == 2 ? &c->term[1] : 0;
}

static void on_answer(struct most_ctx *c, struct most_term *t, const struct most_rx *rx)
{
  struct most_inflight *f = &t->inf;
  int err = rx->op == MOST_OP_ERRORACK || rx->op == MOST_OP_ERROR;
  uint8_t code = rx->n >= 3 ? rx->d[2] : rx->n >= 1 ? rx->d[0] : 0;
  if (rx->op == MOST_OP_RESULTACK) t->answers++;
  if (err) t->refused++;
  if (tx4_async(c, t) && is_pic_call(rx->fkt)) {
    if (rx->op == MOST_OP_RESULTACK) t->tx4_taken++;
    else if (err && code == 0x41) t->tx4_na++;
  }
  if (f->kind == INF_SINGLE && rx->fkt == f->fkt && !f->answered) {
    f->answered = 1;
    f->ans_ms = most_now(c);
    f->busy = (uint8_t)(err && code == MOST_ERR_BUSY);
    f->err = (uint8_t)(err && code != MOST_ERR_BUSY);
  } else if (f->kind == INF_BATCH) {
    if (rx->fkt == F_BATCH && err) {
      f->refused = 1; /* the 6WB refuses a control-channel 0x300 (error 41 or 04) */
    } else {
      unsigned i;
      for (i = 0; i < f->expect; i++)
        if (f->fk[i] == rx->fkt) {
          f->got++;
          if (err) f->busy++; /* errors counted, for "only errors" */
          break;
        }
    }
  }
  /* ImageGetSize answers: [handle][w][h] (F54, 6 bytes) or [handle][01][w][h] (6WB, 7 bytes), sizes u16 big-endian. The F54 also
   * answers for handles it does not have, with 0 x 0: only a real size counts. */
  if (rx->fkt == F_GETSIZE) {
    if (rx->op == MOST_OP_RESULTACK && (rx->n == 6 || rx->n == 7)) {
      const uint8_t *a = rx->d + (rx->n == 7 ? 3 : 2);
      detect_on_size(c, t, (uint16_t)(rx->d[0] << 8 | rx->d[1]), (uint16_t)(a[0] << 8 | a[1]), (uint16_t)(a[2] << 8 | a[3]));
    } else if (err) {
      detect_on_size_error(c, t, code);
    }
  }
  if (rx->fkt == F_SETTEXT && err) {
    t->text_no++;
    text_refused(c, t, most_now(c));
  }
  if (rx->fkt == F_POLYGON || rx->fkt == F_REMOVEALL || rx->fkt == F_SWITCHVIS) {
    if (rx->op == MOST_OP_RESULTACK)
      t->pic_taken++;
    else if (err)
      t->pic_refused++;
  }
  if (err) most_log(c, 2, "most: 82/%02x refused %03x (op %x, code %02x)", t->inst, rx->fkt, rx->op, code);
}

/* What a message tells, whether our link delivered it (direct) or another process saw it and forwarded it (CHS_M_SEEN: the HMI
 * plugin; over DSI our own client gets only what is addressed to it, MINI F54 2026-12-09). A forwarded message never counts as an
 * answer to us: those come over our own link, and the HMI sees them too (dst = our device), so they would count twice. */
static void observe(struct most_ctx *c, const struct most_rx *rx, int direct)
{
  struct most_term *t;
  uint16_t self = c->link->self;
  /* day / night for the tones' colours: the HMI tells Connectivity CarPlay's night mode (AuxiliaryInput 24/70 CarPlaySetNightMode,
   * CD7; a method: sender handle, then the value, last byte non-zero = night). Read from the HMI's MOST map in hud.h. */
  if (rx->fb == 0x24 && rx->inst == 0x70 && rx->fkt == 0xCD7) {
    if (rx->n >= 1 && (rx->op == 0 || rx->op == 2 || rx->op == 6 || rx->op == 0xC)) {
      int8_t n = (int8_t)(rx->d[rx->n - 1] != 0);
      if (n != c->night) {
        c->night = n;
        most_log(c, 1, "most: %s (CarPlay night mode from the HMI)", n ? "night" : "day");
        most_changed(c, CHS_CHG_NIGHT); /* draw_step draws the kept drawing again where a tone's colour changed */
      }
    }
    return;
  }
  if (rx->fb != MOST_FB_HUD) return;
  t = term_of_inst(c, rx->inst);
  if (!t) return;
  if (c->link->batch_tx1 && direct && rx->dst == self && rx->src != self && rx->fkt == F_BATCH && rx->n >= 2 &&
      rx->op != MOST_OP_ERRORACK &&
      rx->op != MOST_OP_ERROR) {
    /* batch_tx1: the unit answers our block with a block (0x300): length u16, then records [fkt << 4 | op u16][length u16][data],
     * each counted as a single answer (issue #46 branch c610c54) */
    const uint8_t *r = rx->d + 2, *e = rx->d + rx->n;
    while (r + 4 <= e) {
      struct most_rx a = *rx;
      uint16_t rn = (uint16_t)(r[2] << 8 | r[3]);
      if (r + 4 + rn > e) break;
      a.fkt = (uint16_t)(r[0] << 4 | r[1] >> 4);
      a.op = (uint8_t)(r[1] & 15);
      a.d = r + 4;
      a.n = rn;
      a.full = rn;
      if (a.op == MOST_OP_RESULTACK || a.op == MOST_OP_ERRORACK || a.op == MOST_OP_ERROR) on_answer(c, t, &a);
      r += 4 + rn;
    }
    return;
  }
  if (direct && rx->dst == self && rx->src != self &&
      (rx->op == MOST_OP_RESULTACK || rx->op == MOST_OP_ERRORACK || rx->op == MOST_OP_ERROR))
    on_answer(c, t, rx);
  /* HUDSelection status, to whoever asked (hud-cc-recover) */
  if (rx->fkt == F_HUDSEL && rx->op == MOST_OP_STATUS && rx->src != self && rx->n >= 2)
    factory_on_hudsel(c, t, (uint16_t)(rx->d[0] << 8 | rx->d[1]));
  /* the navigation's set-up answers (the cluster's ResultAck to another client: we create nothing), per terminal */
  if (rx->op == MOST_OP_RESULTACK && rx->src != self && rx->dst != self && rx->normal &&
      (rx->fkt == F_CREATE || rx->fkt == F_FRAMEADD)) {
    struct most_learner *L = &t->learn;
    if (rx->fkt == F_CREATE) {
      most_learner_created(L, rx->d, rx->n);
    } else {
      uint16_t bar = L->m.bar;
      int now = most_learner_added(L, rx->d, rx->n);
      if (now || (L->done && L->m.bar != bar)) t->learnt_due = (uint8_t)(1 + L->text_first); /* complete, or the bargraph after */
    }
  }
  /* the HUD's answers to the navigation's texts (1.5.0, issue #28): which handles its texts are on */
  if (rx->op == MOST_OP_RESULTACK && rx->src != self && rx->dst != self && rx->normal && rx->fkt == F_SETTEXT && rx->n >= 2)
    text_seen(t, (uint16_t)(rx->d[0] << 8 | rx->d[1]), most_now(c));
  /* another client (the BMW navigation) drawing */
  if (rx->op <= 8 && rx->src != self && rx->normal && changes_hud(rx->fkt) && t->host && rx->dst == t->host &&
      !is_ours(c, t, rx, direct)) { /* to the terminal we draw on (PR #37) */
    if (t->slot == 0 && rx->n >= 2) {
      uint16_t h = (uint16_t)(rx->d[0] << 8 | rx->d[1]);
      if (h >= 0x18 && h <= 0x35) c->seen6wb = 1; /* 6WB: the F54's end at 0x17 */
    }
    if (direct && !c->direct_foreign) {
      c->direct_foreign = 1;
      most_log(c, 1, "most: our link delivers other clients' calls itself: messages forwarded by another process (SEEN) not used");
    }
    factory_on_foreign(c, t, rx);
  }
  /* Forwarded only: the cluster's answer to another client's drawing call. The HMI's DSI client sees what comes from the bus, not
   * what other clients of its own unit send: in every car log its "HUD seen" lines are the cluster's answers (0101>201f op d, the
   * BMW navigation's client on the F06, issue #28; 0101>205a), never a request. One answer is one call, so the same rules count
   * them. Copies of answers to our own calls reach other devices too (F54 2026-12-02: 204 / 219 / 21B, 0101>201f, data equal to
   * our call's): is_ours() drops those like our echoes. Answers to us (dst = our device) are never another client's. */
  else if (!direct && rx->op == MOST_OP_RESULTACK && rx->src != self && rx->dst != self && rx->normal && changes_hud(rx->fkt) &&
           t->host && rx->src == t->host && !is_ours(c, t, rx, 0))
    factory_on_foreign(c, t, rx);
}

void term_on_rx(struct most_ctx *c, const struct most_rx *rx)
{
  observe(c, rx, 1);
}

/* A message the HMI plugin saw (CHS_M_SEEN). Not used once our own link has delivered another client's call: then every sign
 * comes twice, and the burst count (4 in 3 s) would start at 2. */
void term_on_seen(struct most_ctx *c, const struct most_rx *rx)
{
  if (c->direct_foreign) return;
  if (!c->seen_any) {
    c->seen_any = 1;
    most_log(c, 1, "most: first MOST message forwarded by another process (SEEN): %04x -> %04x %02x/%02x fkt %03x op %x", rx->src,
             rx->dst, rx->fb, rx->inst, rx->fkt, rx->op);
  }
  observe(c, rx, 0);
}

/* a set-up the navigation completed: kept, and used */
void term_take_learnt(struct most_ctx *c, struct most_term *t)
{
  char name[24], txt[64];
  uint8_t v = t->learnt_due;
  if (!v) return;
  t->learnt_due = 0;
  if (most_map_format(&t->learn.m, txt, sizeof txt)) {
    slot_name(name, "most_handles_", t->inst);
    most_state_write(c, name, txt);
  }
  term_use_map(c, t, &t->learn.m, 2, v == 2 ? "from the navigation's set-up, frames 11-13, untried" : "from the navigation's set-up");
  if (t->have_d || t->side_n) t->redraw_due = 1;
}
