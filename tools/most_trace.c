/* most_trace - prints the HUDTerminal calls the most-hudterm back end sends for one maneuver, against a scripted cluster.
 * Host tool; nothing goes on any bus. It plays an app: the guidance values from the command line become a drawing made by the
 * drawing helper (chsd_guidance, src/draw) for the area as the back end describes it (area_info), and that drawing is shown.
 *
 *   most_trace [-x tx] [-d cluster|hud] [-n] [-c] <family> <maneuver> [metres] [road]
 *     family    a MOST profile: mini-f5x-hud, mini-digital, bmw-6wa, bmw-6wb, generic-most
 *     maneuver  straight, left, right, slight-left, slight-right, sharp-left, sharp-right, uturn, keep-left, keep-right,
 *               roundabout, arrive
 *     -x        transmission type (switch most_tx: 0..4; default: what the family starts with)
 *     -d        the display (default: the first the family serves)
 *     -n        night
 *     -c        the clear after it as well
 *     -t        seconds to keep sending after the guidance (default 4)
 *     -s        the step length in metres (the helper's bar and fill need it; default none)
 *
 * With CHS_MOST_UDP=<ip>:<port> set (an HMIEmu run's MOST port, see link_udp.c for CHS_MOST_HOSTS / CHS_MOST_MASTER) the calls go
 * to that port on the real clock instead of to the scripted cluster (and are printed the same way), and the back end's log is printed.
 * Switches other than family and most_tx are read as the service reads them: one file per key in $CLUSTERHUD_HOME/prefs/
 * (e.g. prefs/hud_convex, prefs/hud_points containing 7). Output is line-buffered.
 *
 * One line per call: "<inst> t<tx> <fkt>:<hex>" for a single call, "<inst> batch <n>" and "<inst> b <fkt>:<hex>" for the records
 * of a type 4 batch. Kept state goes to a fresh folder under /tmp (CLUSTERHUD_HOME, unless it is set). Against HMIEmu, start the run
 * with INIC_SEGMENT=45 (link_udp.c: long calls).
 *
 * The back end, the profiles, src/render's text.c and c05.c are built in here; linked: the drawing helper (src/draw objects or
 * libclusterhud-draw.a) and src/render's fitting (chs_fit_check / chs_fit_drawing). tests/most/run.sh builds it that way:
 *   cc  -std=gnu99 -Wall -Wextra -Werror -DCHS_HOST -Iinclude -Isrc/proto -Isrc/backend -Isrc/svc -c tools/most_trace.c
 *   c++ -o most_trace most_trace.o <src/draw objects> <src/render fitting objects>
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* the back end and the profiles are not in libclusterhud.a: built in here */
#include "../src/backend/most_hudterm/handles.c"
#include "../src/backend/most_hudterm/term.c"
#include "../src/backend/most_hudterm/detect.c"
#include "../src/backend/most_hudterm/factory.c"
#include "../src/backend/most_hudterm/draw.c"
#include "../src/backend/most_hudterm/most.c"
#include "../src/backend/most_hudterm/clear.c"
#include "../src/backend/most_hudterm/link_udp.c" /* most_link_default (not used: the scripted cluster is) */
#include "../src/profile/profiles.c"
#include "../src/profile/profile_area.c"
#include "../src/profile/generic.c"
#include "../src/profile/mini_f5x_hud.c"
#include "../src/profile/mini_digital.c"
#include "../src/profile/bmw_6wa.c"
#include "../src/profile/bmw_6wb.c"
#include "../src/profile/bmw_l6bo.c"
#include "../src/profile/g30_high.c"
#include "../src/profile/g30_mid.c"
#include "../src/profile/rr_bo.c"
#include "../src/profile/supra_mid.c"
#include "../tests/most/link_fake.c"
/* src/render's text coding and C05 built in; the fitting and the drawing helper are linked */
#include "../src/render/text.c"
#include "../src/render/c05.c"
#include "clusterhud_draw.h"

