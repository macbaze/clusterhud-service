/* test_pip.c - host tests of the someip-pip back end (with someip-ric, whose B006 session it shares).
 *
 * Stand-ins, all on 127.0.0.1 and driven from the test's own loop:
 *   B006   tests/ric/fake_cluster.c (the guidance service; records every request)
 *   B009   a TCP server here: after a SOME/IP-SD subscription arrives on the SD socket it sends event 8001 with the
 *          selection and size the test sets, records SinkSwitchCompleted calls
 *   SD     a UDP socket here: records subscriptions (and the TCP endpoint they name)
 *   video  a UDP socket here: reassembles frames from the emulator-style datagrams
 * Golden bytes: the header row, the B006 payloads, the SD message and the event come from docs/PIP_MODELS.md
 * (sections 3-5), which has them from the cluster firmware and the emulator runs.
 */
#include "../../src/port/chs_port.h"
#include "../slack.h"
#include "ric.h"
#include "ric_wire.h"
#include "ric_session.h"
#include "../ric/fake_cluster.h"
#include "../../src/backend/someip_pip/pip.h"
#include "../../src/backend/someip_pip/pip_out.h"

static int g_checks, g_failed, g_verbose;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t g_now = 1000;
static uint32_t now_ms(void) { return g_now; }
static void tlog(int level, const char *fmt, ...)
{
  va_list ap;
  if (!g_verbose) return;
  (void)level;
  va_start(ap, fmt);
  fprintf(stderr, "    [%u] ", (unsigned)g_now);
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
}
static uint32_t g_changed;
static void on_changed(void *core, uint32_t what) { (void)core; g_changed |= what; }
static const char *g_family = "g30-high";   /* the `family` pref; 0 = not set */
static int pref(const char *k, char *v, unsigned n)
{
  if (!strcmp(k, "family") && g_family) { snprintf(v, n, "%s", g_family); return 0; }
  return -1;
}
static const struct chs_env g_env = { now_ms, tlog, pref, on_changed, 0 };

/* ---- the B009 / SD / video stand-ins ---- */
struct fake_sink {
  int lfd, cfd, sd, vid;
  uint16_t port, sd_port, vid_port;
  uint8_t sel; uint16_t w, h;
  int send_on_sub;        /* an event after every subscription (as the cluster does) */
  int subs, answers, events_sent, refuse_accept;
  uint8_t last_answer[2];
  uint16_t sub_port; uint32_t sub_ip; uint32_t sub_ttl;
  uint8_t in[4096]; uint32_t in_have;
  /* video */
  uint8_t *frame; uint32_t got, frames, fno, dgrams; uint32_t fw, fh;
};
static struct fake_sink S;

static uint16_t udp_bound(int *fd)
{
  struct sockaddr_in a;
  socklen_t l = sizeof a;
  int big = 4 << 20;
  *fd = socket(AF_INET, SOCK_DGRAM, 0);
  setsockopt(*fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7F000001);
  bind(*fd, (struct sockaddr *)&a, sizeof a);
  getsockname(*fd, (struct sockaddr *)&a, &l);
  fcntl(*fd, F_SETFL, fcntl(*fd, F_GETFL, 0) | O_NONBLOCK);
  return ntohs(a.sin_port);
}

