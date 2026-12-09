/* factory.c - BMW's own output on a terminal (moved from hud.h navSeen / coverStep and the hud-cc-recover branch's hudSel /
 * hudWatch). Three signs, any of them makes factory_active(display) 1:
 *
 *  1. The BMW navigation guiding (1.3.2). It builds its pictures in bursts (RemoveAll, polygons, the buffer swap), and between them
 *     sends the distance text and bar. nbt-android-auto, on a 6WB: "single stray results made v2 yield wrongly", so a burst of 4
 *     picture calls (21D 21E 20E 220 C05 C09) within 3 s starts a 5 s yield; while it yields, any drawing call of another client
 *     keeps it 5 s more. Until 1.3.2 one call of any kind started it, so a text, a visibility or the position marker that another
 *     client sends now and then could keep our picture away for good.
 *  2. Cover (1.4.5, ghackt issue #5, G30 NBT Evo ID6: "navigation guidance doesn't return after a speed camera alert"): a drawing
 *     call of another client that does not start the yield while our picture is up covers it until the other client has been quiet
 *     4 s. A client that never stops (more than 15 s at a stretch: the stray senders 1.3.2 met) is ignored for the session.
 *  3. HUDSelection (C01 status; bit 0x4000 is set by the cluster while it shows guidance; hud-cc-recover, MINI F54 with windscreen
 *     HUD: the directions left the HUD after a check-control warning and did not come back until a restart). When the bit goes off
 *     under our picture the display is BMW's for 5 s, then released once (the core draws again), then 10 s, then 20 s; after the
 *     third release it is left as it is. The bit coming back ends it.
 *  4. The flag file $CHS_SHM_DIR/clusterhud-ric-factory ("route" / "both" / "1": both displays, "cluster", "hud", "0" or absent:
 *     none; read every 250 ms), written by whoever can tell that BMW's navigation guides: the service's own D-Bus watcher on
 *     EntryNav2 (svc/navwatch.c: EB navigation draws its own HUD guidance while it guides, and over vMOST our client never sees
 *     its calls, QEMU 2026-12-09), or another process on NBT Evo. The same file and words as someip-ric (ric_factory.h).
 *
 * bmw-6wb (PirouetteFlip's findings, seen in one F33 LCI with a 6WB cluster and a windscreen HUD):
 *  - A speed camera warning on the HUD (82/02) is texts 0x1a / 0x1c / 0x1b, the bar 0x35 (PotentiometerSetValue ending 00; ours
 *    end 02) counting down, C07 00 26 00 17 02 twice, the texts again. It lasts minutes, longer than the 15 s that marks a stray
 *    sender, and a 204 of ours on the HUD's cells during it took the camera picture away. A cover that saw that bar lasts until the
 *    bar reached 0 and its texts have been quiet 3 s, or the car has driven more than 100 m since the bar's last value (300 m when
 *    that value was 1000 m or more), at most 300 s. The distance comes from the BMW navigation's GPS (52/00 C17, factory_on_gps)
 *    while one came within 3 s; without it, 60 s without a new bar value ends it. A cover without the bar keeps the rule of 2.
 *  - C01 on 82/00, first byte bit 0x40, is the HUD's own button: off, the HUD empties every cell and is held here (nothing is sent
 *    to it); on again, it is released 1.5 s later, so the core draws everything on it again (the HUD came back empty before).
 *
 * Nothing is drawn again here when factory output ends: the core calls forget() and show_*() itself.
 */
#include "most_int.h"

static int picture_call(uint16_t fkt)
{
  return fkt == 0x21D || fkt == 0x21E || fkt == 0x20E || fkt == 0x220 || fkt == 0xC05 || fkt == 0xC09;
}