static uint32_t g_now = 1000;
static int g_live;
static uint32_t trace_now(void)
{
  struct timespec ts;
  if (!g_live || clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return g_now;
  return (uint32_t)ts.tv_sec * 1000u + (uint32_t)ts.tv_nsec / 1000000u;
}
static int g_verbose;
static void logf_(int level, const char *fmt, ...)
{
  va_list ap;
  if (!g_verbose && level > 0) return;
  va_start(ap, fmt);
  fputs("# ", stdout);
  vprintf(fmt, ap);
  va_end(ap);
  putchar('\n');
}
static const char *g_family, *g_tx;
/* the family and -x from the command line, every other switch as the service reads it: $CLUSTERHUD_HOME/prefs/<key>, a file that
 * exists is a switch that is set (src/svc/prefs.c) */
static int pref(const char *k, char *v, uint32_t n)
{
  const char *s = !strcmp(k, "family") ? g_family : !strcmp(k, "most_tx") ? g_tx : 0, *home = getenv("CLUSTERHUD_HOME");
  char path[256];
  FILE *f;
  size_t r;
  if (s) {
    snprintf(v, n, "%s", s);
    return 0;
  }
  if (!home || !*home || !n) return -1;
  snprintf(path, sizeof path, "%s/prefs/%s", home, k);
  f = fopen(path, "r");
  if (!f) return -1;
  r = fread(v, 1, n - 1, f);
  fclose(f);
  while (r && (v[r - 1] == '\n' || v[r - 1] == '\r' || v[r - 1] == ' ')) r--;
  v[r] = 0;
  return 0;
}

/* live: the UDP link with every call printed as the scripted link prints it */
static struct most_link *g_inner;
static struct most_link g_tlink;
static void sync_link(void)
{
  g_tlink.self = g_inner->self;
  g_tlink.attached = g_inner->attached;
  g_tlink.registered = g_inner->registered;
  g_tlink.registry = g_inner->registry;
  g_tlink.host_of[0] = g_inner->host_of[0];
  g_tlink.host_of[1] = g_inner->host_of[1];
}
static void hexout(const char *head, uint16_t fkt, const uint8_t *d, uint32_t n)
{
  uint32_t i;
  printf("%s %03x:", head, fkt);
  for (i = 0; i < n; i++) printf("%02x", d[i]);
  putchar('\n');
}
static int t_open(struct most_link *l, const struct chs_env *env)
{
  int r = g_inner->open(g_inner, env);
  (void)l;
  sync_link();
  return r;
}
static void t_close(struct most_link *l)
{
  (void)l;
  g_inner->close(g_inner);
  sync_link();
}
static int t_send(struct most_link *l, uint16_t dst, uint8_t fb, uint8_t inst, uint16_t fkt, uint8_t op, const uint8_t *d, uint32_t n,
                  uint8_t tx)
{
  char head[16];
  (void)l;
  snprintf(head, sizeof head, "%02x t%u", inst, tx);
  hexout(head, fkt, d, n);
  return g_inner->send(g_inner, dst, fb, inst, fkt, op, d, n, tx);
}
static int t_send_batch(struct most_link *l, uint16_t dst, uint8_t inst, const uint8_t *rec, uint32_t n)
{
  uint32_t i = 0, k = 0;
  char head[16];
  (void)l;
  while (i + 4 <= n) {
    i += 4 + (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
    k++;
  }
  printf("%02x batch %u\n", inst, (unsigned)k);
  snprintf(head, sizeof head, "%02x b", inst);
  for (i = 0; i + 4 <= n;) {
    uint32_t len = (uint32_t)(rec[i + 2] << 8 | rec[i + 3]);
    hexout(head, (uint16_t)(rec[i] << 4 | rec[i + 1] >> 4), rec + i + 4, len);
    i += 4 + len;
  }
  return g_inner->send_batch(g_inner, dst, inst, rec, n);
}
static int t_poll(struct most_link *l, struct most_rx *rx)
{
  int r = g_inner->poll(g_inner, rx);
  (void)l;
  sync_link();
  return r;
}
static struct most_link *trace_link(void)
{
  g_inner = most_link_default();
  memset(&g_tlink, 0, sizeof g_tlink);
  g_tlink.name = "udp (traced)";
  g_tlink.open = t_open;
  g_tlink.close = t_close;
  g_tlink.send = t_send;
  g_tlink.send_batch = t_send_batch;
  g_tlink.poll = t_poll;
  return &g_tlink;
}
static void changed(void *core, uint32_t what) { (void)core, (void)what; }

static void run(void *ctx, uint32_t ms)
{
  uint32_t t;
  for (t = 0; t < ms; t += 10) {
    g_now += 10;
    if (g_live) usleep(10000);
    chs_backend_most.tick(ctx);
  }
}

static int parse_man(const char *s, struct chs_guidance *g)
{
  static const struct { const char *name; uint16_t man; uint8_t dir, sharp; int16_t angle; } t[] = {
    { "straight", CHS_MAN_CONTINUE, 0, 0, 0 },
    { "left", CHS_MAN_TURN, CHS_DIR_LEFT, 0, -90 },
    { "right", CHS_MAN_TURN, CHS_DIR_RIGHT, 0, 90 },
    { "slight-left", CHS_MAN_TURN, CHS_DIR_LEFT, CHS_SHARP_SLIGHT, -30 },
    { "slight-right", CHS_MAN_TURN, CHS_DIR_RIGHT, CHS_SHARP_SLIGHT, 30 },
    { "sharp-left", CHS_MAN_TURN, CHS_DIR_LEFT, CHS_SHARP_SHARP, -150 },
    { "sharp-right", CHS_MAN_TURN, CHS_DIR_RIGHT, CHS_SHARP_SHARP, 150 },
    { "uturn", CHS_MAN_UTURN, CHS_DIR_LEFT, 0, -180 },
    { "keep-left", CHS_MAN_KEEP, CHS_DIR_LEFT, 0, -20 },
    { "keep-right", CHS_MAN_KEEP, CHS_DIR_RIGHT, 0, 20 },
    { "roundabout", CHS_MAN_ROUNDABOUT, CHS_DIR_RIGHT, 0, 90 },
    { "arrive", CHS_MAN_ARRIVE, 0, 0, 0 },
  };
  unsigned i;
  for (i = 0; i < sizeof t / sizeof t[0]; i++)
    if (!strcmp(s, t[i].name)) {
      g->maneuver = t[i].man;
      g->direction = t[i].dir;
      g->sharpness = t[i].sharp;
      g->angle = t[i].angle;
      if (t[i].man == CHS_MAN_ROUNDABOUT) g->exit_number = 2, g->junction = 1;
      return 0;
    }
  return -1;
}

static void usage(void)
{
  fprintf(stderr, "usage: most_trace [-x 0|1|4] [-d cluster|hud] [-n] [-c] [-v] [-t s] [-s step] <family> <maneuver> [metres] [road]\n");
  exit(2);
}

int main(int argc, char **argv)
{
  static char log[4096];
  static char home[64];
  struct chs_env env;
  struct chs_guidance g;
  const struct chs_profile *p;
  struct fake *f;
  void *ctx;
  int a = 1, disp = -1, night = 0, clear = 0, r;
  uint32_t hold = 4, step = 0;
  unsigned i;
  setvbuf(stdout, 0, _IOLBF, 0); /* a line as it comes (the output usually goes to a file) */
  while (a < argc && argv[a][0] == '-') {
    if (!strcmp(argv[a], "-x") && a + 1 < argc) g_tx = argv[++a];
    else if (!strcmp(argv[a], "-d") && a + 1 < argc) {
      a++;
      disp = !strcmp(argv[a], "hud") ? CHS_DISPLAY_HUD : !strcmp(argv[a], "cluster") ? CHS_DISPLAY_CLUSTER : -2;
      if (disp == -2) usage();
    } else if (!strcmp(argv[a], "-n")) night = 1;
    else if (!strcmp(argv[a], "-c")) clear = 1;
    else if (!strcmp(argv[a], "-v")) g_verbose = 1;
    else if (!strcmp(argv[a], "-t") && a + 1 < argc) hold = (uint32_t)strtoul(argv[++a], 0, 10);
    else if (!strcmp(argv[a], "-s") && a + 1 < argc) step = (uint32_t)strtoul(argv[++a], 0, 10);
    else usage();
    a++;
  }
  if (argc - a < 2) usage();
  g_family = argv[a];
  p = chs_profile_find(g_family);
  if (!p) {
    fprintf(stderr, "most_trace: no profile %s\n", g_family);
    return 2;
  }
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE;
  g.raw_type = 0xFFFF;
  g.index = 1;
  g.distance_m = 250;
  snprintf(g.road, sizeof g.road, "%s", "Ringstrasse");
  if (parse_man(argv[a + 1], &g) != 0) usage();
  if (argc - a > 2) g.distance_m = (uint32_t)strtoul(argv[a + 2], 0, 10);
  if (argc - a > 3) snprintf(g.road, sizeof g.road, "%s", argv[a + 3]);
  if (g.maneuver == CHS_MAN_ARRIVE) g.state = CHS_NAV_ARRIVED;
  g.step_m = step;
  for (i = 0; disp < 0 && i < CHS_DISPLAYS; i++)
    if (p->display[i].transport == CHS_TRANSPORT_MOST && p->display[i].most_inst != 0xFF) disp = (int)i;
  if (disp < 0 || p->display[disp].transport != CHS_TRANSPORT_MOST) {
    fprintf(stderr, "most_trace: %s has no MOST display there\n", g_family);
    return 2;
  }
  if (!getenv("CLUSTERHUD_HOME")) {
    snprintf(home, sizeof home, "/tmp/most_trace.XXXXXX");
    if (!mkdtemp(home)) return 1;
    setenv("CLUSTERHUD_HOME", home, 1);
  }
  f = fake_reset(0x0101, 0x0102, log, sizeof log);
  f->print = 1;
  if (!strcmp(g_family, "mini-f5x-hud")) fake_size(f, 5, 120, 72);
  if (!strcmp(g_family, "bmw-6wb")) fake_size(f, 0x1f, 221, 158);
  if (!strcmp(g_family, "bmw-6wa")) fake_size(f, 5, 180, 130);
  memset(&env, 0, sizeof env);
  env.now_ms = trace_now;
  env.log = logf_;
  env.pref = pref;
  env.changed = changed;
  g_live = getenv("CHS_MOST_UDP") != 0;
  if (g_live) g_verbose = 1;
  chs_most_use_link(g_live ? trace_link() : &f->link);
  if (chs_backend_most.open(&env, &ctx) != 0) {
    fprintf(stderr, "most_trace: open failed\n");
    return 1;
  }
  if (night) {
    uint8_t d[3] = { 0, 1, 1 }; /* AuxiliaryInput 24/70 CarPlaySetNightMode from the HMI */
    fake_inject(0x0100, 0x0101, 0x24, 0x70, 0xCD7, 6, d, 3);
  }
  run(ctx, g_live ? 3000 : 500);
  printf("# %s, display %s, guidance:\n", g_family, disp == CHS_DISPLAY_HUD ? "hud" : "cluster");
  if (g.state == CHS_NAV_ARRIVED) {
    chs_backend_most.clear(ctx, (uint8_t)disp, CHS_AREA_GUIDANCE); /* what an app does at the end of a route */
  } else {
    /* the app's side: the area as the back end describes it, the helper's drawing for it, then show_drawing */
    static struct chs_drawing dr;
    struct chs_area_info ai;
    struct chsd_opts o;
    struct chs_limit lim;
    memset(&ai, 0, sizeof ai);
    memset(&o, 0, sizeof o);
    r = chs_backend_most.area_info(ctx, (uint8_t)disp, CHS_AREA_GUIDANCE, &ai);
    printf("# area %ux%u, arrow (%d,%d) %ux%u, %u points x %u polygons, flags %x, texts %x, bar %u, %u ms a drawing\n",
           (unsigned)ai.width, (unsigned)ai.height, ai.arrow.x, ai.arrow.y, (unsigned)ai.arrow.w, (unsigned)ai.arrow.h,
           (unsigned)ai.poly_points, (unsigned)ai.poly_count, (unsigned)ai.poly_flags, (unsigned)ai.text_roles, (unsigned)ai.bar,
           (unsigned)ai.refresh_ms);
    o.filled = (uint8_t)((ai.poly_flags & CHS_POLY_FILLED) != 0);
    o.lanes = 1;
    o.blink = 0; /* no blink phase: the plain picture (1 is the bright phase, all in the effect tone) */
    o.bar = 1;
    r = r == CHS_OK ? chsd_guidance(&g, &ai, &o, &dr) : r;
    if (r != CHS_OK) {
      printf("# chsd_guidance: %d\n", r);
    } else {
      printf("# drawing: %u polygons, %u points, %u texts, bar %u\n", (unsigned)dr.n_poly, (unsigned)dr.n_pt, (unsigned)dr.n_text,
             (unsigned)dr.bar);
      r = chs_backend_most.show_drawing(ctx, (uint8_t)disp, CHS_AREA_GUIDANCE, &dr, &lim);
      if (r != CHS_OK) printf("# show_drawing: %d (limit %u: %d, asked %d)\n", r, (unsigned)lim.what, (int)lim.limit, (int)lim.asked);
    }
  }
  run(ctx, hold * 1000);
  if (clear) {
    printf("# clear:\n");
    chs_backend_most.clear(ctx, (uint8_t)disp, CHS_AREA_GUIDANCE);
    run(ctx, 2000);
  }
  chs_backend_most.close(ctx);
  if (home[0]) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "rm -rf %s", home);
    if (system(cmd) != 0) return 1;
  }
  return 0;
}