static void sink_start(void)
{
  struct sockaddr_in a;
  socklen_t l = sizeof a;
  int one = 1;
  uint8_t *keep = S.frame;
  memset(&S, 0, sizeof S);
  S.frame = keep ? keep : (uint8_t *)malloc(PIP_FRAME_BYTES);
  S.cfd = -1;
  S.lfd = socket(AF_INET, SOCK_STREAM, 0);
  setsockopt(S.lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(0x7F000001);
  bind(S.lfd, (struct sockaddr *)&a, sizeof a);
  listen(S.lfd, 4);
  getsockname(S.lfd, (struct sockaddr *)&a, &l);
  S.port = ntohs(a.sin_port);
  fcntl(S.lfd, F_SETFL, fcntl(S.lfd, F_GETFL, 0) | O_NONBLOCK);
  S.sd_port = udp_bound(&S.sd);
  S.vid_port = udp_bound(&S.vid);
  S.sel = 0; S.w = 277; S.h = 160;
  S.send_on_sub = 1;
}

static void sink_stop(void)
{
  if (S.cfd >= 0) close(S.cfd);
  close(S.lfd); close(S.sd); close(S.vid);
  S.cfd = S.lfd = S.sd = S.vid = -1;
}

static void sink_event(void)
{
  uint8_t m[29];
  static uint16_t sess;
  if (S.cfd < 0) return;
  memset(m, 0, sizeof m);
  m[0] = 0xB0; m[1] = 0x09; m[2] = 0x80; m[3] = 0x01;
  m[7] = 8 + 13;
  sess++;
  m[10] = (uint8_t)(sess >> 8); m[11] = (uint8_t)sess;
  m[12] = 1; m[13] = 1; m[14] = 0x02;
  m[16] = 0x3F; m[17] = 0xF0;           /* 1.0 */
  m[24] = (uint8_t)(S.w >> 8); m[25] = (uint8_t)S.w; m[26] = (uint8_t)(S.h >> 8); m[27] = (uint8_t)S.h;
  m[28] = S.sel;
  if (send(S.cfd, m, sizeof m, 0) == (ssize_t)sizeof m) S.events_sent++;
}

static void sink_step(void)
{
  uint8_t b[16 + 8192 + 64];
  ssize_t n;
  if (S.cfd < 0 && !S.refuse_accept) {
    S.cfd = accept(S.lfd, 0, 0);
    if (S.cfd >= 0) fcntl(S.cfd, F_SETFL, fcntl(S.cfd, F_GETFL, 0) | O_NONBLOCK);
  }
  while ((n = recv(S.sd, b, sizeof b, 0)) > 0) {
    /* FindService + SubscribeEventgroup + endpoint option, docs/PIP_MODELS.md section 5 */
    if (n >= 72 && b[0] == 0xFF && b[1] == 0xFF && b[2] == 0x81 && b[3] == 0x00 && b[40] == 0x06) {
      S.subs++;
      S.sub_ttl = ((uint32_t)b[49] << 16) | ((uint32_t)b[50] << 8) | b[51];
      S.sub_ip = ((uint32_t)b[64] << 24) | ((uint32_t)b[65] << 16) | ((uint32_t)b[66] << 8) | b[67];
      S.sub_port = (uint16_t)((b[70] << 8) | b[71]);
      if (S.send_on_sub) sink_event();
    }
  }
  if (S.cfd >= 0) {
    n = recv(S.cfd, S.in + S.in_have, sizeof S.in - S.in_have, 0);
    if (n > 0) S.in_have += (uint32_t)n;
    while (S.in_have >= 16) {
      uint32_t len = ((uint32_t)S.in[4] << 24) | ((uint32_t)S.in[5] << 16) | ((uint32_t)S.in[6] << 8) | S.in[7];
      if (S.in_have < 8 + len) break;
      if (S.in[0] == 0xB0 && S.in[1] == 0x09 && S.in[2] == 0 && S.in[3] == 1 && len >= 10) {
        S.answers++;
        S.last_answer[0] = S.in[16];
        S.last_answer[1] = S.in[17];
        CHECK(S.in[14] == 0x01);        /* request, no return */
      }
      memmove(S.in, S.in + 8 + len, S.in_have - 8 - len);
      S.in_have -= 8 + len;
    }
  }
  while ((n = recv(S.vid, b, sizeof b, 0)) > 16) {
    uint32_t w = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    uint32_t h = ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) | ((uint32_t)b[6] << 8) | b[7];
    uint32_t no = ((uint32_t)b[8] << 24) | ((uint32_t)b[9] << 16) | ((uint32_t)b[10] << 8) | b[11];
    uint32_t off = ((uint32_t)b[12] << 24) | ((uint32_t)b[13] << 16) | ((uint32_t)b[14] << 8) | b[15];
    S.dgrams++;
    S.fw = w; S.fh = h;
    if (no != S.fno) { S.fno = no; S.got = 0; }
    if (off + (uint32_t)n - 16 <= PIP_FRAME_BYTES) memcpy(S.frame + off, b + 16, (size_t)n - 16);
    S.got += (uint32_t)n - 16;
    if (S.got == w * h * 4) S.frames++;
  }
}

/* ---- driving ---- */
static struct fake_cluster F;
static void *g_rctx, *g_pctx;
static const struct chs_backend *R = &chs_backend_ric, *P = &chs_backend_pip;
static char g_dir[256];
static uint32_t g_max_tick_us, g_ticks, g_slow_ticks;
/* "A tick never blocks": a tick that waited on a socket would take a time-out (seconds) every time it tried, so a few ticks
 * that the scheduler of a loaded machine delayed past 50 ms (at most 2 in 100) are not blocking; none may take half a second. */
static int ticks_short(void)
{
  return g_slow_ticks * 50 <= g_ticks && g_max_tick_us < 500000u * (uint32_t)chs_test_slack();
}
static void ticks_reset(void) { g_max_tick_us = g_ticks = g_slow_ticks = 0; }