void factory_on_foreign(struct most_ctx *c, struct most_term *t, const struct most_rx *rx)
{
  uint32_t now = most_now(c);
  int waiting = t->nav_ms && chs_since(now, t->nav_ms) < 5000;
  int starts;
  if (picture_call(rx->fkt)) {
    if (!t->burst_n || chs_since(now, t->burst_ms) > 3000) {
      t->burst_ms = now;
      t->burst_n = 0;
    }
    t->burst_n++;
  }
  starts = !waiting && picture_call(rx->fkt) && t->burst_n >= 4;
  if (t->foreign_logged < 8) {
    t->foreign_logged++;
    most_log(c, 1, "most: other client on 82/%02x: %04x -> %04x fkt %03x op %u [%02x %02x %02x %02x]%s", t->inst, rx->src, rx->dst,
             rx->fkt, rx->op, rx->n > 0 ? rx->d[0] : 0, rx->n > 1 ? rx->d[1] : 0, rx->n > 2 ? rx->d[2] : 0, rx->n > 3 ? rx->d[3] : 0,
             waiting ? ": the BMW navigation, still waiting" : starts ? ": 4 picture calls in 3 s, the BMW navigation draws" : ": not counted alone");
  }
  if (waiting || starts)
    t->nav_ms = now | 1u;
  else
    t->cover_ms = now | 1u; /* not the navigation's burst: maybe a warning over our picture */
  if (term_is_6wb_hud(c, t) && !waiting && !starts && rx->n >= 2) {
    uint16_t h = (uint16_t)(rx->d[0] << 8 | rx->d[1]);
    if (rx->fkt == F_BARVALUE && h == 0x35 && rx->n >= 7 && rx->d[6] == 0) { /* the warning's bar: the value in metres, ending 00 */
      uint32_t v = (uint32_t)rx->d[2] << 24 | (uint32_t)rx->d[3] << 16 | (uint32_t)rx->d[4] << 8 | rx->d[5];
      if (!t->wb_bar) {
        t->wb_bar = 1;
        t->wb_from = now | 1u;
        most_log(c, 1, "most: 82/02 a speed camera warning (its bar at %u m): ours waits until it ends", (unsigned)v);
      }
      t->wb_val = v;
      t->wb_val_ms = now | 1u;
      t->wb_odo = c->odo_cm;
    } else if (rx->fkt == F_SETTEXT && (h == t->map.street || h == t->map.dist || h == t->map.unit)) {
      t->wb_text_ms = now | 1u;
    }
  }
}

/* 52/00 C17: [0-3] longitude, [4-7] latitude, [8] 04 a fix (02 none: the last position kept), [12-13] speed in cm/s. Between two
 * with a fix at most 3 s apart, the mean of their speeds times the time between them is added to the odometer. */
void factory_on_gps(struct most_ctx *c, const uint8_t *d, uint32_t n)
{
  uint32_t now = most_now(c);
  uint16_t spd;
  uint8_t fix;
  if (n < 14) return;
  fix = (uint8_t)(d[8] == 4);
  spd = (uint16_t)(d[12] << 8 | d[13]);
  if (fix && c->gps_fix && c->gps_ms) {
    uint32_t dt = (uint32_t)chs_since(now, c->gps_ms);
    if (dt <= 3000) c->odo_cm += ((uint32_t)c->gps_spd + spd) * dt / 2000u;
  }
  if (!c->gps_ms) most_log(c, 1, "most: the BMW navigation's GPS (52/00 C17) is seen: a warning on the HUD ends by the distance driven");
  c->gps_ms = now | 1u;
  c->gps_fix = fix;
  c->gps_spd = spd;
}

/* bmw-6wb: C01 status on 82/00, its first byte */
void factory_on_hud_button(struct most_ctx *c, uint8_t b0)
{
  int on = (b0 & 0x40) != 0;
  if (on == c->hud_btn) return;
  most_log(c, 1, "most: the 6WB HUD %s (82/00 C01 %02x)", on ? "is on" : "is off by its button", b0);
  if (!on && c->hud_btn == 1) c->hud_btn_off = 1; /* held only after it was seen on: off from the first status may mean another thing */
  if (on && c->hud_btn == 0 && c->hud_btn_off) c->hud_back_ms = most_now(c) | 1u;
  if (on) c->hud_btn_off = 0;
  c->hud_btn = (int8_t)on;
}

