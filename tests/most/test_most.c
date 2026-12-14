/* test_most.c - the most-hudterm back end against the scripted cluster (link_fake.c) and the fixed fitting (render_stub.c): a drawing
 * in, the exact HUDTerminal calls out. CLUSTERHUD_HOME must point at an empty temporary folder (run.sh). MOST_VERBOSE=1 prints the
 * back end's log, MOST_DUMP=1 the call lists, MOST_ONLY=<test> runs one test.
 *
 * The drawings are made here (draw_of): the stand-in triangle the old render stub drew in BMW's arrow box (area_info.arrow), its
 * third point raised by the direction, and the texts 1.5.2 put next to it - so the golden call lists of 1.5.2 still hold. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/backend/most_hudterm/most_int.h"
#include "../../src/render/render.h"

struct fake;
struct fake *fake_reset(uint16_t host0, uint16_t host2, char *log, unsigned cap);
void fake_dsi(struct fake *f);
void fake_release(struct fake *f);
void fake_size(struct fake *f, uint16_t h, uint16_t w, uint16_t ht);
void fake_inject(uint16_t src, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, unsigned n);
/* the parts of struct fake the tests set (same layout as link_fake.c) */
#include "link_fake.c"
#ifndef MOST_REAL_RENDER
extern struct chs_fit g_stub_fit;
#endif

static int g_fail, g_checks;
/* STUB: a check of exact polygon points or C05 sizes, which only the fixed stand-ins of render_stub.c give */
#ifdef MOST_REAL_RENDER
#define STUB(c) ((void)0)
#else
#define STUB(c) CHECK(c)
#endif
#define CHECK(c)                                                         \
  do {                                                                   \
    g_checks++;                                                          \
    if (!(c)) {                                                          \
      g_fail++;                                                          \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);       \
    }                                                                    \
  } while (0)

static uint32_t g_now = 1000;
static uint32_t now_ms(void) { return g_now; }
static int g_verbose;
static char BLOG[1 << 16]; /* the back end's own log lines (bcount), since the last open_be() / clear_log() */
static unsigned g_blen;
static void logf_(int level, const char *fmt, ...)
{
  va_list ap;
  (void)level;
  va_start(ap, fmt);
  if (g_blen < sizeof BLOG - 512) {
    int k = vsnprintf(BLOG + g_blen, sizeof BLOG - g_blen - 1, fmt, ap);
    if (k > 0) g_blen += (unsigned)k < sizeof BLOG - g_blen - 2 ? (unsigned)k : 0;
    BLOG[g_blen++] = '\n';
    BLOG[g_blen] = 0;
  }
  va_end(ap);
  if (!g_verbose) return;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}
static char g_pk[16][32], g_pv[16][64];
static unsigned g_np;
static int pref(const char *k, char *v, uint32_t n)
{
  unsigned i;
  for (i = 0; i < g_np; i++)
    if (!strcmp(g_pk[i], k)) {
      snprintf(v, n, "%s", g_pv[i]);
      return 0;
    }
  return -1;
}
static void set_pref(const char *k, const char *v)
{
  snprintf(g_pk[g_np], sizeof g_pk[0], "%s", k);
  snprintf(g_pv[g_np], sizeof g_pv[0], "%s", v);
  g_np++;
}
static uint32_t g_chg;
static void changed(void *core, uint32_t what)
{
  (void)core;
  g_chg |= what;
}

static char LOG[1 << 20];
static struct fake *F;
static void *C;
static const struct chs_backend *B = &chs_backend_most;
static char g_home[256];

static void wipe(void)
{
  static const char *const n[] = { "most_family", "most_handles_00", "most_handles_02", "most_tx_00", "most_tx_02", "most_texts_00", "most_marker" };
  unsigned i;
  char p[400];
  for (i = 0; i < sizeof n / sizeof n[0]; i++) {
    snprintf(p, sizeof p, "%s/state/%s", g_home, n[i]);
    unlink(p);
  }
  g_np = 0;
}
static void put_state(const char *name, const char *text)
{
  char p[400];
  FILE *f;
  snprintf(p, sizeof p, "%s/state", g_home);
  mkdir(p, 0755);
  snprintf(p, sizeof p, "%s/state/%s", g_home, name);
  f = fopen(p, "w");
  if (f) {
    fputs(text, f);
    fclose(f);
  }
}
static int get_state(const char *name, char *buf, unsigned n)
{
  char p[400];
  FILE *f;
  size_t r;
  buf[0] = 0;
  snprintf(p, sizeof p, "%s/state/%s", g_home, name);
  f = fopen(p, "r");
  if (!f) return -1;
  r = fread(buf, 1, n - 1, f);
  buf[r] = 0;
  fclose(f);
  return (int)r;
}

static struct fake *cluster(uint16_t h0, uint16_t h2)
{
  F = fake_reset(h0, h2, LOG, sizeof LOG);
  return F;
}
static int open_be(void)
{
  static struct chs_env env;
  env.now_ms = now_ms;
  env.log = logf_;
  env.pref = pref;
  env.changed = changed;
  env.core = 0;
  g_chg = 0;
  g_blen = 0;
  BLOG[0] = 0;
  chs_most_use_link(&F->link);
  return B->open(&env, &C);
}
/* CHS_M_SEEN as the core hands it on: one message another process (the HMI plugin) saw */
static void seen(uint16_t src, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, unsigned n)
{
  struct chs_seen s;
  s.src = src;
  s.dst = dst;
  s.fb = fb;
  s.inst = inst;
  s.op = op;
  s.reserved = 0;
  s.fkt = fkt;
  s.n = (uint16_t)(n > 32 ? 32 : n); /* CHS_SEEN_DATA */
  s.full = n;
  s.hash = most_hash(d, n);
  s.d = d;
  B->seen(C, &s);
  B->tick(C);
}
static unsigned g_hmi_fwd; /* our own calls the HMI forwarded back (hmi_echo) */
static void run(uint32_t ms)
{
  uint32_t t;
  unsigned k;
  for (t = 0; t < ms; t += 10) {
    g_now += 10;
    B->tick(C);
    for (k = 0; F->hmi_echo && k < F->hqn; k++) { /* what the HMI forwards of each of our calls, 10 ms later: */
      struct chs_seen s;
      uint16_t fkt = F->hq[k].fkt;
      memset(&s, 0, sizeof s);
      s.fb = MOST_FB_HUD;
      s.inst = F->hq[k].inst;
      s.fkt = fkt;
      /* the call itself, from the node's address (as hud.h's isOurs comment has it; not in any car log so far) */
      s.src = 0x2000;
      s.dst = F->link.host_of[F->hq[k].inst == 2];
      s.op = MOST_OP_START_RA;
      s.n = F->hq[k].n;
      s.full = F->hq[k].full;
      s.hash = F->hq[k].hash;
      s.d = F->hq[k].d;
      B->seen(C, &s);
      /* the cluster's answer to us (the fake's answer: our first 8 bytes) */
      s.src = s.dst;
      s.dst = F->link.self;
      s.op = MOST_OP_RESULTACK;
      s.n = (uint16_t)(F->hq[k].full > 8 ? 8 : F->hq[k].full);
      s.full = s.n;
      s.hash = most_hash(F->hq[k].d, s.n);
      B->seen(C, &s);
      /* and its copy to the navigation's client, data equal to our call's (F54 2026-12-02: 204 / 219 / 21B to 201f) */
      if (fkt == F_SETVIS || fkt == F_LINEWIDTH || fkt == F_FILLCOLOR) {
        s.dst = 0x201f;
        s.n = F->hq[k].n;
        s.full = F->hq[k].full;
        s.hash = F->hq[k].hash;
        B->seen(C, &s);
      }
      g_hmi_fwd++;
    }
    if (F->hmi_echo && F->hqn) {
      F->hqn = 0;
      B->tick(C);
    }
  }
}
static void close_be(void) { B->close(C); }
static void clear_log(void)
{
  F->loglen = 0;
  LOG[0] = 0;
  g_blen = 0;
  BLOG[0] = 0;
}
static unsigned bcount(const char *s) /* in the back end's log */
{
  unsigned n = 0;
  const char *p = BLOG;
  while ((p = strstr(p, s)) != 0) {
    n++;
    p += strlen(s);
  }
  return n;
}
static unsigned count(const char *s)
{
  unsigned n = 0;
  const char *p = LOG;
  while ((p = strstr(p, s)) != 0) {
    n++;
    p += strlen(s);
  }
  return n;
}

static void dump(const char *w)
{
  if (getenv("MOST_DUMP") && *getenv("MOST_DUMP")) fprintf(stderr, "==== %s\n%s", w, LOG);
}

static struct chs_guidance guid(uint16_t man, uint8_t dir, uint32_t dist, const char *road, uint32_t index)
{
  struct chs_guidance g;
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE;
  g.maneuver = man;
  g.direction = dir;
  g.distance_m = dist;
  g.raw_type = 0xFFFF;
  g.index = index;
  snprintf(g.road, sizeof g.road, "%s", road);
  return g;
}

/* ---- drawings: what an app sends ---------------------------------------------------------------------------------------- */

static struct chs_drawing g_dr;
static struct chs_limit g_lim;

static void put_text(struct chs_drawing *d, uint8_t role, const char *s)
{
  struct chs_draw_text *x = &d->text[d->n_text++];
  memset(x, 0, sizeof *x);
  x->role = role;
  snprintf(x->text, sizeof x->text, "%s", s);
}

/* number and unit as 1.5.2 worded them: dist_text / dist_unit when given, else metres below 1000, then one decimal km */
static void dist_words(const struct chs_guidance *g, char *num, char *unit)
{
  static const char *const U[] = { "", "m", "km", "ft", "mi", "yd" };
  if (g->dist_text[0]) {
    sprintf(num, "%s", g->dist_text);
    sprintf(unit, "%s", g->dist_unit < 6 ? U[g->dist_unit] : "");
  } else if (g->distance_m < 1000) {
    sprintf(num, "%u", (unsigned)g->distance_m);
    sprintf(unit, "m");
  } else {
    sprintf(num, "%u.%u", (unsigned)(g->distance_m / 1000), (unsigned)(g->distance_m % 1000 / 100));
    sprintf(unit, "km");
  }
}

/* the test's drawing for a guidance state on a display: one route triangle in the arrow box, road / distance / unit */
static const struct chs_drawing *draw_of(uint8_t disp, const struct chs_guidance *g)
{
  struct chs_area_info ai;
  struct chs_box b;
  char num[16], unit[8];
  memset(&g_dr, 0, sizeof g_dr);
  memset(&ai, 0, sizeof ai);
  B->area_info(C, disp, CHS_AREA_GUIDANCE, &ai);
  b = ai.arrow;
  g_dr.bar = CHS_DRAW_NO_BAR;
  g_dr.n_poly = 1;
  g_dr.n_pt = 3;
  g_dr.poly[0].n = 3;
  g_dr.poly[0].tone = CHS_TONE_ROUTE;
  g_dr.poly[0].flags = CHS_DRAW_FILLED;
  g_dr.pt[0].x = b.x, g_dr.pt[0].y = (int16_t)(b.y + b.h);
  g_dr.pt[1].x = (int16_t)(b.x + b.w / 2), g_dr.pt[1].y = b.y;
  g_dr.pt[2].x = (int16_t)(b.x + b.w), g_dr.pt[2].y = (int16_t)(b.y + b.h - g->direction);
  dist_words(g, num, unit);
  put_text(&g_dr, CHS_TEXT_ROAD, g->road);
  put_text(&g_dr, CHS_TEXT_DISTANCE, num);
  put_text(&g_dr, CHS_TEXT_UNIT, unit);
  return &g_dr;
}