static uint32_t us_now(void)
{
  struct timeval tv;
  gettimeofday(&tv, 0);
  return (uint32_t)(tv.tv_sec * 1000000 + tv.tv_usec);
}

static void step(uint32_t ms)
{
  uint32_t t0, d;
  g_now += ms;
  t0 = us_now();
  R->tick(g_rctx);
  P->tick(g_pctx);
  d = us_now() - t0;
  if (d > g_max_tick_us) g_max_tick_us = d;
  g_ticks++;
  if (d >= 50000) g_slow_ticks++;
  fake_step(&F);
  sink_step();
  usleep(200);
  R->tick(g_rctx);
  P->tick(g_pctx);
  fake_step(&F);
  sink_step();
}
static void pump(uint32_t ms) { uint32_t t; for (t = 0; t < ms; t += 10) step(10); }

static void env_addr(const char *var, uint16_t port)
{
  char a[64];
  snprintf(a, sizeof a, "127.0.0.1:%u", (unsigned)port);
  setenv(var, a, 1);
}

static void factory_file(const char *content)
{
  char p[300];
  FILE *f;
  snprintf(p, sizeof p, "%s/clusterhud-ric-factory", g_dir);
  if (!content) { unlink(p); return; }
  f = fopen(p, "w");
  fputs(content, f);
  fclose(f);
}

static void open_all(int with_video)
{
  CHECK(fake_start(&F) == 0);
  sink_start();
  env_addr("CHS_RIC_ADDR", F.port);
  env_addr("CHS_PIP_SINK", S.port);
  env_addr("CHS_PIP_SD", S.sd_port);
  if (with_video) env_addr("CHS_PIP_VIDEO", S.vid_port);
  else unsetenv("CHS_PIP_VIDEO");
  ric_codec_use(0);
  ric_factory_use(0);
  g_changed = 0;
  CHECK(R->open(&g_env, &g_rctx) == 0);
  CHECK(P->open(&g_env, &g_pctx) == 0);
}

static void close_all(void)
{
  P->close(g_pctx);
  R->close(g_rctx);
  fake_stop(&F);
  sink_stop();
  factory_file(0);
}

static void guidance(struct chs_guidance *g, uint32_t dist)
{
  memset(g, 0, sizeof *g);
  g->state = CHS_NAV_ACTIVE;
  g->maneuver = CHS_MAN_TURN;
  g->direction = CHS_DIR_LEFT;
  g->distance_m = dist;
  g->raw_type = 0xFFFF;
  g->index = 1;
  snprintf(g->road, sizeof g->road, "Main Street");
}

/* the guiding element of the last ManeuverDescription (000A, model type 0F) the fake B006 received */
static uint32_t last_desc_element(void)
{
  int i;
  for (i = F.n - 1; i >= 0; i--) {
    const struct fc_msg *m = &F.msg[i];
    if (m->method == 0x000A && m->len > 46 && m->pl[8] == 0x0F) {
      const uint8_t *e = m->pl + 42;
      return ((uint32_t)e[0] << 24) | ((uint32_t)e[1] << 16) | ((uint32_t)e[2] << 8) | e[3];
    }
  }
  return 0xDEADBEEF;
}

static int count_method(uint16_t method) { return fake_count(&F, method); }

static void bars(uint32_t *px, unsigned w, unsigned h)
{
  static const uint32_t c[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu };
  unsigned x, y;
  for (y = 0; y < h; y++)
    for (x = 0; x < w; x++) px[y * w + x] = c[(x * 4) / w];
}