/* bmw-6wb HUD: a speed camera warning that showed its bar, over? 1 while it holds */
static int bar_cover(struct most_ctx *c, struct most_term *t, uint32_t now)
{
  int gps = c->gps_ms && c->gps_fix && chs_since(now, c->gps_ms) < 3000;
  const char *why = 0;
  if (!t->wb_bar) return 0;
  if (t->wb_val == 0 && chs_since(now, t->wb_val_ms) >= 3000 && (!t->wb_text_ms || chs_since(now, t->wb_text_ms) >= 3000))
    why = "its bar reached 0 and its texts are quiet";
  else if (gps && c->odo_cm - t->wb_odo > (t->wb_val >= 1000 ? 30000u : 10000u))
    why = t->wb_val >= 1000 ? "300 m driven since its bar's last value" : "100 m driven since its bar's last value";
  else if (!gps && chs_since(now, t->wb_val_ms) >= 60000)
    why = "60 s without a new bar value (no GPS)";
  else if (chs_since(now, t->wb_from) >= 300000)
    why = "300 s";
  if (!why) return 1;
  most_log(c, 1, "most: 82/02 the speed camera warning is over: %s", why);
  t->wb_bar = 0;
  t->wb_text_ms = 0;
  t->cover_ms = 0;
  t->cover_from = 0;
  return 0;
}

void factory_on_hudsel(struct most_ctx *c, struct most_term *t, uint16_t v)
{
  uint8_t had = t->sel_known;
  uint16_t old = t->sel_val;
  if (had && v == old) return;
  t->sel_val = v;
  t->sel_known = 1;
  if (had)
    most_log(c, 1, "most: 82/%02x HUDSelection %04x -> %04x (our picture %s)", t->inst, old, v, t->shown ? "up" : "not up");
  else
    most_log(c, 1, "most: 82/%02x HUDSelection %04x (first seen; our picture %s)", t->inst, v, t->shown ? "up" : "not up");
  if (v & 0x4000) {
    t->sel_lost_ms = 0;
    t->sel_tries = 0;
    t->sel_rel_ms = 0;
  } else if (had && (old & 0x4000) && t->shown) {
    t->sel_lost_ms = most_now(c) | 1u;
    t->sel_tries = 0;
    t->sel_rel_ms = 0;
  }
}

static int has_word(const char *s, unsigned n, const char *w)
{
  unsigned i, k;
  for (i = 0; i < n; i++) {
    for (k = 0; w[k] && i + k < n && s[i + k] == w[k]; k++) {}
    if (!w[k]) return 1;
  }
  return 0;
}

/* sign 4: read the flag file (at most every 250 ms) into c->nav_bits */
static void nav_flag(struct most_ctx *c)
{
  uint32_t now = most_now(c);
  char b[32];
  long r;
  int fd;
  uint8_t bits = 0;
  if (c->nav_read_ms && chs_since(now, c->nav_read_ms) < 250) return;
  c->nav_read_ms = now | 1u;
  if (!c->nav_path[0]) {
    const char *d = getenv("CHS_SHM_DIR");
    chs_scopy(c->nav_path, d && *d ? d : CHS_SHM_DEFAULT, sizeof c->nav_path);
    chs_scat(c->nav_path, "/clusterhud-ric-factory", sizeof c->nav_path);
  }
  fd = open(c->nav_path, O_RDONLY);
  if (fd >= 0) {
    r = (long)read(fd, b, sizeof b);
    close(fd);
    if (r > 0) {
      unsigned n = (unsigned)r;
      if (has_word(b, n, "both") || has_word(b, n, "route") || has_word(b, n, "1"))
        bits = (uint8_t)((1u << CHS_DISPLAY_CLUSTER) | (1u << CHS_DISPLAY_HUD));
      if (has_word(b, n, "cluster")) bits |= (uint8_t)(1u << CHS_DISPLAY_CLUSTER);
      if (has_word(b, n, "hud")) bits |= (uint8_t)(1u << CHS_DISPLAY_HUD);
    }
  }
  if (bits != c->nav_bits) {
    most_log(c, 1, "most: BMW navigation flag: %s", bits == 3 ? "guides" : bits == 2 ? "holds the HUD" : bits ? "holds the cluster" : "not guiding");
    c->nav_bits = bits;
  }
}

int factory_of(struct most_ctx *c, struct most_term *t)
{
  (void)c;
  return t->factory_last;
}