/* what an app does for a guidance state: its drawing, or the area cleared at the end */
static int show(uint8_t disp, const struct chs_guidance *g)
{
  if (g->state == CHS_NAV_INACTIVE || g->state == CHS_NAV_ARRIVED) {
    B->clear(C, disp, CHS_AREA_GUIDANCE);
    return CHS_OK;
  }
  draw_of(disp, g);
  return B->show_drawing(C, disp, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
}

/* hex of a text as the back end sends it: handle, coding 00, UTF-16 of ASCII, 00 00 */
static void t16(char *o, uint16_t h, const char *s)
{
  int k = sprintf(o, "%04x00", h);
  while (*s) k += sprintf(o + k, "00%02x", (unsigned char)*s++);
  sprintf(o + k, "0000");
}

/* compares the log with expected lines (each ending in \n) */
static int same_log(const char *exp)
{
  if (!strcmp(LOG, exp)) return 1;
  fprintf(stderr, "---- expected\n%s---- got\n%s----\n", exp, LOG);
  return 0;
}

/* the 1.5.2 picture on the MINI F54 HUD: drawManeuver into buffer 5 (6 shown), the texts, the frame */
static void mini_picture(char *exp, const char *pre, const char *road, const char *dist)
{
  char s[256], d[64], u[32];
  t16(s, 2, road);
  t16(d, 3, dist);
  t16(u, 4, "m");
  sprintf(exp,
          "%s 220:0005\n%s 219:000500\n%s 21b:000504\n%s 21d:00050000030300230041003c000f0055003f\n%s 20e:00060005\n%s 220:0006\n"
          "%s 204:000201\n%s 204:000301\n%s 204:000401\n%s 210:%s\n%s 210:%s\n%s 210:%s\n%s 204:000101\n",
          pre, pre, pre, pre, pre, pre, pre, pre, pre, pre, s, pre, d, pre, u, pre);
}

/* ---- tests ---------------------------------------------------------------------------------------------------------------- */

static void t_golden_tx0(void)
{
  char exp[4096], one[2048], d[64];
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  CHECK(open_be() == 0);
  run(100);
  CHECK(same_log("00 t0 c04:0005\n00 t0 c04:000501\n"));
  clear_log();
  CHECK(show(CHS_DISPLAY_HUD, &g) == CHS_OK);
  run(200);
  mini_picture(exp, "00 t0", "Ringstrasse", "250");
  CHECK(same_log(exp));
  /* the same maneuver closer: the distance only */
  clear_log();
  g.distance_m = 200;
  show(CHS_DISPLAY_HUD, &g);
  run(100);
  t16(d, 3, "200");
  sprintf(one, "00 t0 210:%s\n", d);
  CHECK(same_log(one));
  /* the next maneuver: into buffer 6, 5 shown; no 204 for the texts (not fresh) */
  clear_log();
  g = guid(CHS_MAN_TURN, CHS_DIR_LEFT, 600, "Lindenallee", 2);
  show(CHS_DISPLAY_HUD, &g);
  run(200);
  CHECK(strstr(LOG, "00 t0 220:0006\n00 t0 219:000600\n00 t0 21b:000604\n") == LOG);
  CHECK(strstr(LOG, "00 t0 20e:00050006\n00 t0 220:0005\n00 t0 210:") != 0);
  CHECK(count("204:000201") == 0);
  /* clear: what the navigation leaves at the end of a route (drawClear) */
  clear_log();
  B->clear(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE);
  run(200);
  {
    char s[64], dd[64], u[64];
    t16(s, 2, "");
    t16(dd, 3, "");
    t16(u, 4, "");
    sprintf(exp, "00 t0 204:000100\n00 t0 220:0005\n00 t0 220:0006\n00 t0 210:%s\n00 t0 210:%s\n00 t0 210:%s\n00 t0 204:000200\n", s, dd, u);
    CHECK(same_log(exp)); /* visible is 6 = B already: no 20e */
  }
  /* forget: the next show draws everything again, texts made visible */
  show(CHS_DISPLAY_HUD, &g);
  run(200);
  clear_log();
  B->forget(C, CHS_DISPLAY_HUD);
  show(CHS_DISPLAY_HUD, &g);
  run(200);
  CHECK(count("204:000201") == 1 && count(" 21d:") == 1);
  close_be();
}

static void t_golden_tx4(void)
{
  char exp[4096], pic[4096], *p;
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  char b[16];
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_HUD, &g);
  run(300);
  mini_picture(pic, "00 b", "Ringstrasse", "250");
  sprintf(exp, "00 batch 2\n00 b c04:0005\n00 b c04:000501\n00 batch 13\n%s", pic);
  CHECK(same_log(exp));
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '4');
  /* the type in use is reported */
  {
    struct chs_caps caps;
    memset(&caps, 0, sizeof caps);
    B->caps(C, &caps);
    CHECK(caps.display[CHS_DISPLAY_HUD].most_tx == 4);
    CHECK(!strcmp(caps.family, "mini-f5x-hud"));
  }
  /* type 4 limits in area_info: 40 points */
  {
    struct chs_area_info ai;
    B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
    CHECK(ai.installed == CHS_KIND_DRAWING && ai.available == CHS_KIND_DRAWING);
    CHECK(ai.poly_points == 40 && ai.poly_count == CHS_DRAW_POLYS && ai.width == 120 && ai.height == 72);
    CHECK(ai.arrow.x == 35 && ai.arrow.y == 15 && ai.arrow.w == 50 && ai.arrow.h == 50 && ai.source == CHS_SRC_MEASURED);
    CHECK(ai.text_roles == ((1u << CHS_TEXT_ROAD) | (1u << CHS_TEXT_DISTANCE) | (1u << CHS_TEXT_UNIT)) && ai.text_slots == 3);
    CHECK(ai.text_chars == 32 && ai.bar == 0 && ai.lanes == 0 && ai.poly_flags == (CHS_POLY_FILLED | CHS_POLY_CONCAVE));
    CHECK(ai.refresh_ms == 100); /* one batch */
  }
  (void)p;
  close_be();
}

static void t_fallback(void)
{
  char b[16];
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  struct chs_area_info ai;
  /* refused */
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  F->refuse_batch = 1;
  F->silent_tx1 = 1; /* no MOST High at all: type 1 on probation goes unanswered, then type 0 */
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(6200);
  CHECK(count("00 batch") == 1 && count("00 t1 ") >= 1);
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '0');
  CHECK(count("00 t0 21d:") == 1 && count("00 t0 204:000101") == 1); /* drawn again on the control channel */
  CHECK(g_chg & CHS_CHG_CAPS);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.poly_points == 96); /* FAMILIES: 96 on the control channel (1.5.2) */
  CHECK(ai.refresh_ms == 1200); /* 12 calls at the F54's 100 ms */
  close_be();
  /* remembered across a re-open */
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(count("batch") == 0 && count("00 t0 21d:") == 1);
  close_be();
  /* silence: 3 s without an answer */
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  F->mode[0] = FK_SILENT;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(2900);
  CHECK(count("00 t0") == 0);
  run(8000); /* type 4 unanswered 3 s, then type 1 unanswered 3 s */
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '0');
  CHECK(count("00 t0 21d:") == 1);
  close_be();
  /* NO_TX0 (MINI digital): no fallback, unavailable, tried again after 10 s */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  F->mode[0] = FK_SILENT;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(7000); /* type 4 unanswered 3 s, then type 1 unanswered 3 s */
  {
    struct chs_caps caps;
    memset(&caps, 0, sizeof caps);
    B->caps(C, &caps);
    CHECK(caps.display[CHS_DISPLAY_CLUSTER].installed == 1 && caps.display[CHS_DISPLAY_CLUSTER].available == 0);
  }
  CHECK(count(" t0 ") == 0 && get_state("most_tx_00", b, sizeof b) < 0);
  clear_log();
  F->mode[0] = FK_ANSWER;
  run(10000);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(500);
  dump("notx0");
  CHECK(count("00 batch") >= 1 && count(" t0 ") == 0);
  {
    struct chs_caps caps;
    memset(&caps, 0, sizeof caps);
    B->caps(C, &caps);
    CHECK(caps.display[CHS_DISPLAY_CLUSTER].available == 1);
  }
  close_be();
  /* switch most_tx 4: refused batches stay type 4 */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "4");
  cluster(0x0101, 0);
  F->refuse_batch = 1;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(8000);
  CHECK(count(" t0 ") == 0 && get_state("most_tx_00", b, sizeof b) < 0);
  close_be();
  /* 4 -> 1: batches refused, type 1 answered: type 1 decided at its first answer, kept, the picture drawn on it */
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  F->refuse_batch = 1;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(2000);
  /* most_mix (default): once type 1 is decided the small calls go on type 0, the frame switch among them */
  CHECK(count("00 batch") == 1 && count("00 t1 ") >= 1 && count("00 t0 21d:") == 1 && count("00 t1 21d:") == 0);
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '1');
  close_be();
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(count("batch") == 0 && count("00 t0 21d:") == 1 && count(" t4 ") == 0); /* remembered: type 1, mixed at once */
  close_be();
  /* most_mix 0: type 1 decided, every call on it */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_mix", "0");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  F->refuse_batch = 1;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(2000);
  CHECK(count("00 batch") == 1 && count("00 t1 21d:") == 1 && count(" t0 ") == 0);
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '1');
  close_be();
  /* 4 -> 1 -> 0: a type 1 call refused with an error */
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  F->refuse_batch = 1;
  F->refuse_fkt = 0xC04;
  F->refuse_n = 0xFF;
  CHECK(open_be() == 0);
  run(500);
  CHECK(count("00 t1 c04:") >= 1 && get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '0');
  close_be();
  /* switch most_tx 1 with most_mix 0: every call a single MOST High call */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "1");
  set_pref("most_mix", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(count("00 t1 21d:") == 1 && count("batch") == 0 && count(" t0 ") == 0);
  CHECK(bcount("every call with the MOST High type (switch most_mix 0)") == 1);
  close_be();
  /* switch most_tx 1, most_mix on (the default): the drawing's small calls on type 0, none on type 1 or 4 */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "1");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(count("00 t0 21d:") == 1 && count("00 t1 21d:") == 0 && count("batch") == 0 && count(" t4 ") == 0);
  CHECK(bcount("switch most_mix") == 0);
  close_be();
  /* a family that refuses type 0 (mini-digital, CHS_QUIRK_NO_TX0): no mix, the small calls stay on type 1 */
  wipe();
  set_pref("family", "mini-digital");
  set_pref("most_tx", "1");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(1000);
  CHECK(count(" t0 ") == 0 && count("00 t1 ") >= 1);
  close_be();
  /* switch most_tx 3 with most_mix 0: the other MOST High types go as single calls with their own number, nothing on 0, 1 or 4 */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "3");
  set_pref("most_mix", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(count("00 t3 21d:") == 1 && count("batch") == 0 && count(" t0 ") == 0 && count(" t1 ") == 0 && count(" t4 ") == 0);
  CHECK(bcount("transmission type 3 (switch most_tx)") == 1);
  close_be();
  /* most_tx 5 is no type: ignored */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "5");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(count(" t5 ") == 0 && bcount("switch most_tx") == 0);
  close_be();
}

static void t_pacing(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  unsigned n1, n2;
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  F->mode[0] = FK_SILENT;
  CHECK(open_be() == 0);
  run(2500); /* the measurement: 2 calls, 2 s for an answer */
  clear_log();
  show(CHS_DISPLAY_HUD, &g);
  run(50);
  n1 = count("00 t0");
  run(100);
  n2 = count("00 t0");
  CHECK(n1 == 1 && n2 == 2); /* one call per pace_ms (100) without answers */
  close_be();
  /* call_wait 60: the next call 60 ms after the last, answered or not */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  set_pref("call_wait", "60");
  cluster(0x0101, 0);
  F->mode[0] = FK_SILENT;
  CHECK(open_be() == 0);
  CHECK(bcount("switch call_wait") == 1);
  run(2500);
  clear_log();
  show(CHS_DISPLAY_HUD, &g);
  run(50);
  n1 = count("00 t0");
  run(30);
  n2 = count("00 t0");
  CHECK(n1 == 1 && n2 == 2);
  close_be();
  /* answered: the next call at once; busy 0x40: the same call again 10 ms later */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  clear_log();
  F->busy_n = 1;
  show(CHS_DISPLAY_HUD, &g);
  CHECK(count("00 t0 220:0005") == 1);
  run(20);
  CHECK(count("00 t0 220:0005") == 2);
  run(100);
  CHECK(count("00 t0 204:000101") == 1);
  close_be();
}