static uint32_t px_at(const uint8_t *frame, unsigned x, unsigned y)
{
  const uint8_t *p = frame + (y * PIP_FRAME_W + x) * 4;
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- tests ---- */

static void test_golden(void)
{
  /* the header row: frame id, plane, content type, the map context word; the rest of its 84 bytes is 0 */
  static const uint8_t hdr_cluster[84] = { 0x12, 0x34, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x0F, 0xA2 };
  static const uint8_t hdr_hud[84] = { 0x12, 0x35, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x0F, 0xA1 };
  /* docs/PIP_MODELS.md section 3: ric_checkResource, ric_setResource (the 800x480 backing, depth 0, packaging 1) and
   * the detailed maneuver 0 (model type 7, choice 6, 54-byte member) with the resource at byte 35, as the head unit sets them */
  static const uint8_t chk[9] = { 0, 0, 0, 0xC8, 0x02, 0, 0, 0, 0x02 };
  static const uint8_t res[28] = { 0, 0, 0, 0xC8, 0x02, 0, 0, 0, 0x02, 0, 0, 0, 0x0B, 0, 0, 0, 0x03,
                                   0x02, 0, 0, 0, 0x02, 0x03, 0x20, 0x01, 0xE0, 0x00, 0x01 };
  static const uint8_t att[71] = {
    0, 0, 0, 0xC8, 0x07, 0, 0, 0, 0x07, 0, 0, 0, 0x36, 0, 0, 0, 0x06,
    0x07, 0, 0, 0, 0x07, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF,
    0xFF, 0xFF, 0xFF };
  static const uint8_t sd[72] = {
    0xFF, 0xFF, 0x81, 0x00, 0, 0, 0, 0x40, 0, 0, 0, 7, 1, 1, 0x02, 0,
    0xC0, 0, 0, 0, 0, 0, 0, 0x20,
    0x00, 0, 0, 0, 0xB0, 0x09, 0xFF, 0xFF, 0xFF, 0, 0, 3, 0xFF, 0xFF, 0xFF, 0xFF,
    0x06, 0, 0, 0x10, 0xB0, 0x09, 0, 1, 1, 0, 0, 3, 0, 0, 0, 1,
    0, 0, 0, 0x0C, 0, 9, 0x04, 0, 127, 0, 0, 1, 0, 0x06, 0xD4, 0x31 };
  static const uint8_t ev[13] = { 0x3F, 0xF0, 0, 0, 0, 0, 0, 0, 0x02, 0x6C, 0x01, 0x39, 0x01 };
  uint8_t b[96];
  uint16_t w, h;
  uint8_t sel;
  memset(b, 0xAA, sizeof b);
  pip_header(b, 0x1234, 1, 1);
  CHECK(!memcmp(b, hdr_cluster, 84) && b[84] == 0xAA);
  pip_header(b, 0x1235, 0, 1);
  CHECK(!memcmp(b, hdr_hud, 84) && b[84] == 0xAA);
  CHECK(pip_pl_check(b, sizeof b, 0xC8) == 9 && !memcmp(b, chk, 9));
  CHECK(pip_pl_resource(b, sizeof b, 0xC8, PIP_BACK_W, PIP_BACK_H) == 28 && !memcmp(b, res, 28));
  CHECK(pip_pl_attach(b, sizeof b, 0xC8, PIP_RES_ID) == 71 && !memcmp(b, att, 71));
  CHECK(pip_pl_attach(b, 70, 0xC8, PIP_RES_ID) == 0);
  {
    uint8_t off[71];
    memcpy(off, att, 71);
    off[35] = off[36] = off[37] = off[38] = 0xFF;                     /* detached: no picture */
    CHECK(pip_pl_attach(b, sizeof b, 0xC8, PIP_UNSET) == 71 && !memcmp(b, off, 71));
  }
  CHECK(pip_pl_switch_done(b, sizeof b, 1) == 2 && b[0] == 1 && b[1] == 0);
  CHECK(pip_sd_subscribe(b, sizeof b, 7, 0x7F000001, 54321, 3) == 72 && !memcmp(b, sd, 72));
  CHECK(pip_sd_subscribe(b, 71, 7, 0, 0, 3) == 0);
  CHECK(pip_parse_switch(ev, 13, &w, &h, &sel) == 0 && w == 620 && h == 313 && sel == 1);
  CHECK(pip_parse_switch(ev, 12, &w, &h, &sel) < 0);
  CHECK(pip_display_of(1) == CHS_DISPLAY_CLUSTER && pip_display_of(0) == CHS_DISPLAY_HUD &&
        pip_display_of(7) == CHS_DISPLAYS);
}

static void test_compose(void)
{
  static uint32_t src[400 * 100];
  uint8_t *fr = (uint8_t *)malloc(PIP_FRAME_BYTES);
  uint32_t *sc = (uint32_t *)malloc(PIP_MAX_W * PIP_MAX_H * 4);
  struct chs_picture p;
  unsigned x, y;
  bars(src, 400, 100);
  memset(&p, 0, sizeof p);
  p.w = 400; p.h = 100; p.stride = 1600; p.argb = src;
  memset(fr, 0x55, PIP_FRAME_BYTES);
  CHECK(pip_compose(fr, sc, &p, 277, 160, 9, 0) == 0);
  /* header row */
  CHECK(fr[0] == 0 && fr[1] == 9 && fr[4] == 0 && fr[5] == 1 && fr[7] == 1 && fr[8] == 0 && fr[9] == 0 && fr[15] == 0 &&
        fr[18] == 0x0F && fr[19] == 0xA1);
  for (x = 20; x < PIP_FRAME_W * 4; x++) if (fr[x]) break;
  CHECK(x == PIP_FRAME_W * 4);
  /* 400x100 into 277x160: the width fits, 277 x 69 centred, (160-69)/2 = 45 rows of black above */
  CHECK(px_at(fr, 10, 1) == PIP_FILL);
  CHECK(px_at(fr, 10, 1 + 44) == PIP_FILL);
  CHECK(px_at(fr, 10, 1 + 46) == 0xFFFF0000u);
  CHECK(px_at(fr, 270, 1 + 80) == 0xFFFFFFFFu);
  CHECK(px_at(fr, 100, 1 + 80) == 0xFF00FF00u);
  CHECK(px_at(fr, 10, 160) == PIP_FILL);
  /* outside the sink: transparent black */
  CHECK(px_at(fr, 277, 50) == 0 && px_at(fr, 799, 1) == 0 && px_at(fr, 10, 161) == 0 && px_at(fr, 0, 479) == 0);
  /* the cluster's sink: a 100x100 picture is pillar-boxed in 620x313 */
  bars(src, 100, 100);
  p.w = 100; p.h = 100; p.stride = 400;
  CHECK(pip_compose(fr, sc, &p, 620, 313, 10, 1) == 0);
  CHECK(fr[4] == 1);
  CHECK(px_at(fr, 100, 150) == PIP_FILL && px_at(fr, 160, 150) == 0xFFFF0000u && px_at(fr, 455, 150) == 0xFFFFFFFFu &&
        px_at(fr, 470, 150) == PIP_FILL);
  for (y = 0, x = 0; y < 313; y++) x += px_at(fr, 619, 1 + y) == PIP_FILL;
  CHECK(x == 313);
  /* sizes the frame cannot take */
  CHECK(pip_compose(fr, sc, &p, 801, 10, 1, 1) < 0 && pip_compose(fr, sc, &p, 10, 480, 1, 1) < 0);
  free(fr);
  free(sc);
}

/* the whole path: shared session, sink event, resource + element, description names it, frames on the video port */
static void test_flow(void)
{
  struct chs_guidance g;
  struct chs_caps caps;
  struct chs_bitmap_info bi;
  struct chs_area_info ai;
  struct chs_video v;
  struct pip_stats ps;
  static uint32_t px[320 * 240];
  int i, n006;
  open_all(1);
  /* before the sink is reached nothing is claimed */
  memset(&caps, 0, sizeof caps);
  P->caps(g_pctx, &caps);
  CHECK(!caps.display[0].installed && !caps.display[1].installed);
  pump(600);
  pip_get_stats(&ps);
  CHECK(ps.sink_state == PS_CONNECTED && S.subs >= 1);
  CHECK(S.sub_ip == 0x7F000001 && S.sub_port != 0 && S.sub_ttl == 3);
  CHECK(S.answers == 1 && S.last_answer[0] == 0 && S.last_answer[1] == 0); /* HUD, status 0 */
  pump(4000);
  CHECK(S.subs >= 2 && S.answers == 1);       /* renewed; the same event is not answered again */
  /* installed on both displays, sink on the HUD (MEASURED), not available before our guidance shows */
  memset(&caps, 0, sizeof caps);
  P->caps(g_pctx, &caps);
  CHECK(caps.display[0].installed && caps.display[1].installed);
  CHECK(caps.display[0].area[CHS_AREA_MAP].installed == (CHS_KIND_VIDEO | CHS_KIND_BITMAP));
  CHECK(caps.display[1].area[CHS_AREA_MAP].available == 0);
  CHECK(P->bitmap_probe(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &bi) == 1 && bi.supported && bi.video == 1 &&
        bi.source == CHS_SRC_MEASURED && bi.video_w == 277 && bi.video_h == 160 &&
        bi.video_codecs == (1u << CHS_CODEC_RAW_BGRA) && bi.video_decode == 0);
  CHECK(P->bitmap_probe(g_pctx, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &bi) == 1 && bi.source == CHS_SRC_PROFILE &&
        bi.video_w == 620 && bi.video_h == 313);
  CHECK(R->navi_here(g_rctx, CHS_DISPLAY_HUD) == 1 && R->navi_here(g_rctx, CHS_DISPLAY_CLUSTER) == 0);
  /* our guidance: then the HUD's map area is available, the cluster's is not (the sink is on the HUD) */
  guidance(&g, 300);
  CHECK(R->show_guidance(g_rctx, CHS_DISPLAY_HUD, &g) == CHS_OK);
  pump(500);
  CHECK(ric_session_guiding());
  CHECK(last_desc_element() == 0xFFFFFFFFu);  /* no picture yet: the description names nothing */
  memset(&caps, 0, sizeof caps);
  P->caps(g_pctx, &caps);
  CHECK(caps.display[1].area[CHS_AREA_MAP].available == (CHS_KIND_VIDEO | CHS_KIND_BITMAP));
  CHECK(caps.display[0].area[CHS_AREA_MAP].available == 0);
  CHECK(P->area_info(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &ai) == CHS_OK && ai.width == 277 && ai.height == 160 &&
        ai.source == CHS_SRC_MEASURED && ai.available);
  /* video: raw BGRA only */
  bars(px, 320, 240);
  memset(&v, 0, sizeof v);
  v.codec = CHS_CODEC_H264_ANNEXB; v.w = 320; v.h = 240; v.bytes = 100; v.data = px;
  CHECK(P->video_start(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v) == CHS_E_UNSUPPORTED);
  v.codec = CHS_CODEC_RAW_BGRA; v.bytes = 320 * 240 * 4 - 1;
  CHECK(P->video_start(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v) == CHS_E_ARG);
  v.bytes = 320 * 240 * 4;
  CHECK(P->video_start(g_pctx, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &v) == CHS_E_NOT_ALLOWED); /* other display */
  n006 = F.n;
  CHECK(P->video_start(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v) == CHS_OK);
  for (i = 0; i < 20 && P->busy(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP); i++) step(10);
  pump(200);
  /* B006: check, resource (the 800x480 backing), then the detailed maneuver with it - on the one connection */
  CHECK(count_method(0x0002) == 1 && fake_last(&F, 0x0002)->pl[8] == 0x02);
  CHECK(count_method(0x0003) >= 2);           /* road text + the video resource */
  CHECK(fake_last(&F, 0x0003)->pl[8] == 0x02 && fake_last(&F, 0x0003)->pl[22] == 0x03 &&
        fake_last(&F, 0x0003)->pl[23] == 0x20 && fake_last(&F, 0x0003)->pl[25] == 0xE0 &&
        fake_last(&F, 0x0003)->pl[26] == 0x00 && fake_last(&F, 0x0003)->pl[27] == 0x01);
  CHECK(count_method(0x000B) == 1 && fake_last(&F, 0x000B)->pl[8] == 0x07 && fake_last(&F, 0x000B)->pl[16] == 6 &&
        fake_last(&F, 0x000B)->pl[35] == 0x02 && fake_last(&F, 0x000B)->pl[38] == 0x00);
  CHECK(last_desc_element() == PIP_JUNC_ID);   /* the description names the detailed maneuver */
  {
    int at_chk = -1, at_res = -1, at_att = -1;
    for (i = n006; i < F.n; i++) {
      if (F.msg[i].method == 0x0002 && at_chk < 0) at_chk = i;
      if (F.msg[i].method == 0x0003 && F.msg[i].pl[8] == 0x02 && at_res < 0) at_res = i;
      if (F.msg[i].method == 0x000B && at_att < 0) at_att = i;
    }
    CHECK(at_chk >= 0 && at_chk < at_res && at_res < at_att); /* check, resource, then the detailed maneuver */
  }
  CHECK(F.accepted == 1);                      /* one shared B006 connection */
  /* the frame on the video port */
  CHECK(S.frames == 1 && S.fw == 800 && S.fh == 480 && S.dgrams == (PIP_FRAME_BYTES + 8191) / 8192);
  CHECK(S.frame[0] == 0 && S.frame[1] == 1 && S.frame[4] == 0 && S.frame[5] == 1 && S.frame[7] == 1 &&
        S.frame[18] == 0x0F && S.frame[19] == 0xA1); /* id 1, plane HUD, its context word */
  /* 320x240 into 277x160: 213 x 160, 32 columns of black left and right */
  CHECK(px_at(S.frame, 5, 1 + 80) == PIP_FILL && px_at(S.frame, 40, 1 + 80) == 0xFFFF0000u &&
        px_at(S.frame, 300, 1 + 80) == 0);
  /* next units: a new frame id each */
  CHECK(P->video_push(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v) == CHS_OK);
  (void)P->video_push(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v); /* OK, or BUSY while the last one goes out */
  pump(200);
  pip_get_stats(&ps);
  CHECK(S.frames >= 2 && S.frame[1] == (uint8_t)ps.frame_id);
  CHECK(count_method(0x000B) == 1 && count_method(0x0002) == 1);   /* set up once */
  /* the sink moves to the cluster (HMI switch): answered, the resource set up again (still the 800x480 backing), plane 1 */
  S.sel = 1; S.w = 620; S.h = 313;
  sink_event();
  pump(300);
  CHECK(S.answers == 2 && S.last_answer[0] == 1);
  CHECK(R->navi_here(g_rctx, CHS_DISPLAY_CLUSTER) == 1 && R->navi_here(g_rctx, CHS_DISPLAY_HUD) == 0);
  CHECK(P->video_push(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v) == CHS_E_NOT_ALLOWED);
  CHECK(P->video_start(g_pctx, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &v) == CHS_OK);
  pump(300);
  CHECK(count_method(0x000B) == 2 && fake_last(&F, 0x000B)->pl[35] == 0x02);
  CHECK(fake_last(&F, 0x0003)->pl[22] == 0x03 && fake_last(&F, 0x0003)->pl[23] == 0x20); /* 800 */
  CHECK(S.frame[4] == 1 && S.frame[18] == 0x0F && S.frame[19] == 0xA2 && px_at(S.frame, 5, 1 + 200) == PIP_FILL && px_at(S.frame, 110, 1 + 200) == 0xFFFF0000u &&
        px_at(S.frame, 619, 1 + 200) == PIP_FILL);
  /* a still picture: same path */
  {
    struct chs_picture p;
    uint32_t before = S.frames;
    memset(&p, 0, sizeof p);
    p.w = 320; p.h = 240; p.stride = 1280; p.argb = px;
    CHECK(P->show_bitmap(g_pctx, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, &p, 0) == CHS_OK);
    pump(200);
    CHECK(S.frames == before + 1);
  }
  /* stop: the detailed maneuver holds no picture again once the last stream stops */
  P->video_stop(g_pctx, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP);
  pump(200);
  CHECK(count_method(0x000B) == 2 && last_desc_element() == PIP_JUNC_ID);  /* the HUD stream has not been stopped */
  P->video_stop(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP);
  pump(200);
  CHECK(count_method(0x000B) == 3 && fake_last(&F, 0x000B)->pl[35] == 0xFF && fake_last(&F, 0x000B)->pl[38] == 0xFF);
  CHECK(last_desc_element() == 0xFFFFFFFFu);
  pip_get_stats(&ps);
  CHECK(!ps.playing && !ps.element_on);
  close_all();
}

/* BMW's navigation guides: no answer, no B006 message, no frame */
static void test_factory(void)
{
  struct chs_guidance g;
  struct chs_video v;
  static uint32_t px[64 * 64];
  struct pip_stats ps;
  int n006, frames, answers, n_ev;
  open_all(1);
  pump(600);
  guidance(&g, 300);
  R->show_guidance(g_rctx, CHS_DISPLAY_HUD, &g);
  pump(500);
  bars(px, 64, 64);
  memset(&v, 0, sizeof v);
  v.codec = CHS_CODEC_RAW_BGRA; v.w = 64; v.h = 64; v.bytes = sizeof px; v.data = px;
  CHECK(P->video_start(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v) == CHS_OK);
  pump(300);
  CHECK(count_method(0x000B) >= 1 && fake_last(&F, 0x000B)->pl[35] == 0x02);
  factory_file("both");
  g_changed = 0;
  pump(400);
  CHECK(P->factory_active(g_pctx, CHS_DISPLAY_HUD) && P->factory_active(g_pctx, CHS_DISPLAY_CLUSTER));
  CHECK(g_changed & CHS_CHG_FACTORY);
  pip_get_stats(&ps);
  CHECK(!ps.playing);
  n006 = F.n; frames = (int)S.dgrams; answers = S.answers; n_ev = S.events_sent;
  /* the cluster switches the sink for BMW's navigation: we do not answer */
  S.sel = 1; S.w = 620; S.h = 313;
  sink_event();
  CHECK(P->video_push(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v) == CHS_E_NOT_ALLOWED);
  CHECK(P->show_bitmap(g_pctx, CHS_DISPLAY_CLUSTER, CHS_AREA_MAP, 0, 0) == CHS_E_UNSUPPORTED);
  pump(3000);
  CHECK(S.events_sent > n_ev && S.answers == answers);
  CHECK(F.n == n006);                          /* nothing at all on B006 */
  CHECK((int)S.dgrams == frames);
  /* BMW's navigation ends: the pending event is answered, pictures may go again */
  factory_file(0);
  pump(400);
  CHECK(!P->factory_active(g_pctx, CHS_DISPLAY_HUD));
  CHECK(S.answers == answers + 1 && S.last_answer[0] == 1);
  close_all();
}

/* without an output (no CHS_PIP_VIDEO on the computer) the area is installed but never available */
static void test_no_output(void)
{
  struct chs_caps caps;
  struct chs_video v;
  struct pip_stats ps;
  struct chs_guidance g;
  static uint32_t px[16];
  open_all(0);
  pump(600);
  guidance(&g, 300);
  R->show_guidance(g_rctx, CHS_DISPLAY_HUD, &g);
  pump(500);
  memset(&caps, 0, sizeof caps);
  P->caps(g_pctx, &caps);
  CHECK(caps.display[1].area[CHS_AREA_MAP].installed && !caps.display[1].area[CHS_AREA_MAP].available);
  pip_get_stats(&ps);
  CHECK(ps.out_state == 0 && ps.out_why[0]);
  memset(&v, 0, sizeof v);
  v.codec = CHS_CODEC_RAW_BGRA; v.w = 4; v.h = 1; v.bytes = 16; v.data = px;
  CHECK(P->video_start(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v) == CHS_E_UNSUPPORTED);
  close_all();
}

/* nothing blocks: a sink that never accepts, a dead SD and video port, a B006 that never answers */
static void test_nonblocking(void)
{
  struct pip_stats ps;
  struct chs_video v;
  static uint32_t px[64 * 64];
  int i;
  open_all(1);
  S.refuse_accept = 1;
  F.silent = 1;
  close(S.sd); S.sd = -1;
  close(S.vid); S.vid = -1;
  ticks_reset();
  pump(3000);
  pip_get_stats(&ps);
  CHECK(ticks_short());
  memset(&v, 0, sizeof v);
  v.codec = CHS_CODEC_RAW_BGRA; v.w = 64; v.h = 64; v.bytes = sizeof px; v.data = px;
  for (i = 0; i < 10; i++) (void)P->video_push(g_pctx, CHS_DISPLAY_HUD, CHS_AREA_MAP, &v);
  CHECK(ticks_short());
  if (g_verbose) fprintf(stderr, "    longest tick %u us\n", (unsigned)g_max_tick_us);
  /* a refused port: back-off, still no blocking */
  P->close(g_pctx);
  setenv("CHS_PIP_SINK", "127.0.0.1:1", 1);
  CHECK(P->open(&g_env, &g_pctx) == 0);
  ticks_reset();
  pump(5000);
  pip_get_stats(&ps);
  CHECK(ps.sink_state != PS_CONNECTED && ticks_short());
  S.sd = S.vid = -1;
  close_all();
}

/* No `family` pref: the sink's size names the family (issue: a G30 with a HUD asked for 277x160 and stayed
   generic-someip, so the map was refused). A size no profile has, or a pref, leaves the family alone. */
static void test_family_by_sink(void)
{
  struct chs_caps caps;
  const struct chs_profile *pr;
  g_family = 0;
  open_all(0);
  pr = ric_session_profile();
  CHECK(pr && !strcmp(pr->family, "generic-someip"));
  pump(600);
  CHECK(S.events_sent >= 1);
  pr = ric_session_profile();
  CHECK(pr && !strcmp(pr->family, "g30-high"));
  memset(&caps, 0, sizeof caps);
  R->caps(g_rctx, &caps);
  CHECK(!strcmp(caps.family, "g30-high") && caps.display[CHS_DISPLAY_HUD].source == CHS_SRC_MEASURED);
  close_all();

  open_all(0);
  S.w = 300; S.h = 200;                       /* no profile has this sink */
  pump(600);
  CHECK(S.events_sent >= 1);
  pr = ric_session_profile();
  CHECK(pr && !strcmp(pr->family, "generic-someip"));
  close_all();

  g_family = "supra-mid";                     /* a pref always wins */
  open_all(0);
  pump(600);
  CHECK(S.events_sent >= 1);
  pr = ric_session_profile();
  CHECK(pr && !strcmp(pr->family, "supra-mid"));
  close_all();
  g_family = "g30-high";
}

int main(void)
{
  const char *tmp = getenv("TMPDIR");
  g_verbose = getenv("PIP_TEST_VERBOSE") != 0;
  signal(SIGPIPE, SIG_IGN);
  snprintf(g_dir, sizeof g_dir, "%s/chs-pip-test.%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
  mkdir(g_dir, 0700);
  setenv("CHS_SHM_DIR", g_dir, 1);
  test_golden();
  test_compose();
  test_flow();
  test_factory();
  test_no_output();
  test_nonblocking();
  test_family_by_sink();
  factory_file(0);
  rmdir(g_dir);
  printf("pip tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