static int compute(struct most_ctx *c, struct most_term *t)
{
  uint32_t now = most_now(c);
  int f = 0;
  /* 4. the flag file */
  if (t->disp < CHS_DISPLAYS && (c->nav_bits & (1u << t->disp))) f = 1;
  /* 1. the navigation's yield */
  if (t->nav_ms && chs_since(now, t->nav_ms) < 5000) f = 1;
  /* 2. cover; on the 6WB's HUD a warning with its bar by its own rule */
  if (term_is_6wb_hud(c, t) && t->wb_bar) {
    if (bar_cover(c, t, now)) f = 1;
  } else {
    uint32_t cm = t->cover_ms;
    int recent = cm && chs_since(now, cm) < 4000;
    if (recent && !t->cover_off && (t->shown || t->cover_from)) {
      if (!t->cover_from) {
        t->cover_from = now | 1u;
        most_log(c, 1, "most: 82/%02x: another client drew over our picture (a warning?): we wait until it is done", t->inst);
      } else if (chs_since(now, t->cover_from) > 15000) {
        t->cover_off = 1;
        most_log(c, 0, "most: 82/%02x: the other client keeps drawing: ignored for this session", t->inst);
      }
      if (!t->cover_off) f = 1;
    } else if (t->cover_from && !recent) {
      t->cover_from = 0;
      most_log(c, 1, "most: 82/%02x: the other client is done", t->inst);
    }
  }
  /* 4. bmw-6wb: the HUD switched off by its button (held), and 1.5 s after it came back (then released: everything drawn again) */
  if (term_is_6wb_hud(c, t)) {
    if (c->hud_btn == 0 && c->hud_btn_off) f = 1;
    if (c->hud_back_ms) {
      if (chs_since(now, c->hud_back_ms) < 1500)
        f = 1;
      else {
        c->hud_back_ms = 0;
        most_log(c, 1, "most: the 6WB HUD came back: everything on it drawn again");
      }
    }
  }
  /* 3. HUDSelection bit 4000 off under our picture */
  if (t->sel_lost_ms) {
    if (t->sel_val & 0x4000) {
      t->sel_lost_ms = 0;
    } else {
      uint32_t wait = t->sel_tries == 0 ? 5000u : t->sel_tries == 1 ? 10000u : 20000u;
      if (t->sel_rel_ms && chs_since(now, t->sel_rel_ms) < 1000) {
        /* released: the core draws our picture again now */
      } else if (chs_since(now, t->sel_lost_ms) < (int32_t)wait) {
        f = 1;
      } else if (t->sel_tries >= 3) {
        t->sel_lost_ms = 0;
        most_log(c, 0, "most: 82/%02x HUDSelection bit 4000 still off after 3 redraws: left as it is", t->inst);
      } else {
        t->sel_tries++;
        t->sel_lost_ms = now | 1u;
        t->sel_rel_ms = now | 1u;
        most_log(c, 1, "most: 82/%02x HUDSelection bit 4000 went off under our picture: drawn again (%u of 3)", t->inst, t->sel_tries);
      }
    }
  }
  return f;
}

/* HUDSelection asked by the service itself, every 2 s, with the switch hud_sel_poll: over DSI the service is a client of its own
 * and never sees the status the cluster sends the HMI (F54, 2026-12-09: no HUDSelection line all session). The answer (Status, or
 * an Error when the unit has no such property) comes to us and goes through term.c as before. Off by default: on the F54 it stayed
 * 7c78 while BMW's navigation drew, so it is no sign of that; kept for watching warnings. */
static void sel_poll(struct most_ctx *c, struct most_term *t)
{
  uint32_t now = most_now(c);
  if (!c->sel_poll || !t->host || !c->link || !c->link->send) return;
  if (t->sel_poll_ms && chs_since(now, t->sel_poll_ms) < 2000) return;
  t->sel_poll_ms = now | 1u;
  {
    uint8_t tx = term_pic_tx(c, t, 0); /* type 0, or the pictures' type while one is up */
    most_send(c, t->host, MOST_FB_HUD, t->inst, F_HUDSEL, 0x1 /* Get */, 0, 0, &tx);
  }
}

void factory_step(struct most_ctx *c)
{
  unsigned i;
  nav_flag(c);
  for (i = 0; i < 2; i++) {
    struct most_term *t = &c->term[i];
    sel_poll(c, t);
    uint8_t f = (uint8_t)compute(c, t);
    if (f != t->factory_last) {
      t->factory_last = f;
      if (f) {
        t->qn = (uint16_t)(t->inf.kind == INF_SINGLE && t->qn ? 1 : 0);
        t->bs.active = 0;
      }
      if (t->disp < CHS_DISPLAYS) {
        most_log(c, 1, "most: 82/%02x: BMW's own output %s", t->inst, f ? "holds the display" : "ended");
        most_changed(c, CHS_CHG_FACTORY);
      }
    }
  }
}