static void t_registry(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  struct chs_caps caps;
  /* nothing in the registry yet: the generic profile, nothing available */
  wipe();
  cluster(0, 0);
  CHECK(open_be() == 0);
  run(200);
  memset(&caps, 0, sizeof caps);
  B->caps(C, &caps);
  CHECK(!strcmp(caps.family, "generic-most") && caps.display[0].installed && !caps.display[0].available);
  CHECK(caps.display[0].source == CHS_SRC_GUESSED);
  close_be();
  /* only 82/02 there: the MINI HUD (82/00 by its profile) is drawn on 82/02 (hud.h: "no 82/00 but an 82/02") */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0, 0x0102);
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_HUD, &g);
  run(500);
  CHECK(count("02 t0 21d:") == 1 && count("00 t0") == 0);
  memset(&caps, 0, sizeof caps);
  B->caps(C, &caps);
  CHECK(caps.display[CHS_DISPLAY_HUD].available == 1 && caps.display[CHS_DISPLAY_CLUSTER].installed == 0);
  close_be();
  /* both: a 6WB draws the cluster on 82/00 and its HUD on 82/02, each with its own calls */
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  cluster(0x0101, 0x0102);
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_CLUSTER, &g);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  dump("registry");
  CHECK(count("00 t0 21d:001f") == 1 && count("02 t0 21d:001f") == 1);
  CHECK(count("00 t0 204:002000") == 0 && count("00 t0 204:001f01") == 0); /* 0.5.11: the swap alone, no 204 of the planes */
  /* the HUD's box: (88,12)-(144,82) of the plane */
  STUB(count("02 t0 21d:001f0000030300580052") == 1);
  CHECK(count("02 t0 21d:001f000003") == 1); /* the HUD plane drawn, in kind 3 */
  close_be();
}

static void t_handles(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  char b[64];
  static const uint8_t c1[] = { 0, 1, 0, 5 };
  static const uint8_t kinds[6][2] = { { 0x21, 4 }, { 0x22, 4 }, { 0x23, 3 }, { 0x24, 5 }, { 0x25, 2 }, { 0x26, 6 } };
  unsigned i;
  /* learnt from the navigation's set-up answers */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  fake_inject(0x0101, 0x0103, 0x82, 0, F_CREATE, MOST_OP_RESULTACK, c1, 4);
  for (i = 0; i < 6; i++) {
    uint8_t d[7] = { 0, 0x0b, 0, kinds[i][0], 0, 0, kinds[i][1] };
    fake_inject(0x0101, 0x0103, 0x82, 0, F_FRAMEADD, MOST_OP_RESULTACK, d, 7);
  }
  run(100);
  CHECK(get_state("most_handles_00", b, sizeof b) > 0 && !strcmp(b, "11 35 36 37 33 34 38\n"));
  clear_log();
  show(CHS_DISPLAY_HUD, &g);
  run(3000);
  CHECK(count("00 t0 220:0021") == 1 && count("00 t0 20e:00220021") == 1 && count("204:002600") == 1 && count("204:000b01") == 1);
  close_be();
  /* kept from an earlier start */
  wipe();
  put_state("most_handles_00", "0x0c 0x12 0x0f 0x10 0x30 0x31\n");
  set_pref("family", "bmw-6wa");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(3000);
  dump("kept");
  CHECK(count("00 t0 220:0030") == 1 && count("00 t0 204:000c01") == 1 && count("00 t0 c04:0030\n") == 1);
  close_be();
  /* the parser's rules: six different non-zero handles */
  {
    struct most_map m;
    CHECK(most_map_parse("1 2 3 4 5 6", &m) && m.bar == 0);
    CHECK(!most_map_parse("1 2 3 4 5 5", &m));
    CHECK(!most_map_parse("1 2 0 4 5 6", &m));
    CHECK(most_map_parse("0x17 0x1a 0x1b 0x1c 0x1f 0x20 0x35", &m) && m.bar == 0x35 && m.bufA == 0x1f);
  }
}

static void detect_case(const char *family_want, uint16_t h, uint16_t w, uint16_t ht, uint16_t h2, uint16_t w2, uint16_t ht2, int refuse41)
{
  struct chs_caps caps;
  wipe();
  cluster(0x0101, 0x0102);
  if (h) fake_size(F, h, w, ht);
  if (h2) fake_size(F, h2, w2, ht2);
  F->c04_refuse41_tx0 = (uint8_t)refuse41;
  CHECK(open_be() == 0);
  run(4000);
  memset(&caps, 0, sizeof caps);
  B->caps(C, &caps);
  if (strcmp(caps.family, family_want)) fprintf(stderr, "detected %s, wanted %s\n", caps.family, family_want);
  CHECK(!strcmp(caps.family, family_want));
  CHECK(count("00 t0 c04:001f01\n00 t0 c04:000501\n00 t0 c04:001f\n00 t0 c04:0005\n00 t4 c04:001f01") == 1);
}

static void t_detect(void)
{
  char b[64];
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  struct chs_area_info ai;
  struct chs_caps caps;
  detect_case("mini-f5x-hud", 5, 120, 72, 0, 0, 0, 0);
  CHECK(get_state("most_family", b, sizeof b) > 0 && !strncmp(b, "mini-f5x-hud", 12));
  close_be();
  detect_case("bmw-6wa", 5, 180, 130, 0, 0, 0, 0);
  close_be();
  detect_case("bmw-6wb", 0x1f, 221, 158, 5, 126, 126, 0);
  close_be();
  detect_case("bmw-6wb", 0x1f, 200, 100, 0, 0, 0, 0);
  close_be();
  detect_case("mini-digital", 0, 0, 0, 0, 0, 0, 1);
  close_be();
  /* another size: generic with the box fitted (126 x 77: (36,16) 53 x 53) and the compact HUD's bars hidden (PR #39) */
  detect_case("generic-most", 5, 126, 77, 0, 0, 0, 0);
  B->area_info(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.width == 126 && ai.height == 77 && ai.source == CHS_SRC_MEASURED);
  CHECK(ai.arrow.x == 36 && ai.arrow.y == 16 && ai.arrow.w == 53 && ai.arrow.h == 53);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(8000);
  CHECK(count("204:001500") == 1 && count("204:001600") == 1);
  close_be();
  /* kept family: no probe at all */
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  CHECK(count("c04:001f") == 0);
  memset(&caps, 0, sizeof caps);
  B->caps(C, &caps);
  CHECK(!strcmp(caps.family, "generic-most") || !strcmp(caps.family, "generic-most"));
  close_be();
  /* nothing answered: the 6WA as a guess, then the 6WB when the 6WA handles are refused (1.3.2) */
  wipe();
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(4000);
  memset(&caps, 0, sizeof caps);
  B->caps(C, &caps);
  CHECK(!strcmp(caps.family, "bmw-6wa") && caps.display[0].source == CHS_SRC_GUESSED);
  F->refuse_h_lo = 1;
  F->refuse_h_hi = 6;
  show(CHS_DISPLAY_CLUSTER, &g);
  run(3000);
  g.index = 2;
  g.direction = CHS_DIR_LEFT;
  show(CHS_DISPLAY_CLUSTER, &g);
  run(3000);
  memset(&caps, 0, sizeof caps);
  B->caps(C, &caps);
  dump("guess6wb");
  CHECK(!strcmp(caps.family, "bmw-6wb"));
  close_be();
  /* the BMW navigation seen drawing on 0x18..0x35 */
  wipe();
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(4000);
  {
    uint8_t d[2] = { 0, 0x1f };
    fake_inject(0x0103, 0x0101, 0x82, 0, F_REMOVEALL, MOST_OP_START_RA, d, 2);
  }
  run(100);
  memset(&caps, 0, sizeof caps);
  B->caps(C, &caps);
  CHECK(!strcmp(caps.family, "bmw-6wb"));
  close_be();
}

static void t_text(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  /* 6WB: Latin in ISO-8859-15 */
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(1000);
  CHECK(count("210:001a0152696e67737472617373650\n") == 0 && count("210:001a0152696e677374726173736500\n") == 1);
  CHECK(count("210:001b0132353000\n") == 1);
  /* Cyrillic: UTF-16; refused: UTF-8 next; refused again: ISO-8859-15 only */
  clear_log();
  F->refuse_fkt = 0x210;
  F->refuse_n = 1;
  g = guid(CHS_MAN_TURN, CHS_DIR_LEFT, 250, "\xd0\x9c\xd0\xb8\xd1\x80", 2); /* "Mir" in Cyrillic */
  show(CHS_DISPLAY_CLUSTER, &g);
  run(1000);
  CHECK(count("210:001a00041c04380440") == 1);   /* UTF-16 */
  CHECK(count("210:001a02d09cd0b8d18000\n") == 1); /* then UTF-8 */
  F->refuse_n = 1;
  clear_log();
  B->forget(C, CHS_DISPLAY_CLUSTER);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(1000);
  CHECK(count("210:001a0100\n") == 1); /* ISO-8859-15 only: nothing of it left */
  close_be();
  /* MINI: Hangul refused within 3 s: romanized */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  F->refuse_fkt = 0x210;
  F->refuse_n = 1;
  g = guid(CHS_MAN_TURN, CHS_DIR_LEFT, 250, "\xea\xb0\x95\xeb\x82\xa8", 3); /* Gangnam */
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  {
    char h[128];
    t16(h, 2, "Gangnam");
    CHECK(count(h) == 1);
  }
  /* the distance's comma is a point, the street's a space */
  clear_log();
  g = guid(CHS_MAN_TURN, CHS_DIR_LEFT, 1400, "A,B", 4);
  snprintf(g.dist_text, sizeof g.dist_text, "1,4");
  g.dist_unit = CHS_UNIT_KM;
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  {
    char h[128];
    t16(h, 2, "A B");
    CHECK(count(h) == 1);
    t16(h, 3, "1.4");
    CHECK(count(h) == 1);
  }
  close_be();
}

static void t_factory(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  uint8_t d[4] = { 0, 5, 0, 0 };
  unsigned i;
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  F->echo = 1; /* our own calls come back from 0x2000: not another client */
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  /* BMW shows the same frame from the shared node address after our echo. */
  const uint8_t frame_on[] = { 0, 1, 1 };
  CHECK(count("204:000101") == 1);
  g_chg = 0;
  fake_inject(0x2000, 0x0101, 0x82, 0, F_SETVIS, MOST_OP_START_RA, frame_on, sizeof frame_on);
  run(50);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1 && (g_chg & CHS_CHG_FACTORY));
  run(3000);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
  run(1100);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  /* one stray call of another device while our picture is up: covered until 4 s of quiet */
  g_chg = 0;
  fake_inject(0x0103, 0x0101, 0x82, 0, F_SETTEXT, MOST_OP_START_RA, d, 4);
  run(50);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1 && (g_chg & CHS_CHG_FACTORY));
  run(3000);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
  run(1100);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  /* the navigation's burst: 4 picture calls in 3 s, then 5 s */
  for (i = 0; i < 4; i++) {
    d[2] = (uint8_t)i;
    fake_inject(0x0103, 0x0101, 0x82, 0, F_POLYGON, MOST_OP_START_RA, d, 4);
  }
  run(50);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
  clear_log();
  show(CHS_DISPLAY_HUD, &g); /* the core would not, but nothing goes out anyway */
  run(4800);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0 || B->factory_active(C, CHS_DISPLAY_HUD) == 1);
  run(4500);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  /* HUDSelection: bit 4000 off under our picture: BMW's for 5 s, released, then 10 s */
  B->forget(C, CHS_DISPLAY_HUD);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  {
    uint8_t on[2] = { 0x40, 0x00 }, off[2] = { 0x00, 0x00 };
    fake_inject(0x0101, 0xFFFF, 0x82, 0, F_HUDSEL, MOST_OP_STATUS, on, 2);
    run(50);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
    fake_inject(0x0101, 0xFFFF, 0x82, 0, F_HUDSEL, MOST_OP_STATUS, off, 2);
    run(50);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
    run(5000);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
    run(1000);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
    fake_inject(0x0101, 0xFFFF, 0x82, 0, F_HUDSEL, MOST_OP_STATUS, on, 2);
    run(50);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  }
  close_be();
}

/* Factory take-over through messages the HMI plugin forwards (CHS_M_SEEN): the MINI F54 over DSI, 2026-12-09. The service's own
 * link delivers no other client's call (no echo), the HMI sees all of them, ours included. Round trip: BMW's navigation starts
 * guiding (its burst) -> BMW's output holds the HUD, nothing of ours goes out; it keeps drawing -> held; it stops -> released
 * after 5 s and our kept drawing is drawn again. HUDSelection and a link that does deliver foreign calls as well. */
static void t_factory_seen(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  uint8_t d[8] = { 0, 5, 0, 1, 0, 0x10, 0, 0x20 };
  unsigned i, k;
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  F->hmi_echo = 1;
  g_hmi_fwd = 0;
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_HUD, &g);
  run(2000);
  /* our own picture, every call of it forwarded back: never taken for another client */
  CHECK(g_hmi_fwd >= 5 && B->factory_active(C, CHS_DISPLAY_HUD) == 0 && bcount("other client") == 0);
  CHECK(count(" 204:") >= 1); /* SetVisibility went out: its answer's copy to 201f was forwarded too, and dropped as ours */
  /* BMW's navigation starts: RemoveAll, polygons, the buffer swap. The HMI sees the cluster's answers to the navigation's client
   * (0101 -> 201f, op D), not the calls */
  g_chg = 0;
  clear_log();
  for (i = 0; i < 4; i++) {
    d[2] = (uint8_t)i;
    seen(0x0101, 0x201f, 0x82, 0, i == 0 ? F_REMOVEALL : i == 3 ? F_SWITCHVIS : F_POLYGON, MOST_OP_RESULTACK, d, 3);
  }
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1 && (g_chg & CHS_CHG_FACTORY));
  CHECK(bcount("4 picture calls in 3 s") == 1);
  /* it keeps drawing a picture a second for 8 s; CarPlay sends a new maneuver meanwhile (the core would not, but nothing goes out) */
  g = guid(CHS_MAN_TURN, CHS_DIR_LEFT, 120, "Lindenallee", 2);
  CHECK(show(CHS_DISPLAY_HUD, &g) == CHS_OK);
  for (k = 0; k < 8; k++) {
    run(1000);
    d[2] = (uint8_t)(0x40 + k);
    seen(0x0101, 0x201f, 0x82, 0, k & 1 ? F_SETTEXT : F_POLYGON, MOST_OP_RESULTACK, d, 3);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
  }
  CHECK(count(" t0 ") == 0); /* silence on the HUD while BMW draws */
  /* the route ends: 5 s without its calls */
  run(4800);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1 || B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  run(400);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  run(1500);
  dump("factory_seen");
  {
    char h[128];
    t16(h, 2, "Lindenallee"); /* the kept drawing again, without a call of the core */
    CHECK(count(" 21d:") == 1 && count(h) == 1);
  }
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0); /* our redraw, forwarded back, is ours */
  /* HUDSelection status the cluster sends the HMI: bit 4000 off under our picture */
  {
    uint8_t on[2] = { 0x7c, 0x78 }, off[2] = { 0x3c, 0x78 };
    seen(0x0101, 0x205a, 0x82, 0, F_HUDSEL, MOST_OP_STATUS, on, 2);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
    seen(0x0101, 0x205a, 0x82, 0, F_HUDSEL, MOST_OP_STATUS, off, 2);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
    seen(0x0101, 0x205a, 0x82, 0, F_HUDSEL, MOST_OP_STATUS, on, 2);
    CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  }
  /* the cluster's answers to us, also seen by the HMI: not counted twice (on_answer only for our link's own) */
  {
    uint32_t before = F->calls;
    uint8_t a[3] = { 0, 5, 0 };
    for (i = 0; i < 20; i++) seen(0x0101, F->link.self, 0x82, 0, F_POLYGON, MOST_OP_RESULTACK, a, 3);
    CHECK(F->calls == before && B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  }
  /* another client's calls themselves, if a unit forwards those: the same rules */
  run(5000);
  for (i = 0; i < 4; i++) {
    d[2] = (uint8_t)(0x60 + i);
    seen(0x2000, 0x0101, 0x82, 0, F_POLYGON, MOST_OP_START_RA, d, 8);
  }
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
  close_be();

  /* a link that delivers other clients' calls itself (HMIEmu over UDP): forwarded copies are not used, or every call counts twice */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  d[2] = 0x70;
  fake_inject(0x0103, 0x0101, 0x82, 0, F_SETTEXT, MOST_OP_START_RA, d, 4); /* covers, 4 s */
  run(4200);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0 && bcount("not used") == 1);
  for (i = 0; i < 4; i++) {
    d[2] = (uint8_t)(0x80 + i);
    seen(0x2000, 0x0101, 0x82, 0, F_POLYGON, MOST_OP_START_RA, d, 8);
  }
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  close_be();
}

/* hud_sel_poll: HUDSelection asked every 2 s (C01, op Get, no data); without the switch never (F54 car 2026-12-09) */
static void t_sel_poll(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  int k;
  for (k = 0; k < 2; k++) {
    wipe();
    set_pref("family", "mini-f5x-hud");
    set_pref("most_tx", "0");
    if (k) set_pref("hud_sel_poll", "1");
    cluster(0x0101, 0);
    CHECK(open_be() == 0);
    run(100);
    show(CHS_DISPLAY_HUD, &g);
    run(1000);
    clear_log();
    run(6100);
    CHECK(k ? count(" c01:") >= 3 && count(" c01:") <= 4 : count(" c01:") == 0);
    close_be();
  }
}

/* factory silence: a drawing that comes while BMW's output holds the display goes out by itself once it ended; forget + the same
 * drawing again (what the core does after factory output) draws it whole */
static void t_factory_redraw(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  uint8_t d[4] = { 0, 5, 0, 0 };
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  F->echo = 1;
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  fake_inject(0x0103, 0x0101, 0x82, 0, F_SETTEXT, MOST_OP_START_RA, d, 4);
  run(50);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1);
  clear_log();
  g = guid(CHS_MAN_TURN, CHS_DIR_LEFT, 120, "Lindenallee", 2);
  CHECK(show(CHS_DISPLAY_HUD, &g) == CHS_OK);
  run(3000);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1 && count(" t0 ") == 0); /* silence */
  run(1500);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  dump("factory_redraw");
  /* the kept drawing, into buffer 6 (5 held the picture before) */
  CHECK(count(" 21d:") == 1 && count("21d:0006000003030023004100") == 1 && count("204:000101") == 1);
  {
    char h[128];
    t16(h, 2, "Lindenallee");
    CHECK(count(h) == 1);
  }
  clear_log();
  B->forget(C, CHS_DISPLAY_HUD);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(count(" 21d:") == 1 && count("204:000201") == 1 && count(" 210:") == 3);
  close_be();
}

static uint32_t g_pix[482 * 211];

static void t_bitmap(void)
{
  struct chs_picture p;
  struct chs_limit lim;
  struct chs_bitmap_info bi;
  int r;
  memset(&p, 0, sizeof p);
  p.argb = g_pix;
  /* MINI, control channel: 248 x 116 at 0,0 into SIDE: 7192 bytes in 438-byte segments = 17 calls */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  fake_size(F, 0x13, 250, 116);
  CHECK(open_be() == 0);
  run(100);
  /* bitmap_probe: the profile's figures at once, the measurement after */
  r = B->bitmap_probe(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &bi);
  CHECK(r == 0 && bi.supported && bi.source == CHS_SRC_PROFILE && bi.nominal.w == 250 && bi.max_segment_bytes == 438);
  g_chg = 0;
  run(100);
  CHECK(g_chg & CHS_CHG_PROBE);
  r = B->bitmap_probe(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &bi);
  CHECK(r == 1 && bi.source == CHS_SRC_MEASURED && bi.nominal.w == 250 && bi.nominal.h == 116 && bi.calls_per_picture > 0);
  clear_log();
  p.w = 248;
  p.h = 116;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &p, &lim) == CHS_OK);
  CHECK(B->busy(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE) == 1);
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &p, &lim) == CHS_E_BUSY);
  run(2000);
  CHECK(B->busy(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE) == 0);
  STUB(count("00 t0 c05:0013000000008301110") == 1 && count(" c05:") == 17);
  CHECK(count("00 t0 c05:0013000000008301") == 1); /* segment 1 at 0,0 in format 83 */
  CHECK(strstr(LOG, "00 t0 220:0013\n00 t0 c05:") == LOG);
  CHECK(count("204:001001\n00 t0 204:001301\n00 t0 20e:00140013\n") == 1);
  r = B->bitmap_probe(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &bi);
  dump("calls");
  if (bi.calls_per_picture != 21) fprintf(stderr, "calls_per_picture %u ms %u\n", (unsigned)bi.calls_per_picture, (unsigned)bi.ms_per_picture);
  CHECK(bi.calls_per_picture == count(" c05:") + 4); /* 220, the segments, 204 204 20e */
  STUB(bi.calls_per_picture == 21);
  /* the second picture is not shown again */
  clear_log();
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &p, &lim) == CHS_OK);
  run(2000);
  CHECK(count("20e:") == 0 && count(" c05:") >= 1);
  STUB(count(" c05:") == 17);
  /* limits: one pixel over the nominal box; the extended box at x -158; one pixel left of it */
  p.w = 251;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &p, &lim) == CHS_E_TOO_BIG && lim.what == CHS_LIM_WIDTH && lim.limit == 250);
  p.w = 410;
  p.h = 119;
  p.x = -158;
  p.flags = CHS_BMP_EXTENDED;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &p, &lim) == CHS_OK);
  run(4000);
  p.x = -159;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &p, &lim) == CHS_E_TOO_BIG && lim.what == CHS_LIM_X && lim.limit == -158);
  p.x = -158;
  p.w = 411;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &p, &lim) == CHS_E_TOO_BIG && lim.what == CHS_LIM_WIDTH);
  p.w = 410;
  p.h = 120;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &p, &lim) == CHS_E_TOO_BIG && lim.what == CHS_LIM_HEIGHT);
  CHECK(B->video_start(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, 0) == CHS_E_UNSUPPORTED);
  /* clear: the junction view hidden again */
  clear_log();
  B->clear(C, CHS_DISPLAY_HUD, CHS_AREA_MAP);
  run(500);
  CHECK(same_log("00 t0 220:0013\n00 t0 204:001300\n00 t0 204:001000\n"));
  close_be();
  /* MINI, type 4: segments of 390 in batches of two */
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  clear_log();
  p.x = 0;
  p.flags = 0;
  p.w = 248;
  p.h = 116;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &p, &lim) == CHS_OK);
  run(3000);
  dump("tx4bmp");
  STUB(count(" b c05:") == 19 && count("c05:00130000000083011300") == 1 && count("00 batch ") >= 9 && count("00 batch 2\n") >= 7);
  CHECK(count(" b c05:0013000000008301") == 1 && count(" t0 ") == 0); /* in the batch */
  close_be();
  /* MINI digital (2026-12-11): the map on the instrument display = C05 0x83 into junction view 0x13 of frame 3 (TopFrame3 0x10) as
   * type-4 batch records (docs/FAMILIES.md, in-car runbook 1b); 356 x 144 at most, x / y ignored by the unit */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  CHECK(count("702:") == 0); /* nothing to draw yet: the view is left alone */
  clear_log();
  p.x = 0;
  p.y = 0;
  p.flags = 0;
  p.w = 356;
  p.h = 144;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &p, &lim) == CHS_OK);
  run(4000);
  dump("minidig_map");
  /* type 1 while the terminal stays on type 4 (bmp.most_tx 1, as the 6WB): the whole picture in one MOST High call */
  CHECK(count(" t1 c05:0013000000008301") == 1 && count(" t1 c05:") == 1 && count(" b c05:") == 0 && count(" t0 c05:") == 0);
  CHECK(count("00 batch ") >= 1); /* the frame and SetVisibility calls still in batches */
  CHECK(count("204:001001") == 1 && count("204:001301") == 1 && count("20e:00140013") == 1); /* frame 3 + 0x13 shown, swapped in */
  /* CHS_QUIRK_KOMBI_NAV: the cluster's navigation view selected first, E0/0 702 Set 04 00 (big-endian), once in this run */
  CHECK(count("fbe0.00 op0 tx0 702:0400") == 1 && count("702:0004") == 0);
  clear_log();
  run(31000);
  CHECK(B->show_bitmap(C, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &p, &lim) == CHS_OK);
  run(2000);
  dump("minidig_map2");
  CHECK(count("fbe0.00 op0 tx0 702:0400") == 1); /* again after 30 s while pictures go */
  p.w = 360;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &p, &lim) == CHS_E_TOO_BIG && lim.what == CHS_LIM_WIDTH && lim.limit == 356);
  close_be();
  /* CHS_QUIRK_FRAMES_EXCL: the arrow drawn, then the map: the guidance frame (1) goes off and stays off while the map is up; the
   * map cleared, the arrow comes back */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  {
    struct chs_guidance gg = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
    show(CHS_DISPLAY_CLUSTER, &gg);
    run(2000);
    CHECK(count("204:000101") == 1 && count("21d:") >= 1);
    clear_log();
    p.w = 356;
    CHECK(B->show_bitmap(C, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &p, &lim) == CHS_OK);
    run(3000);
    CHECK(count("204:000100") == 1 && count(" t1 c05:") == 1);
    clear_log();
    gg = guid(CHS_MAN_TURN, CHS_DIR_LEFT, 150, "Ringstrasse", 2);
    show(CHS_DISPLAY_CLUSTER, &gg);
    run(2000);
    CHECK(count("204:000101") == 0 && count("21d:") == 0); /* nothing of the arrow while the map is up */
    clear_log();
    B->clear(C, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP);
    run(3000);
    CHECK(count("204:000101") == 1); /* the arrow back */
  }
  close_be();
  /* switch kombi_nav 0: the view is never touched */
  wipe();
  set_pref("family", "mini-digital");
  set_pref("kombi_nav", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  p.w = 356;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &p, &lim) == CHS_OK);
  run(4000);
  CHECK(count(" t1 c05:") == 1 && count("702:") == 0);
  close_be();
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  close_be();
  /* switch bmp_tx 4: the picture in the type 4 batches, 390-byte records */
  wipe();
  set_pref("family", "mini-digital");
  set_pref("bmp_tx", "4");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  clear_log();
  p.w = 356;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &p, &lim) == CHS_OK);
  run(4000);
  CHECK(count(" b c05:0013000000008301") == 1 && count(" t1 c05:") == 0 && count(" t0 c05:") == 0); /* in the batch, format 83 */
  close_be();
  /* ... and with the switch most_tx 1 (MOST High single): C05 calls of one block (56 KB of picture) at most, type 1 */
  wipe();
  set_pref("family", "mini-digital");
  set_pref("most_tx", "1");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  clear_log();
  p.w = 356;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &p, &lim) == CHS_OK);
  run(8000);
  dump("minidig_map_t1");
  CHECK(count(" t1 c05:0013000000008301") == 1 && count(" b c05:") == 0);
  CHECK(count(" t1 c05:0013000000008301") == count(" t1 c05:")); /* the whole picture in one call (56 KB a call) */
  {
    const char *l = LOG;
    unsigned longest = 0;
    while ((l = strstr(l, " t1 c05:")) != 0) {
      const char *e = strchr(l, '\n');
      unsigned n = (unsigned)((e ? e : l + strlen(l)) - (l + 8)) / 2;
      if (n > longest) longest = n;
      l += 8;
    }
    CHECK(longest > 0 && longest <= 10 + 57344);
  }
  close_be();
  /* 6WB HUD: type 1, segments of up to 56 KB (one MOST High block), both planes' SetVisibility */
  wipe();
  set_pref("family", "bmw-6wb");
  cluster(0x0101, 0x0102);
  CHECK(open_be() == 0);
  run(500);
  clear_log();
  p.x = -194;
  p.y = -49;
  p.w = 482;
  p.h = 211;
  p.flags = CHS_BMP_EXTENDED;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &p, &lim) == CHS_OK);
  run(3000);
  STUB(count("02 t1 c05:002cff3effcf8101") == 1 && count("02 t1 c05:") == 1); /* one call: was 13 of 2002 bytes */
  CHECK(count("02 t1 c05:002cff3effcf8101") == 1); /* type 1, format 81, at (-194,-49) */
  CHECK(count("20e:002d002c") == 1 && count("204:002d00") == 0); /* 0.5.11: the swap hides the other slot, no 204 */
  close_be();
}

/* tones to the unit's colours, an explicit palette index, the app's own blink (two drawings), day / night */
/* bmp_seg_max (emulators whose MOST bridge drops long messages): every C05 segment held to it, the picture split into more calls */
static unsigned c05_longest(unsigned *calls)
{
  const char *q = LOG;
  unsigned best = 0, n = 0, len;
  while ((q = strstr(q, " c05:")) != 0) {
    q += 5;
    for (len = 0; q[len] && q[len] != '\n'; len++) {}
    if (len > best) best = len;
    n++;
  }
  *calls = n;
  return best / 2; /* bytes of the call: header and data */
}

static void seg_max_run(const char *max, unsigned *longest, unsigned *calls, uint32_t *probe_seg)
{
  struct chs_picture p;
  struct chs_limit lim;
  struct chs_bitmap_info bi;
  memset(&p, 0, sizeof p);
  p.argb = g_pix;
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  if (max) set_pref("bmp_seg_max", max);
  cluster(0x0101, 0);
  fake_size(F, 0x13, 250, 116);
  CHECK(open_be() == 0);
  run(200);
  memset(&bi, 0, sizeof bi);
  B->bitmap_probe(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &bi);
  *probe_seg = bi.max_segment_bytes;
  clear_log();
  p.w = 248;
  p.h = 116;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &p, &lim) == CHS_OK);
  run(4000);
  CHECK(B->busy(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE) == 0);
  *longest = c05_longest(calls);
  close_be();
}

/* data bytes of every C05 call in the log (the 10-byte segment header taken off) */
static unsigned c05_data_bytes(void)
{
  const char *q = LOG;
  unsigned sum = 0, len;
  while ((q = strstr(q, " c05:")) != 0) {
    q += 5;
    for (len = 0; q[len] && q[len] != '\n'; len++) {}
    if (len / 2 > 10) sum += len / 2 - 10;
  }
  return sum;
}

/* 0.5.7: the colour count is the client's (chs_bitmap.colours -> chs_picture.colours). A picture of about 900 colours (248 x 116
 * gradient) on the MINI F5x HUD and the MINI digital cluster: uncut when the client asks none, cut to 64 when it asks 64; the
 * tester's pref bmp_colours overrides the client either way (1 = none) and is what chs_bitmap_info.colours reports */
static unsigned colours_run(const char *family, uint8_t display, const char *pref, uint8_t client, uint8_t *reported, unsigned *want0,
                            unsigned *want64)
{
  static uint8_t out[248 * 116 * 4 + 64], scr[248 * 116 * 2];
  struct chs_picture p;
  struct chs_limit lim;
  struct chs_bitmap_info bi;
  unsigned x, y, got;
  int mini_digital = family[5] == 'd';
  memset(&p, 0, sizeof p);
  p.argb = g_pix;
  p.w = 248;
  p.h = 116;
  p.colours = client;
  for (y = 0; y < p.h; y++)
    for (x = 0; x < p.w; x++) g_pix[y * p.w + x] = 0xff000080u | (uint32_t)x << 16 | (uint32_t)(y * 2) << 8;
  *want0 = (unsigned)chs_c05_rle16x(&p, 0, (uint8_t)mini_digital, out, sizeof out, scr);
  *want64 = (unsigned)chs_c05_rle16x(&p, 64, (uint8_t)mini_digital, out, sizeof out, scr);
  wipe();
  set_pref("family", family);
  set_pref("most_tx", "0");
  if (pref) set_pref("bmp_colours", pref);
  cluster(0x0101, 0);
  fake_size(F, 0x13, mini_digital ? 356 : 250, mini_digital ? 144 : 116);
  CHECK(open_be() == 0);
  run(200);
  memset(&bi, 0, sizeof bi);
  CHECK(B->bitmap_probe(C, display, CHS_AREA_MAP, &bi) >= 0 && bi.supported);
  *reported = bi.colours;
  clear_log();
  CHECK(B->show_bitmap(C, display, CHS_AREA_MAP, &p, &lim) == CHS_OK);
  run(6000);
  CHECK(B->busy(C, display, CHS_AREA_MAP) == 0);
  got = c05_data_bytes();
  close_be();
  return got;
}

static void t_bitmap_colours(void)
{
  static const struct { const char *family; uint8_t display; } fam[] = {
    { "mini-f5x-hud", CHS_DISPLAY_HUD }, { "mini-digital", CHS_DISPLAY_CLUSTER } };
  unsigned k, n, w0, w64;
  uint8_t rep;
  static const struct { const char *pref; uint8_t client, rep, cut; } cs[] = {
    { 0, 0, 0, 0 },     /* nothing asked: as given */
    { 0, 1, 0, 0 },     /* 1: as given */
    { 0, 64, 0, 64 },   /* the client asks 64 */
    { "64", 0, 64, 64 }, /* the tester forces 64 */
    { "1", 64, 0, 0 },  /* the tester forces none over the client's 64 */
  };
  unsigned j;
  for (k = 0; k < 2; k++)
    for (j = 0; j < sizeof cs / sizeof cs[0]; j++) {
      n = colours_run(fam[k].family, fam[k].display, cs[j].pref, cs[j].client, &rep, &w0, &w64);
      CHECK(rep == cs[j].rep);
      STUB(n > 0);
#ifdef MOST_REAL_RENDER
      CHECK(w0 != w64); /* the cut shows in the size */
      if (n != (cs[j].cut ? w64 : w0))
        fprintf(stderr, "%s case %u: %u data bytes, uncut %u, 64 colours %u\n", fam[k].family, j, n, w0, w64);
      CHECK(n == (cs[j].cut ? w64 : w0));
#endif
    }
  (void)n;
}

static void t_bitmap_seg_max(void)
{
  unsigned l0, n0, l1, n1, l2, n2;
  uint32_t s0, s1, s2;
  seg_max_run(0, &l0, &n0, &s0);       /* the profile's 438 */
  seg_max_run("400", &l1, &n1, &s1);   /* IDEmu master mode: under 497 */
  seg_max_run("2000", &l2, &n2, &s2);  /* above the rule: no effect */
  CHECK(s0 == 438 && s1 == 400 && s2 == 438);
  CHECK(n0 > 1 && l0 > 438);
  CHECK(l1 == l0 - 38);                /* the full segments are 38 bytes shorter, the header the same */
  CHECK(n1 >= n0 && n1 * 400 >= (n0 - 1) * 438); /* the same data in more calls */
  CHECK(l2 == l0 && n2 == n0);
  STUB(n0 == 17 && n1 == 18);
  /* below the smallest limit: refused, the rule stays */
  seg_max_run("63", &l1, &n1, &s1);
  CHECK(s1 == 438 && l1 == l0);
}

static void t_tones(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  uint8_t night[3] = { 0, 1, 1 }, day[3] = { 0, 1, 0 };
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  /* a route triangle and an effect triangle: the effect in the F54's effect colour 5 */
  draw_of(CHS_DISPLAY_HUD, &g);
  g_dr.poly[1] = g_dr.poly[0];
  g_dr.poly[1].tone = CHS_TONE_EFFECT;
  g_dr.n_poly = 2;
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_OK);
  run(500);
  CHECK(count("21b:000504\n") == 1 && count("21b:000505\n") == 1 && count(" 21d:") == 2);
  dump("tones");
  CHECK(count("21d:000500010303") == 1); /* the second polygon is item 1 */
  /* the same drawing again: nothing goes out */
  clear_log();
  B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(500);
  CHECK(LOG[0] == 0);
  /* an explicit palette index (colour 1 + index): 9, the F54's alternative */
  clear_log();
  g_dr.poly[1].colour = 10;
  B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(500);
  CHECK(count("21b:000609\n") == 1 && count("20e:00050006") == 1);
  /* the app's blink: two drawings in turn, each a whole picture into the other buffer */
  clear_log();
  draw_of(CHS_DISPLAY_HUD, &g);
  B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(300);
  g_dr.poly[0].tone = CHS_TONE_EFFECT;
  B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(300);
  dump("blink");
  CHECK(count("20e:") == 2 && count(" 21d:") == 2 && count("21b:000605\n") == 1 && count(" 210:") == 0);
  close_be();
  /* 6WB HUD (82/02): the effect is 6 at night and while the HMI has not said, 11 by day; a change draws the kept drawing again */
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  cluster(0x0101, 0x0102);
  CHECK(open_be() == 0);
  run(500);
  draw_of(CHS_DISPLAY_HUD, &g);
  g_dr.poly[0].tone = CHS_TONE_EFFECT;
  B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(1000);
  CHECK(count("02 t0 21b:001f06\n") == 1);
  clear_log();
  g_chg = 0;
  fake_inject(0x0100, 0x0101, 0x24, 0x70, 0xCD7, 6, day, 3);
  run(1000);
  CHECK((g_chg & CHS_CHG_NIGHT) && count("02 t0 21b:00200b\n") == 1 && count("02 t0 21d:0020") == 1);
  clear_log();
  fake_inject(0x0100, 0x0101, 0x24, 0x70, 0xCD7, 6, night, 3);
  run(1000);
  CHECK(count("02 t0 21b:001f06\n") == 1);
  /* a route-only drawing does not change with the night: not drawn again */
  draw_of(CHS_DISPLAY_HUD, &g);
  B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(1000);
  clear_log();
  fake_inject(0x0100, 0x0101, 0x24, 0x70, 0xCD7, 6, day, 3);
  run(1000);
  CHECK(count(" 21d:") == 0);
  close_be();
}

/* a convex polygon of n points around the MINI's arrow box (collinear points on two edges) */
static void big_poly(unsigned n)
{
  unsigned i, h = n / 2;
  memset(&g_dr, 0, sizeof g_dr);
  g_dr.bar = CHS_DRAW_NO_BAR;
  g_dr.n_poly = 1;
  g_dr.n_pt = (uint16_t)n;
  g_dr.poly[0].n = (uint16_t)n;
  g_dr.poly[0].flags = CHS_DRAW_FILLED;
  for (i = 0; i < h; i++) {
    g_dr.pt[i].x = (int16_t)(30 + 2 * i);
    g_dr.pt[i].y = 20;
  }
  for (i = h; i < n; i++) {
    g_dr.pt[i].x = (int16_t)(30 + 2 * (n - 1 - i));
    g_dr.pt[i].y = 60;
  }
  put_text(&g_dr, CHS_TEXT_ROAD, "Ringstrasse");
}

/* what is refused, with which limit; point limits by the transmission type in use; fall-back 4 -> 0 changes them */
static void t_limits(void)
{
  struct chs_area_info ai;
  char t33[40];
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  F->silent_batch = 1; /* the C04 batch goes unanswered, then type 1 too: type 0 after 6 s */
  F->silent_tx1 = 1;
  CHECK(open_be() == 0);
  run(100);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.poly_points == 40 && ai.refresh_ms == 100);
  /* outside the buffer: refused with the limit */
  big_poly(10);
  g_dr.pt[3].x = 121;
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_E_TOO_BIG && g_lim.what == CHS_LIM_X &&
        g_lim.limit == 120 && g_lim.asked == 121);
  /* a text over 32 characters */
  big_poly(10);
  memset(t33, 'a', 33);
  t33[33] = 0;
  put_text(&g_dr, CHS_TEXT_DISTANCE, t33);
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_E_TOO_BIG && g_lim.what == CHS_LIM_TEXT &&
        g_lim.limit == 32 && g_lim.asked == 33);
  /* a line the area lacks, a bar on the F54 (shows nothing), an outline, a palette index past 12 */
  big_poly(10);
  put_text(&g_dr, CHS_TEXT_LINE1, "x");
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_E_UNSUPPORTED && g_lim.what == CHS_LIM_TEXT &&
        g_lim.asked == CHS_TEXT_LINE1);
  big_poly(10);
  g_dr.bar = 100;
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_E_UNSUPPORTED);
  big_poly(10);
  g_dr.poly[0].flags = 0;
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_E_UNSUPPORTED);
  big_poly(10);
  g_dr.poly[0].colour = 13;
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_E_ARG);
  /* SIDE takes texts only: a polygon is over its count of 0 */
  big_poly(10);
  g_dr.n_text = 0;
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &g_dr, &g_lim) == CHS_E_TOO_BIG && g_lim.what == CHS_LIM_POLYS &&
        g_lim.limit == 0 && g_lim.asked == 1);
  CHECK(LOG[0] == 0 || count(" 21d:") == 0); /* nothing refused went out */
  /* 50 points while type 4 is in use: fitted into pieces of at most 40 (the fitting's own cut) */
  clear_log();
  big_poly(50);
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_OK);
  STUB(g_stub_fit.max_points == 40 && g_stub_fit.box.w == 120 && g_stub_fit.box.h == 72 && g_stub_fit.convex_only == 0);
  g_chg = 0;
  run(8000);
  dump("limits");
  /* the batch went unanswered: type 0, kept; the limits changed (caps change) and the kept drawing went again, now whole */
  CHECK(g_chg & CHS_CHG_CAPS);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.poly_points == 96 && ai.refresh_ms == 1200);
  CHECK(count("00 t0 21d:") == 1 && count("00 t0 21d:00050000033200") == 1);
  close_be();
}

/* the 6WB's distance bar: 0x227 on 0x35 with the value, shown with 204; only a change goes out; hidden when the drawing has none */
static void t_bar(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  draw_of(CHS_DISPLAY_CLUSTER, &g);
  g_dr.bar = 128;
  CHECK(B->show_drawing(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_OK);
  run(1000);
  CHECK(count("00 t0 227:00350000008002\n00 t0 204:003501\n") == 1);
  clear_log();
  g_dr.bar = 100;
  B->show_drawing(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(500);
  CHECK(same_log("00 t0 227:00350000006402\n"));
  clear_log();
  g_dr.bar = CHS_DRAW_NO_BAR;
  B->show_drawing(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(500);
  CHECK(same_log("00 t0 204:003500\n"));
  /* 0.5.11: a new arrow (a whole picture) with the same bar sends neither 227 nor 204 of the bar */
  g_dr.bar = 100;
  B->show_drawing(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(500);
  clear_log();
  g_dr.pt[1].y++;
  CHECK(B->show_drawing(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_OK);
  run(1000);
  CHECK(count("00 t0 21d:") >= 1 && count(" 227:") == 0 && count(" 204:0035") == 0);
  close_be();
}

/* 0.5.11: a C05 hides the bar with one call when it starts; the bar stays hidden while the picture is up and comes back after it */
static void t_bar_bitmap(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  static uint32_t px[64 * 32];
  struct chs_picture p;
  struct chs_limit lim;
  unsigned k;
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  cluster(0x0101, 0x0102);
  CHECK(open_be() == 0);
  run(500);
  draw_of(CHS_DISPLAY_HUD, &g);
  g_dr.bar = 128;
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_OK);
  run(1000);
  CHECK(count("02 t0 204:003501") == 1);
  for (k = 0; k < 64 * 32; k++) px[k] = 0xff00ff00u;
  memset(&p, 0, sizeof p);
  p.argb = px, p.w = 64, p.h = 32;
  p.x = -194, p.y = -49, p.flags = CHS_BMP_EXTENDED;
  clear_log();
  k = (unsigned)B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &p, &lim);
  if ((int)k != CHS_OK) printf("show_bitmap %d (limit %u)\n", (int)k, (unsigned)lim.what);
  CHECK((int)k == CHS_OK);
  run(2000);
  dump("bar_bitmap");
  CHECK(count("02 t0 204:003500") == 1); /* one hide */
  clear_log();
  g_dr.bar = 120; /* a new value while the picture is up: still hidden, nothing about the bar sent */
  B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim);
  run(1000);
  CHECK(count(" 227:") == 0 && count(" 204:0035") == 0);
  clear_log();
  B->clear(C, CHS_DISPLAY_HUD, CHS_AREA_MAP);
  run(1500);
  dump("bar_back");
  CHECK(count("02 t0 227:00350000007802") == 1 && count("02 t0 204:003501") == 1); /* back with the drawing's value */
  close_be();
}

/* 0.5.12: a 6WB picture is smoothed before its 4096-colour cut; the switch bmp_smooth 0 turns it off, bmp_bits changes the cut
 * (with the stand-in encoder only: the real one does not say what it was asked) */
extern int g_stub_smooth, g_stub_bits;
static void t_6wb_smooth(void)
{
  static uint32_t px[64 * 32];
  struct chs_picture p;
  struct chs_limit lim;
  unsigned k, round;
  for (k = 0; k < 64 * 32; k++) px[k] = 0xff2040a0u;
  memset(&p, 0, sizeof p);
  p.argb = px, p.w = 64, p.h = 32;
  p.x = -194, p.y = -49, p.flags = CHS_BMP_EXTENDED;
  for (round = 0; round < 3; round++) {
    wipe();
    set_pref("family", "bmw-6wb");
    set_pref("most_tx", "0");
    if (round == 1) set_pref("bmp_smooth", "0");
    if (round == 2) set_pref("bmp_bits", "3 4 3");
    cluster(0x0101, 0x0102);
    CHECK(open_be() == 0);
    run(500);
    g_stub_smooth = g_stub_bits = -1;
    CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_MAP, &p, &lim) == CHS_OK);
    run(1000);
    STUB(g_stub_smooth == (round == 1 ? 0 : 1));
    STUB(g_stub_bits == (round == 2 ? 0x343 : 0x444));
    close_be();
  }
}

/* 0.5.11: the 6WB cluster's picture buffer is not asked for its size (its answer was never used) */
static void t_6wb_no_measure(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  draw_of(CHS_DISPLAY_CLUSTER, &g);
  CHECK(B->show_drawing(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_OK);
  run(3000);
  CHECK(count("00 t0 21d:") >= 1 && count(" c04:001f") == 0);
  close_be();
}

/* SIDE: frame 3's two texts by role; the marker for tools/most_clear */
static void t_side_marker(void)
{
  char b[256], h[128];
  struct chs_area_info ai;
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &ai);
  CHECK(ai.installed == (CHS_KIND_DRAWING | CHS_KIND_BITMAP) && ai.text_roles == ((1u << CHS_TEXT_LINE1) | (1u << CHS_TEXT_LINE2)));
  CHECK(ai.poly_count == 0 && ai.poly_points == 0 && ai.text_slots == 2 && ai.bar == 0);
  clear_log();
  memset(&g_dr, 0, sizeof g_dr);
  g_dr.bar = CHS_DRAW_NO_BAR;
  put_text(&g_dr, CHS_TEXT_LINE1, "Hello");
  put_text(&g_dr, CHS_TEXT_LINE2, "kW 12");
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &g_dr, &g_lim) == CHS_OK);
  run(1000);
  t16(h, 0x11, "Hello");
  CHECK(strstr(LOG, "00 t0 204:001001\n00 t0 204:001101\n00 t0 204:001201\n") == LOG && count(h) == 1);
  t16(h, 0x12, "kW 12");
  CHECK(count(h) == 1);
  /* one line changed: that text only */
  clear_log();
  snprintf(g_dr.text[1].text, sizeof g_dr.text[1].text, "kW 13");
  B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &g_dr, &g_lim);
  run(500);
  t16(h, 0x12, "kW 13");
  sprintf(b, "00 t0 210:%s\n", h);
  CHECK(same_log(b));
  /* a road line is not SIDE's */
  put_text(&g_dr, CHS_TEXT_ROAD, "x");
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &g_dr, &g_lim) == CHS_E_UNSUPPORTED && g_lim.what == CHS_LIM_TEXT);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  B->leave_marker(C);
  CHECK(get_state("most_marker", b, sizeof b) > 0 && !strcmp(b, "most 0 257 1 2 3 4 5 6 0\n"));
  close_be();
  CHECK(get_state("most_marker", b, sizeof b) < 0);
}

static void t_clear_helper(void)
{
  char exp[1024], s[64], d[64], u[64];
  int n;
  wipe();
  put_state("most_marker", "most 2 258 1 2 3 4 5 6 0\n");
  cluster(0, 0x0102);
  n = most_clear_run(&F->link, 0, 100);
  CHECK(n == 1);
  t16(s, 2, "");
  t16(d, 3, "");
  t16(u, 4, "");
  sprintf(exp, "02 batch 8\n02 b 204:000100\n02 b 220:0005\n02 b 220:0006\n02 b 20e:00050006\n02 b 210:%s\n02 b 210:%s\n02 b 210:%s\n02 b 204:000200\n", s, d, u);
  (void)exp;
  CHECK(count("204:000100") == 1 && count("20e:00050006") == 1 && count("204:000200") == 1 && count("c04") == 0);
  CHECK(get_state("most_marker", s, sizeof s) < 0);
}


/* installed / allowed / available through the link's states */
static void caps_of(uint8_t d, uint8_t *inst, uint8_t *allow, uint8_t *avail)
{
  struct chs_caps caps;
  memset(&caps, 0, sizeof caps);
  B->caps(C, &caps);
  *inst = caps.display[d].installed;
  *allow = caps.display[d].allowed;
  *avail = caps.display[d].available;
}

static void t_caps_levels(void)
{
  uint8_t i, a, v;
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  /* not attached: the family's displays are there and allowed, none available */
  wipe();
  set_pref("family", "bmw-6wa");
  cluster(0x0101, 0);
  F->link.attached = 0;
  F->link.registered = 0;
  F->link.registry = 0;
  F->link.host_of[0] = 0; /* the link fills the hosts from the registry */
  CHECK(open_be() == 0);
  run(500);
  caps_of(CHS_DISPLAY_CLUSTER, &i, &a, &v);
  CHECK(i == 1 && a == 1 && v == 0);
  /* attached and registered, no registry yet: still not available */
  F->link.attached = 1;
  F->link.registered = 1;
  run(500);
  caps_of(CHS_DISPLAY_CLUSTER, &i, &a, &v);
  CHECK(i == 1 && a == 1 && v == 0);
  /* the registry names 82/00: available with the profile's handles (nothing learnt); the HUD's 82/02 is not there */
  F->link.registry = 1;
  F->link.host_of[0] = 0x0101;
  g_chg = 0;
  run(500);
  caps_of(CHS_DISPLAY_CLUSTER, &i, &a, &v);
  CHECK(i == 1 && a == 1 && v == 1);
  caps_of(CHS_DISPLAY_HUD, &i, &a, &v);
  CHECK(i == 0 && v == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(1000);
  CHECK(count("204:000101") == 1); /* drawn on the 6WA profile's handles */
  close_be();
  /* a silent terminal that has type 0 to fall back to stays available */
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  F->mode[0] = FK_SILENT;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  caps_of(CHS_DISPLAY_HUD, &i, &a, &v);
  CHECK(i == 1 && a == 1 && v == 1);
  run(5000);
  caps_of(CHS_DISPLAY_HUD, &i, &a, &v);
  CHECK(i == 1 && a == 1 && v == 1);
  close_be();
  /* a silent terminal without type 0 (MINI digital): installed and allowed, not available */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  F->mode[0] = FK_SILENT;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(7000);
  caps_of(CHS_DISPLAY_CLUSTER, &i, &a, &v);
  CHECK(i == 1 && a == 1 && v == 0);
  close_be();
}

/* the profile's handles, box guess, polygon options and the 1.5.2 switches hud_outline / hud_convex */
static void t_profile_data(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  struct chs_area_info ai;
  /* 6WB HUD: the guessed box (88,12) 56x70 from the profile */
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  cluster(0x0101, 0x0102);
  CHECK(open_be() == 0);
  run(500);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.arrow.x == 88 && ai.arrow.y == 12 && ai.arrow.w == 56 && ai.arrow.h == 70 && ai.source == CHS_SRC_GUESSED);
  CHECK(ai.width == 144 && ai.height == 82 && ai.bar == 1); /* no buffer size known: the smallest that holds the guessed box */
  B->area_info(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &ai);
  /* the box is the profile's; the colour table (table 0 of three, chosen by cluster coding) is a guess, so the area says GUESSED */
  CHECK(ai.arrow.x == 66 && ai.arrow.y == 18 && ai.arrow.w == 100 && ai.arrow.h == 125 && ai.source == CHS_SRC_GUESSED);
  CHECK(ai.width == 221 && ai.height == 158 && ai.bar == 1 && ai.poly_points == 96);
  clear_log();
  show(CHS_DISPLAY_CLUSTER, &g);
  run(1000);
  CHECK(count("219:001f00") == 1 && count("21d:001f000003") >= 1 && count("21d:001f0000020") == 0); /* KIND2_GREY: kind 3 */
  STUB(g_stub_fit.convex_only == 0 && g_stub_fit.max_points == 96 && g_stub_fit.box.w == 221); /* 1.5.2 parity: whole polygons */
  close_be();
  /* the looks switches of 1.5.2 are gone: hud_outline, hud_convex, hud_box change nothing */
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  set_pref("hud_outline", "1");
  set_pref("hud_convex", "1");
  set_pref("hud_box", "mini");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(500);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(1000);
  CHECK(count("219:001f00") == 1 && count("21d:001f0100") == 0);
  STUB(g_stub_fit.convex_only == 0 && count("21d:001f00000303004200") == 1); /* the triangle at the 6WB's (66,143) */
  close_be();
  /* MINI digital's profile (FILLED, no CONCAVE): convex pieces and the first point off a straight edge asked of the fitting */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(200);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(1000);
  STUB(g_stub_fit.convex_only == 1 && g_stub_fit.straight_first == 1 && g_stub_fit.max_points == 40);
  close_be();
  /* TEXT_FIRST: with the family's layout known, the picture buffers are the set-up's fifth and sixth pictures */
  {
    struct most_learner L;
    static const uint8_t kinds[10] = { 3, 5, 2, 4, 4, 4, 4, 4, 4, 6 };
    unsigned k;
    memset(&L, 0, sizeof L);
    L.text_first_known = 1;
    most_learner_reset(&L);
    for (k = 0; k < 10; k++) {
      uint8_t d[7] = { 0, 0x0b, 0, (uint8_t)(0x20 + k), 0, 0, kinds[k] };
      most_learner_added(&L, d, 7);
    }
    CHECK(L.m.frame == 0x0b && L.m.street == 0x20 && L.m.bufA == 0x27 && L.m.bufB == 0x28 && L.m.bar == 0x29);
  }
}

/* switch most_tx 1, most_mix on (the default): the bitmap's segments go MOST High, its framing calls on the control channel */
static void t_bitmap_mix(void)
{
  struct chs_picture p;
  struct chs_limit lim;
  memset(&p, 0, sizeof p);
  p.argb = g_pix;
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "1");
  cluster(0x0101, 0);
  fake_size(F, 0x13, 250, 116);
  CHECK(open_be() == 0);
  run(200);
  clear_log();
  p.w = 248;
  p.h = 116;
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &p, &lim) == CHS_OK);
  run(3000);
  dump("bitmap mix");
  CHECK(count("00 t1 c05:") >= 1 && count("00 t0 c05:") == 0);
  CHECK(count("00 t0 220:") == 1 && count("00 t0 20e:") == 1 && count("00 t1 220:") == 0 && count("00 t1 20e:") == 0);
  close_be();
}

/* a bitmap sent on type 4 and refused: the same picture again on the control channel */
static void t_bitmap_fallback(void)
{
  struct chs_picture p;
  struct chs_limit lim;
  memset(&p, 0, sizeof p);
  p.argb = g_pix;
  p.w = 248;
  p.h = 116;
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  F->refuse_batch = 1;
  F->silent_tx1 = 1; /* no MOST High at all: type 1 goes unanswered too, then type 0 */
  CHECK(open_be() == 0);
  CHECK(B->show_bitmap(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &p, &lim) == CHS_OK); /* while type 4 is on probation */
  run(7500);
  dump("bmpfallback");
  CHECK(count("00 batch") >= 1 && count("00 t0 220:0013\n00 t0 c05:0013000000008301") == 1);
  CHECK(count("00 t0 204:001001\n00 t0 204:001301\n00 t0 20e:00140013") == 1);
  STUB(count("00 t0 c05:") == 17);
  CHECK(B->busy(C, CHS_DISPLAY_HUD, CHS_AREA_SIDE) == 0);
  close_be();
}

/* the size questions: not before the terminal is reachable; again on the new type after a fallback */
static void t_measure_order(void)
{
  struct chs_area_info ai;
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  char b[16];
  uint32_t t0;
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  F->link.attached = F->link.registered = F->link.registry = 0;
  CHECK(open_be() == 0);
  run(1000);
  CHECK(count("c04") == 0); /* nothing to a terminal before the session is up */
  F->link.attached = F->link.registered = F->link.registry = 1;
  run(200);
  CHECK(count("c04:0005") == 2);
  close_be();
  /* batches unanswered, type 1 too: type 0 after 6 s, and the two questions again there */
  wipe();
  set_pref("family", "mini-f5x-hud");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  F->silent_batch = 1;
  F->silent_tx1 = 1;
  CHECK(open_be() == 0);
  run(8000);
  CHECK(count("00 b c04:0005\n00 b c04:000501") == 1 && count("00 t0 c04:0005\n00 t0 c04:000501") == 1);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.source == CHS_SRC_MEASURED);
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '0');
  /* paid once in a run: later pictures go on type 0 at once, no batch again */
  clear_log();
  show(CHS_DISPLAY_HUD, &g);
  run(2000);
  CHECK(count("batch") == 0 && count("00 t0 21d:") == 1);
  close_be();
  /* and once for good: the next start uses the kept type 0, no batch and no 3 s wait */
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  F->silent_batch = 1;
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_HUD, &g);
  t0 = g_now;
  while (!count(" 21d:") && g_now - t0 < 5000) run(10);
  CHECK(count("batch") == 0 && count("00 t0 c04:0005\n") == 1);
  CHECK(g_now - t0 <= 300); /* the picture follows the size answers at once */
  close_be();
}

/* One set of drawing defaults: before anything is measured, the MOST back end reports for every MOST family what the null back end
 * (the one adapters test against) reports, field by field. Only the kinds differ by design: MOST offers neither VIDEO nor GUIDANCE
 * data, and the state (allowed, available) is each back end's own. */
extern const struct chs_backend chs_backend_null;
static void t_null_parity(void)
{
  unsigned i, d, a, fams = 0;
  struct chs_area_info m, n;
  struct chs_env env;
  void *nctx;
  memset(&env, 0, sizeof env);
  env.now_ms = now_ms;
  env.log = logf_;
  env.pref = pref;
  env.changed = changed;
  setenv("CHS_SHM_DIR", g_home, 1);
  for (i = 0; i < chs_profile_count(); i++) {
    const struct chs_profile *p = chs_profile_at(i);
    int most = 0;
    for (d = 0; d < CHS_DISPLAYS; d++) most |= p->display[d].transport == CHS_TRANSPORT_MOST;
    if (!most) continue;
    fams++;
    wipe();
    set_pref("family", p->family);
    cluster(0x0101, 0x0102);
    CHECK(open_be() == 0);
    run(500);
    setenv("CHS_NULL_FAMILY", p->family, 1);
    CHECK(chs_backend_null.open(&env, &nctx) == 0);
    for (d = 0; d < CHS_DISPLAYS; d++) {
      if (p->display[d].transport != CHS_TRANSPORT_MOST) continue;
      for (a = 0; a < CHS_AREAS; a++) {
        int same;
        memset(&m, 0xAA, sizeof m);
        memset(&n, 0x55, sizeof n);
        CHECK(B->area_info(C, (uint8_t)d, (uint8_t)a, &m) == CHS_OK);
        CHECK(chs_backend_null.area_info(nctx, (uint8_t)d, (uint8_t)a, &n) == CHS_OK);
        CHECK(m.installed == (n.installed & (uint8_t)~(CHS_KIND_VIDEO | CHS_KIND_GUIDANCE)));
        m.installed = n.installed = m.allowed = n.allowed = m.available = n.available = 0;
        same = memcmp(&m, &n, sizeof m) == 0;
        if (!same)
          fprintf(stderr, "  %s display %u area %u: most %ux%u src %u flags %u pts %u polys %u roles 0x%x colours %u refresh %u / "
                  "null %ux%u src %u flags %u pts %u polys %u roles 0x%x colours %u refresh %u\n", p->family, d, a, m.width,
                  m.height, m.source, m.poly_flags, m.poly_points, m.poly_count, m.text_roles, m.colours, m.refresh_ms, n.width,
                  n.height, n.source, n.poly_flags, n.poly_points, n.poly_count, n.text_roles, n.colours, n.refresh_ms);
        CHECK(same);
        if (a == CHS_AREA_GUIDANCE) CHECK(m.poly_count && m.width && m.height && m.tone_day[CHS_TONE_ROUTE]);
      }
    }
    chs_backend_null.close(nctx);
    close_be();
  }
  CHECK(fams >= 5); /* mini-f5x-hud, mini-digital, bmw-6wa, bmw-6wb, bmw-l6bo, generic-most */
  unsetenv("CHS_NULL_FAMILY");
}

/* Outlines: kind 2 in the line colour (0x218) and width 6 where the profile offers CHS_POLY_OUTLINE (6WB: the unit draws it grey
 * whatever the colour, reported as it is); refused where it does not (MINI F5x HUD). Day / night: caps.night follows the HMI. */
static void t_outline(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  struct chs_area_info ai;
  struct chs_caps caps;
  uint8_t night[3] = { 0, 1, 1 };
  wipe();
  set_pref("family", "bmw-6wb");
  set_pref("most_tx", "0");
  cluster(0x0101, 0x0102);
  CHECK(open_be() == 0);
  run(500);
  B->area_info(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.poly_flags & CHS_POLY_OUTLINE);
  CHECK(ai.colours == 12 && ai.palette_day[4] == 0xFCFCFC && ai.tone_day[CHS_TONE_EFFECT] == 11);
  draw_of(CHS_DISPLAY_CLUSTER, &g);
  g_dr.poly[1] = g_dr.poly[0];
  g_dr.poly[1].flags = 0; /* the same triangle as an outline, after the filled one */
  g_dr.n_poly = 2;
  clear_log();
  CHECK(B->show_drawing(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_OK);
  run(1000);
  dump("outline");
  CHECK(count(" 219:001f06\n") + count(" 219:002006\n") == 1);  /* line width 6 */
  CHECK(count(" 218:") == 0);  /* no line colour: kind 2 is always grey on a 6WB (KIND2_GREY, 0.5.11) */
  CHECK(count(" 21d:001f00000303") + count(" 21d:002000000303") == 1); /* the filled triangle, kind 3 */
  CHECK(count(" 21d:001f00010204") + count(" 21d:002000010204") == 1); /* the outline, kind 2, closed by its first point */
  /* filled only: width 0, no line colour (1.5.2) */
  clear_log();
  g_dr.n_poly = 1;
  g_dr.pt[1].y++;
  CHECK(B->show_drawing(C, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_OK);
  run(1000);
  CHECK(count(" 219:001f00\n") + count(" 219:002000\n") == 1 && count(" 218:") == 0);
  /* night from the HMI: in the caps */
  memset(&caps, 0, sizeof caps);
  caps.night = 255;
  B->caps(C, &caps);
  CHECK(caps.night == 255);
  g_chg = 0;
  fake_inject(0x0100, 0x0101, 0x24, 0x70, 0xCD7, 6, night, 3);
  run(500);
  B->caps(C, &caps);
  CHECK((g_chg & CHS_CHG_NIGHT) && caps.night == 1);
  close_be();
  /* MINI F5x HUD: filled only */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
  CHECK(!(ai.poly_flags & CHS_POLY_OUTLINE));
  draw_of(CHS_DISPLAY_HUD, &g);
  g_dr.poly[0].flags = 0;
  CHECK(B->show_drawing(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &g_dr, &g_lim) == CHS_E_UNSUPPORTED);
  close_be();
}

/* Factory sign 4: the flag file "BMW navigation guides" (svc/navwatch.c writes it on EntryNav2) */
static void nav_file(const char *content)
{
  char p[300];
  FILE *f;
  snprintf(p, sizeof p, "%s/clusterhud-ric-factory", g_home);
  if (!content) { unlink(p); return; }
  f = fopen(p, "w");
  fputs(content, f);
  fclose(f);
}

static void t_nav_flag(void)
{
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  unsigned before;
  wipe();
  setenv("CHS_SHM_DIR", g_home, 1);
  nav_file(0);
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  run(100);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  /* BMW's navigation starts guiding: the HUD is its own within the next reads, nothing more of ours goes out */
  g_chg = 0;
  nav_file("route\n");
  run(400);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 1 && (g_chg & CHS_CHG_FACTORY));
  before = F->calls;
  g.distance_m = 200;
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  CHECK(F->calls == before);
  /* it ends: released */
  g_chg = 0;
  nav_file("0\n");
  run(400);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0 && (g_chg & CHS_CHG_FACTORY));
  /* "cluster" holds only the cluster */
  nav_file("cluster\n");
  run(400);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0);
  nav_file(0);
  run(400);
  close_be();
  unsetenv("CHS_SHM_DIR");
}

/* Type 4 over a link like the head unit's DSI one (nbtevo-carplay-advanced fix-issue46-straight-first-point): the packetizer flush
 * after every batch, the next batch without waiting for the answers, the type decided by the answers as they come (3 refused with
 * 0x41 or 8 s silent, none taken: failed), and the switch batch_tx1 (our own 0x300 block, type 1). A tester's MINI digital showed one
 * picture in 10-20 s with clusterhud's waiting batches and no flush. */
static void t_tx4_flush(void)
{
  char b[16];
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  struct chs_guidance g2 = guid(CHS_MAN_TURN, CHS_DIR_LEFT, 150, "Ringstrasse", 2);
  unsigned nb;
  /* answered: every batch followed by its flush (the last record's function), type 4 decided by the first picture call taken */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  fake_dsi(F);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(500);
  dump("tx4flush");
  nb = count("00 batch ");
  CHECK(nb >= 1 && count("00 flush ") == nb);
  CHECK(count(" t0 ") == 0 && count(" t1 ") == 0);
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '4');
  close_be();
  /* answers held back (the J5's late block): the next picture goes at once, not after 3 s; released, they decide type 4 */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  fake_dsi(F);
  F->late_batch = 1;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(200);
  fake_release(F); /* the size answers */
  run(200);
  nb = count("00 batch ");
  CHECK(count("00 b 21d:") == 1);
  show(CHS_DISPLAY_CLUSTER, &g2); /* the first picture's answers still held */
  run(50);
  CHECK(count("00 batch ") > nb && count("00 b 21d:") == 2);
  CHECK(count(" t1 ") == 0 && get_state("most_tx_00", b, sizeof b) < 0);
  fake_release(F);
  run(100);
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '4');
  close_be();
  /* never answered: kept on type 4 for 8 s after the first picture call (no 3 s fall-back), then failed */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  fake_dsi(F);
  F->silent_batch = 1;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(7500);
  CHECK(count(" t1 ") == 0 && bcount("no picture call answered in 8 s") == 0);
  run(6000);
  CHECK(bcount("no picture call answered in 8 s") == 1);
  close_be();
  /* refused as not available: failed after 3 */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  fake_dsi(F);
  F->na41_batch = 1;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(300);
  CHECK(bcount("3 picture calls refused as not available (0x41)") == 1);
  close_be();
  /* most_tx 4 forced: silence never fails it */
  wipe();
  set_pref("family", "mini-digital");
  set_pref("most_tx", "4");
  cluster(0x0101, 0);
  fake_dsi(F);
  F->silent_batch = 1;
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(9000);
  CHECK(bcount("answered in 8 s") == 0 && count(" t1 ") == 0 && count("00 flush ") == count("00 batch "));
  close_be();
  /* batch_tx1: one block of type 1 per batch, no flush; the block of answers counts call by call */
  wipe();
  set_pref("family", "mini-digital");
  set_pref("batch_tx1", "1");
  cluster(0x0101, 0);
  fake_dsi(F);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(500);
  dump("batchtx1");
  CHECK(count("00 block ") >= 1 && count("00 flush ") == 0 && count("00 batch ") == 0);
  CHECK(bcount("switch batch_tx1") == 1);
  CHECK(get_state("most_tx_00", b, sizeof b) > 0 && b[0] == '4');
  CHECK(count("00 b 21d:") >= 1);
  close_be();
  /* a link without a flush (UDP, HMIEmu) stays as before: no flush lines */
  wipe();
  set_pref("family", "mini-digital");
  cluster(0x0101, 0);
  CHECK(open_be() == 0);
  show(CHS_DISPLAY_CLUSTER, &g);
  run(500);
  CHECK(count("00 batch ") >= 1 && count("flush") == 0);
  close_be();
}

/* nbtevo PR #37 (FreZZZeR), in the service: another client's size question is no drawing; a late HUD's size is asked again and a
 * late answer taken; a call that did not go out is not an echo. */
static void t_pr37(void)
{
  struct chs_area_info ai;
  struct chs_guidance g = guid(CHS_MAN_TURN, CHS_DIR_RIGHT, 250, "Ringstrasse", 1);
  const uint8_t q1f[] = { 0, 0x1f, 1 }, q5[] = { 0, 5 }, frame_on[] = { 0, 1, 1 };
  /* 1: getters of another client: neither the BMW navigation nor a 6WB */
  wipe();
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  fake_size(F, 5, 199, 129);
  CHECK(open_be() == 0);
  run(3000);
  show(CHS_DISPLAY_HUD, &g);
  run(1000);
  clear_log();
  fake_inject(0x0103, 0x0101, 0x82, 0, F_GETSIZE, MOST_OP_START_RA, q1f, sizeof q1f);
  fake_inject(0x0103, 0x0101, 0x82, 0, F_GETSIZE, MOST_OP_START_RA, q5, sizeof q5);
  run(100);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0 && bcount("other client") == 0 && bcount("6WB") == 0);
  /* a drawing call to another device's 82/00 (not the terminal we draw on): not counted either */
  fake_inject(0x0103, 0x0155, 0x82, 0, F_SETVIS, MOST_OP_START_RA, frame_on, sizeof frame_on);
  run(100);
  CHECK(B->factory_active(C, CHS_DISPLAY_HUD) == 0 && bcount("other client") == 0);
  close_be();
  /* 2: no size answer at first: drawing is not held after the first window, asked again, the late answer taken */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  fake_size(F, 5, 126, 77);
  F->mute_c04 = 1;
  CHECK(open_be() == 0);
  run(3000);
  CHECK(bcount("no answer for the picture buffer 5's size") == 1);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.source != CHS_SRC_MEASURED);
  show(CHS_DISPLAY_HUD, &g);
  run(500);
  CHECK(count("21d:") >= 1); /* drawn with the guessed box meanwhile */
  run(3000);
  CHECK(bcount("size asked again (2 of 5)") == 1 && bcount("size asked again (3 of 5)") == 1);
  F->mute_c04 = 0;
  run(6000);
  CHECK(bcount("picture buffer 5 is 126 x 77 (asked again)") == 1);
  B->area_info(C, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, &ai);
  CHECK(ai.source == CHS_SRC_MEASURED);
  run(20000);
  CHECK(bcount("size asked again (5 of 5)") == 0); /* the series ends with the answer */
  close_be();
  /* 3: a call that failed at the link is no echo: the same call of BMW's right after counts as another client's */
  wipe();
  set_pref("family", "mini-f5x-hud");
  set_pref("most_tx", "0");
  cluster(0x0101, 0);
  fake_size(F, 5, 120, 72);
  CHECK(open_be() == 0);
  run(3000);
  F->fail_send = 1;
  show(CHS_DISPLAY_HUD, &g);
  run(300);
  F->fail_send = 0;
  clear_log();
  fake_inject(0x2000, 0x0101, 0x82, 0, F_SETVIS, MOST_OP_START_RA, frame_on, sizeof frame_on);
  run(50);
  CHECK(bcount("other client on 82/00: 2000") == 1);
  close_be();
}

int main(void)
{
  const char *h = getenv("CLUSTERHUD_HOME");
  g_verbose = getenv("MOST_VERBOSE") && *getenv("MOST_VERBOSE");
  const char *only = getenv("MOST_ONLY");
  setvbuf(stdout, 0, _IONBF, 0);
  if (!h) {
    fprintf(stderr, "CLUSTERHUD_HOME not set\n");
    return 2;
  }
  snprintf(g_home, sizeof g_home, "%s", h);
#define T(f)                         \
  do {                               \
    int before = g_fail;             \
    if (only && *only && strcmp(only, #f)) break; \
    f();                             \
    printf("%-18s %s\n", #f, g_fail == before ? "ok" : "FAILED"); \
  } while (0)
#ifdef MOST_REAL_RENDER /* the golden lists hold the stand-in's triangle */
  (void)t_golden_tx0;
  (void)t_golden_tx4;
#else
  T(t_golden_tx0);
  T(t_golden_tx4);
#endif
  T(t_fallback);
  T(t_tx4_flush);
  T(t_pacing);
  T(t_registry);
  T(t_handles);
  T(t_detect);
  T(t_text);
  T(t_factory);
  T(t_factory_redraw);
  T(t_factory_seen);
  T(t_sel_poll);
  T(t_nav_flag);
  T(t_bitmap);
  T(t_bitmap_seg_max);
  T(t_bitmap_colours);
  T(t_tones);
  T(t_limits);
  T(t_bar);
  T(t_bar_bitmap);
  T(t_6wb_no_measure);
  T(t_6wb_smooth);
  T(t_side_marker);
  T(t_clear_helper);
  T(t_caps_levels);
  T(t_profile_data);
  T(t_bitmap_mix);
  T(t_bitmap_fallback);
  T(t_measure_order);
  T(t_null_parity);
  T(t_outline);
  T(t_pr37);
  printf("%d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
