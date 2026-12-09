/* test_ric.c - host tests of the someip-ric back end against a fake cluster.
 *
 * Golden bytes: the SOME/IP header and the session calls (ric_create, ric_initialize, ric_dispose) are written out
 * here by hand (SOMEIP.md sections 3-4 for the framing; the ric_create strings are the head unit's own, the cluster's
 * answer is tests/ric/capture_g30high_session.txt). Most guidance tests use a TEST CODEC with layouts invented for
 * this test (marked below), to check the back end's own logic (which parts go out when, mapping to classes, cancel,
 * factory, reconnect). test_fw_codec checks the firmware codec (ric_codec_fw.c) against the golden payloads of
 * docs/RIC_MODELS.md section 7 and against the fake cluster's firmware-like validation (fake_validate).
 */
#include "../../src/port/chs_port.h"
#include "../slack.h"
#include "ric.h"
#include "ric_wire.h"
#include "ric_sock.h"
#include "fake_cluster.h"
#include <sys/wait.h>

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- environment given to the back end ---- */
static uint32_t g_now = 100000;
static uint32_t g_changed;
static char g_family[32];
static int g_verbose;

static uint32_t t_now(void) { return g_now; }
static void t_log(int lvl, const char *fmt, ...)
{
  va_list ap;
  if (!g_verbose) return;
  va_start(ap, fmt);
  fprintf(stderr, "  [%d] ", lvl);
  vfprintf(stderr, fmt, ap);
  fputc('\n', stderr);
  va_end(ap);
}
static int t_pref(const char *key, char *v, uint32_t n)
{
  if (strcmp(key, "family") || !g_family[0]) return -1;
  snprintf(v, n, "%s", g_family);
  return 0;
}
static void t_changed(void *core, uint32_t what) { (void)core; g_changed |= what; }
static const struct chs_env g_env = { t_now, t_log, t_pref, t_changed, 0, 0 };

/* ---- the test codec: INVENTED layouts, not the cluster's ---- */
static int put_handle(uint8_t *o, uint32_t h) { ric_be32(o, h); return 4; }
static uint16_t lane_bits(const struct ric_codec *c, uint16_t s)
{
  uint16_t v = 0;
  unsigned i;
  for (i = 0; i < RIC_LANE_BITS; i++)
    if (s & (1u << i)) v |= c->lane_code[i];
  return v;
}
static int test_build(const struct ric_codec *c, uint8_t part, unsigned k, const struct ric_model *m, uint32_t handle,
                      uint8_t *o, unsigned cap, uint16_t *method)
{
  int n;
  unsigned i;
  if (k) return 0;
  switch (part) {
  case RIC_PART_MANEUVER:
    if (c->man_code[m->mclass] == RIC_UNMAPPED) return -1;
    *method = 0x000B;
    n = put_handle(o, handle);
    ric_be16(o + n, c->man_code[m->mclass]); n += 2;
    o[n++] = m->exit_number;
    ric_be16(o + n, (uint16_t)m->angle); n += 2;
    return n;
  case RIC_PART_DISTANCE:
    *method = 0x000A;
    n = put_handle(o, handle);
    ric_be32(o + n, m->dist_tenths); n += 4;
    ric_be16(o + n, c->unit_code[m->dist_unit]); n += 2;
    return n;
  case RIC_PART_ROAD:
    *method = 0x000E;
    n = put_handle(o, handle);
    return n + (int)ric_string(o + n, cap - (unsigned)n, m->road, 96);
  case RIC_PART_LANES:
    if (!m->n_lanes) return 0;
    *method = 0x0010;
    n = put_handle(o, handle);
    o[n++] = m->n_lanes;
    for (i = 0; i < m->n_lanes; i++) {
      ric_be16(o + n, lane_bits(c, m->lanes[i].shapes)); n += 2;
      ric_be16(o + n, lane_bits(c, m->lanes[i].take)); n += 2;
    }
    return n;
  default:
    return 0; /* cancel: ric_dispose */
  }
}
static struct ric_codec g_test_codec = { "test", 1, { 0, 0, 0 }, { 0 }, { 0, 1, 2, 3, 4, 5 }, { 0 }, test_build };
static void test_codec_init(void)
{
  unsigned i;
  for (i = 0; i < RIC_MC_COUNT; i++) g_test_codec.man_code[i] = (uint16_t)(0x0100 + i);
  g_test_codec.man_code[RIC_MC_FERRY] = RIC_UNMAPPED; /* one unmapped class: nothing may be sent for it */
  for (i = 0; i < RIC_LANE_BITS; i++) g_test_codec.lane_code[i] = (uint16_t)(1u << (15 - i));
}

/* ---- driving ---- */
static struct fake_cluster F;
static void *g_ctx;
static const struct chs_backend *B = &chs_backend_ric;
static char g_dir[256];

static void step(uint32_t ms)
{
  g_now += ms;
  B->tick(g_ctx);
  fake_step(&F);
  usleep(200);
  B->tick(g_ctx);
  fake_step(&F);
}
static void pump(uint32_t ms) { uint32_t t; for (t = 0; t < ms; t += 10) step(10); }
static int pump_until_state(int st, uint32_t max_ms)
{
  struct ric_stats s;
  uint32_t t;
  for (t = 0; t < max_ms; t += 10) {
    ric_get_stats(&s);
    if (s.state == st) return 1;
    step(10);
  }
  ric_get_stats(&s);
  return s.state == st;
}

static void set_addr(uint16_t port)
{
  char a[64];
  snprintf(a, sizeof a, "127.0.0.1:%u", (unsigned)port);
  setenv("CHS_RIC_ADDR", a, 1);
}

static int open_be(const struct ric_codec *codec)
{
  ric_codec_use(codec);
  ric_factory_use(0);
  g_changed = 0;
  return B->open(&g_env, &g_ctx);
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

static void guidance(struct chs_guidance *g, uint16_t man, uint8_t dir, uint32_t dist, const char *road)
{
  memset(g, 0, sizeof *g);
  g->state = CHS_NAV_ACTIVE;
  g->maneuver = man;
  g->direction = dir;
  g->distance_m = dist;
  g->raw_type = 0xFFFF;
  g->index = 1;
  snprintf(g->road, sizeof g->road, "%s", road);
}

/* ---- golden bytes of the session calls ---- */
static unsigned golden_string(uint8_t *o, const char *ascii)
{
  unsigned n = 0, i, len = (unsigned)strlen(ascii);
  uint32_t l = 2 + 2 * len + 2;
  o[n++] = (uint8_t)(l >> 24); o[n++] = (uint8_t)(l >> 16); o[n++] = (uint8_t)(l >> 8); o[n++] = (uint8_t)l;
  o[n++] = 0xFE; o[n++] = 0xFF;
  for (i = 0; i < len; i++) { o[n++] = 0; o[n++] = (uint8_t)ascii[i]; }
  o[n++] = 0; o[n++] = 0;
  return n;
}

static void test_golden_frames(void)
{
  uint8_t pl[256], fr[300], exp[300];
  unsigned n, k = 0;
  /* ric_create: three strings, then 3, 3, 1 */
  k += golden_string(exp + 16 + k, "BMW.IC.Guidance");
  k += golden_string(exp + 16 + k, "ICGuidanceControl");
  k += golden_string(exp + 16 + k, "");
  memcpy(exp + 16 + k, "\0\0\0\3\0\0\0\3\0\0\0\1", 12); k += 12;
  CHECK(k == 100);
  memcpy(exp, "\xB0\x06\x00\x01\x00\x00\x00\x6C\x43\x48\x00\x07\x01\x01\x00\x00", 16);
  n = ric_pl_create(pl, sizeof pl, 0);
  CHECK(n == 100);
  n = ric_frame(fr, sizeof fr, RIC_M_CREATE, 7, RIC_T_REQUEST, pl, n);
  CHECK(n == 116 && memcmp(fr, exp, 116) == 0);
  /* ric_initialize(0xC8) */
  n = ric_pl_handle(pl, sizeof pl, 0xC8);
  n = ric_frame(fr, sizeof fr, RIC_M_INITIALIZE, 0x1234, RIC_T_REQUEST, pl, n);
  CHECK(n == 20 && memcmp(fr, "\xB0\x06\x00\x04\x00\x00\x00\x0C\x43\x48\x12\x34\x01\x01\x00\x00\x00\x00\x00\xC8", 20) == 0);
  /* frame in place (payload already behind the header) */
  memset(fr, 0, sizeof fr);
  memcpy(fr + 16, "\0\0\0\xC8", 4);
  n = ric_frame(fr, sizeof fr, RIC_M_DISPOSE, 1, RIC_T_REQUEST, fr + 16, 4);
  CHECK(n == 20 && fr[3] == 0x07 && fr[19] == 0xC8);
  CHECK(ric_frame(fr, 19, RIC_M_DISPOSE, 1, RIC_T_REQUEST, pl, 4) == 0);
}

static void test_strings(void)
{
  uint8_t o[64];
  unsigned n;
  n = ric_string(o, sizeof o, "a\xC3\xA4\xF0\x9F\x98\x80", 64); /* a, U+00E4, U+1F600 */
  CHECK(n == 4 + 2 + 2 + 2 + 4 + 2);
  CHECK(memcmp(o, "\0\0\0\x0C\xFE\xFF\x00\x61\x00\xE4\xD8\x3D\xDE\x00\0\0", 16) == 0);
  n = ric_string(o, sizeof o, "\xFF", 64);
  CHECK(n == 10 && o[6] == 0xFF && o[7] == 0xFD);
  n = ric_string(o, sizeof o, "abcdef", 3);
  CHECK(n == 4 + 2 + 6 + 2);
  CHECK(ric_string(o, 7, "", 64) == 0);
}

static void test_addr_and_tenths(void)
{
  uint32_t ip; uint16_t port; int ok;
  CHECK(ric_parse_addr("160.48.199.96:30502", &ip, &port) == 0 && ip == 0xA030C760u && port == 30502);
  CHECK(ric_parse_addr("1.2.3:4", &ip, &port) != 0);
  CHECK(ric_parse_addr("1.2.3.256:4", &ip, &port) != 0);
  CHECK(ric_parse_addr("1.2.3.4:", &ip, &port) != 0);
  CHECK(ric_parse_tenths("1.4", &ok) == 14 && ok);
  CHECK(ric_parse_tenths("0,25", &ok) == 2 && ok);
  CHECK(ric_parse_tenths("350", &ok) == 3500 && ok);
  CHECK(ric_parse_tenths(" 12 km", &ok) == 120 && ok);
  ric_parse_tenths("km", &ok); CHECK(!ok);
}

/* stream reassembly: every split of two messages and a cookie gives the same messages */
static void test_reassembly(void)
{
  static struct ric_rx rx;
  uint8_t s[200], pl[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
  unsigned n = 0, cut, got, room, i;
  struct ric_msg m;
  n += ric_frame(s + n, sizeof s - n, 0x0004, 1, RIC_T_RESPONSE, pl, 8);
  memcpy(s + n, "\xFF\xFF\x80\x00\x00\x00\x00\x08\xDE\xAD\xBE\xEF\x01\x01\x02\x00", 16); n += 16;
  n += ric_frame(s + n, sizeof s - n, 0x0009, 2, RIC_T_RESPONSE, pl, 3);
  for (cut = 1; cut <= 7; cut++) {
    unsigned off = 0;
    ric_rx_reset(&rx);
    got = 0;
    while (off < n) {
      unsigned k = n - off < cut ? n - off : cut;
      uint8_t *p = ric_rx_space(&rx, &room);
      memcpy(p, s + off, k);
      ric_rx_commit(&rx, k);
      off += k;
      while (ric_rx_next(&rx, &m)) {
        got++;
        if (got == 1) CHECK(m.session == 1 && m.len == 8 && m.payload[7] == 8 && m.method == 4);
        if (got == 2) CHECK(m.session == 2 && m.len == 3 && m.method == 9);
      }
    }
    CHECK(got == 2 && rx.cookies == 1 && !rx.bad);
  }
  /* a message longer than the buffer is cut and the rest dropped; the next one is whole */
  {
    static uint8_t big[RIC_RX_MAX + 300];
    unsigned bn, off = 0;
    memset(big, 0x5A, sizeof big);
    bn = ric_frame(big, sizeof big, 0x0001, 3, RIC_T_RESPONSE, big + RIC_HDR, RIC_RX_MAX + 100);
    ric_rx_reset(&rx);
    got = 0;
    for (i = 0; i < 2; i++) {
      const uint8_t *src = i ? s : big;
      unsigned sn = i ? 36 : bn;
      off = 0;
      while (off < sn) {
        uint8_t *p = ric_rx_space(&rx, &room);
        unsigned k = sn - off < 100 ? sn - off : 100;
        if (k > room) k = room;
        memcpy(p, src + off, k);
        ric_rx_commit(&rx, k);
        off += k;
        while (ric_rx_next(&rx, &m)) {
          got++;
          if (got == 1) CHECK(m.method == 1 && m.full_len == RIC_RX_MAX + 100 && m.len == RIC_RX_MAX - RIC_HDR);
          if (got == 2) CHECK(m.method == 4 && m.len == 8);
        }
      }
    }
    CHECK(got == 2);
  }
  /* garbage length */
  ric_rx_reset(&rx);
  {
    uint8_t *p = ric_rx_space(&rx, &room);
    memcpy(p, "\xB0\x06\x00\x01\x00\x00\x00\x02\0\0\0\0\0\0\0\0", 16);
    ric_rx_commit(&rx, 16);
    CHECK(!ric_rx_next(&rx, &m) && rx.bad);
  }
}

/* the mapping of the neutral maneuver to classes */
static void test_classes(void)
{
  struct { uint16_t man; uint8_t dir, sharp, side; int16_t angle; uint8_t cls; } t[] = {
    { CHS_MAN_DEPART, 0, 0, 0, 0, RIC_MC_DEPART },
    { CHS_MAN_CONTINUE, 0, 0, 0, 0, RIC_MC_STRAIGHT },
    { CHS_MAN_TURN, CHS_DIR_LEFT, 0, 0, -90, RIC_MC_TURN_LEFT },
    { CHS_MAN_TURN, CHS_DIR_RIGHT, 0, 0, 90, RIC_MC_TURN_RIGHT },
    { CHS_MAN_TURN, 0, 0, 0, 90, RIC_MC_TURN_RIGHT },
    { CHS_MAN_TURN, CHS_DIR_LEFT, CHS_SHARP_SLIGHT, 0, -30, RIC_MC_SLIGHT_LEFT },
    { CHS_MAN_TURN, CHS_DIR_RIGHT, CHS_SHARP_SLIGHT, 0, 30, RIC_MC_SLIGHT_RIGHT },
    { CHS_MAN_TURN, CHS_DIR_LEFT, CHS_SHARP_SHARP, 0, -150, RIC_MC_SHARP_LEFT },
    { CHS_MAN_TURN, CHS_DIR_RIGHT, CHS_SHARP_SHARP, 0, 150, RIC_MC_SHARP_RIGHT },
    { CHS_MAN_TURN, 0, 0, 0, 0, RIC_MC_STRAIGHT },
    { CHS_MAN_UTURN, 0, 0, 0, 180, RIC_MC_UTURN_RIGHT },
    { CHS_MAN_UTURN, 0, 0, 0, 0, RIC_MC_UTURN_LEFT },
    { CHS_MAN_UTURN, 0, 0, 1, 0, RIC_MC_UTURN_RIGHT },
    { CHS_MAN_KEEP, CHS_DIR_LEFT, 0, 0, 0, RIC_MC_KEEP_LEFT },
    { CHS_MAN_KEEP, CHS_DIR_RIGHT, 0, 0, 0, RIC_MC_KEEP_RIGHT },
    { CHS_MAN_MERGE, 0, 0, 0, 0, RIC_MC_MERGE },
    { CHS_MAN_MERGE, CHS_DIR_LEFT, 0, 0, 0, RIC_MC_MERGE_LEFT },
    { CHS_MAN_RAMP_ON, CHS_DIR_LEFT, 0, 0, 0, RIC_MC_RAMP_ON_LEFT },
    { CHS_MAN_RAMP_OFF, 0, 0, 0, 0, RIC_MC_RAMP_OFF_RIGHT },
    { CHS_MAN_RAMP_OFF, 0, 0, 1, 0, RIC_MC_RAMP_OFF_LEFT },
    { CHS_MAN_FORK, CHS_DIR_RIGHT, 0, 0, 0, RIC_MC_FORK_RIGHT },
    { CHS_MAN_ROUNDABOUT, 0, 0, 0, 90, RIC_MC_ROUNDABOUT_CCW },
    { CHS_MAN_ROUNDABOUT, 0, 0, 1, 90, RIC_MC_ROUNDABOUT_CW },
    { CHS_MAN_ROUNDABOUT_EXIT, 0, 0, 0, 0, RIC_MC_ROUNDABOUT_EXIT },
    { CHS_MAN_FERRY, 0, 0, 0, 0, RIC_MC_FERRY },
    { CHS_MAN_ARRIVE, 0, 0, 0, 0, RIC_MC_ARRIVE },
    { CHS_MAN_ARRIVE, CHS_DIR_RIGHT, 0, 0, 0, RIC_MC_ARRIVE_RIGHT },
    { CHS_MAN_NAME_CHANGE, 0, 0, 0, 0, RIC_MC_NAME_CHANGE },
    { CHS_MAN_NONE, 0, 0, 0, 0, RIC_MC_NONE },
  };
  unsigned i;
  for (i = 0; i < sizeof t / sizeof t[0]; i++) {
    struct chs_guidance g;
    guidance(&g, t[i].man, t[i].dir, 100, "x");
    g.sharpness = t[i].sharp;
    g.side = t[i].side;
    g.angle = t[i].angle;
    if (ric_class_of(&g) != t[i].cls) {
      fprintf(stderr, "  class of entry %u: %s, expected %s\n", i, ric_class_name(ric_class_of(&g)), ric_class_name(t[i].cls));
      CHECK(0);
    }
  }
}

/* distance from metres */
static void test_distance(void)
{
  struct chs_guidance g;
  struct ric_model m;
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 350, "x");
  ric_map(&g, &m); CHECK(m.dist_unit == CHS_UNIT_M && m.dist_tenths == 3500);
  g.distance_m = 1440;
  ric_map(&g, &m); CHECK(m.dist_unit == CHS_UNIT_KM && m.dist_tenths == 14);
  g.dist_unit = CHS_UNIT_MI; g.distance_m = 1609;
  ric_map(&g, &m); CHECK(m.dist_tenths == 10);
  g.dist_unit = CHS_UNIT_FT; g.distance_m = 100;
  ric_map(&g, &m); CHECK(m.dist_tenths == 3281);
  g.dist_unit = CHS_UNIT_KM; snprintf(g.dist_text, sizeof g.dist_text, "1.4");
  ric_map(&g, &m); CHECK(m.dist_tenths == 14 && m.dist_unit == CHS_UNIT_KM);
}

/* ---- against the fake cluster ---- */

static const struct fc_msg *after(int from, uint16_t method)
{
  int i;
  for (i = from; i < F.n; i++)
    if (F.msg[i].method == method) return &F.msg[i];
  return 0;
}

static void open_session(void)
{
  CHECK(fake_start(&F) == 0);
  set_addr(F.port);
  CHECK(open_be(&g_test_codec) == 0);
  CHECK(pump_until_state(RS_OPEN, 3000));
}

static void close_all(void)
{
  B->close(g_ctx);
  fake_stop(&F);
}

static void test_session_split(void)
{
  struct ric_stats s;
  const struct fc_msg *m;
  struct chs_caps caps;
  CHECK(fake_start(&F) == 0);
  F.split = 1;
  F.cookie = 1;
  set_addr(F.port);
  g_family[0] = 0;
  CHECK(open_be(&g_test_codec) == 0);
  CHECK(pump_until_state(RS_OPEN, 8000));
  ric_get_stats(&s);
  CHECK(s.have_handle && s.handle == 0xC8 && s.model_list_len == 488 && s.model_list[5] == 5);
  CHECK(s.cookies >= 2);
  m = fake_last(&F, RIC_M_CREATE);
  CHECK(m && m->len == 100 && m->service == 0xB006 && m->client == RIC_CLIENT_ID && m->iface == 1 && m->type == 0);
  m = fake_last(&F, RIC_M_INITIALIZE);
  CHECK(m && m->len == 4 && memcmp(m->pl, "\0\0\0\xC8", 4) == 0);
  CHECK(g_changed & CHS_CHG_CAPS);
  memset(&caps, 0, sizeof caps);
  B->caps(g_ctx, &caps);
  CHECK(strcmp(caps.family, "generic-someip") == 0);
  CHECK(caps.display[0].installed && caps.display[0].available && caps.display[0].source == CHS_SRC_GUESSED);
  CHECK(caps.display[0].area[CHS_AREA_GUIDANCE].available == CHS_KIND_GUIDANCE);
  CHECK(caps.display[0].area[CHS_AREA_MAP].installed == 0);
  CHECK(!caps.display[1].installed);
  close_all();
}

static void test_guidance_parts(void)
{
  struct chs_guidance g;
  const struct fc_msg *m;
  int from;
  uint8_t exp[64];
  unsigned n;
  open_session();
  /* first guidance: road, maneuver, lanes, distance */
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 300, "Main Street");
  g.angle = 90;
  g.n_lanes = 2;
  g.lanes[0].shapes = CHS_LANE_STRAIGHT; g.lanes[0].take = 0;
  g.lanes[1].shapes = CHS_LANE_STRAIGHT | CHS_LANE_RIGHT; g.lanes[1].take = CHS_LANE_RIGHT;
  from = F.n;
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g) == CHS_OK);
  pump(100);
  CHECK(F.n - from == 4);
  CHECK(F.msg[from].method == 0x000E && F.msg[from + 1].method == 0x000B && F.msg[from + 2].method == 0x0010 &&
        F.msg[from + 3].method == 0x000A);
  m = after(from, 0x000B);
  CHECK(m && m->len == 9 && memcmp(m->pl, "\0\0\0\xC8\x01\x04\x00\x00\x5A", 9) == 0); /* class turn-right = 4 */
  m = after(from, 0x000A);
  CHECK(m && m->len == 10 && memcmp(m->pl, "\0\0\0\xC8\0\0\x0B\xB8\0\x01", 10) == 0); /* 3000 tenths of m */
  m = after(from, 0x000E);
  n = 4; memcpy(exp, "\0\0\0\xC8", 4); n += golden_string(exp + 4, "Main Street");
  CHECK(m && m->len == n && memcmp(m->pl, exp, n) == 0);
  m = after(from, 0x0010);
  CHECK(m && m->len == 13 && memcmp(m->pl, "\0\0\0\xC8\x02\x80\x00\x00\x00\x82\x00\x02\x00", 13) == 0);
  /* distance update: only the distance */
  from = F.n;
  g.distance_m = 250;
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(100);
  CHECK(F.n - from == 1 && F.msg[from].method == 0x000A && memcmp(F.msg[from].pl + 4, "\0\0\x09\xC4", 4) == 0);
  /* the same again: nothing */
  from = F.n;
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(100);
  CHECK(F.n == from);
  /* new road and new maneuver: road + maneuver, no lanes (unchanged), no distance (unchanged) */
  g.index = 2; g.direction = CHS_DIR_LEFT; g.angle = -90; snprintf(g.road, sizeof g.road, "Oak Avenue");
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(100);
  CHECK(F.n - from == 2 && F.msg[from].method == 0x000E && F.msg[from + 1].method == 0x000B);
  CHECK(F.msg[from + 1].pl[5] == RIC_MC_TURN_LEFT);
  /* every class: its own code (test codec 0x100 + class), the unmapped one sends no maneuver */
  {
    static const uint16_t mans[] = { CHS_MAN_DEPART, CHS_MAN_CONTINUE, CHS_MAN_UTURN, CHS_MAN_KEEP, CHS_MAN_MERGE,
                                     CHS_MAN_RAMP_ON, CHS_MAN_RAMP_OFF, CHS_MAN_FORK, CHS_MAN_ROUNDABOUT,
                                     CHS_MAN_ROUNDABOUT_EXIT, CHS_MAN_ARRIVE, CHS_MAN_NAME_CHANGE, CHS_MAN_FERRY };
    unsigned i;
    for (i = 0; i < sizeof mans / sizeof mans[0]; i++) {
      uint8_t cls;
      guidance(&g, mans[i], CHS_DIR_RIGHT, 300, "Oak Avenue");
      g.index = 10 + i;
      g.exit_number = 3;
      cls = ric_class_of(&g);
      from = F.n;
      B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
      pump(60);
      m = after(from, 0x000B);
      if (mans[i] == CHS_MAN_FERRY) CHECK(m == 0);
      else CHECK(m && m->pl[4] == 0x01 && m->pl[5] == cls && m->pl[6] == 3);
    }
  }
  close_all();
}

static void test_cancel(void)
{
  struct chs_guidance g;
  struct ric_stats s;
  const struct fc_msg *m;
  int from;
  open_session();
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 300, "Main Street");
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  B->show_guidance(g_ctx, CHS_DISPLAY_HUD, &g); /* generic profile: the HUD is not served */
  pump(100);
  from = F.n;
  B->clear(g_ctx, CHS_DISPLAY_CLUSTER, CHS_AREA_SIDE); /* not ours: nothing */
  pump(50);
  CHECK(F.n == from);
  B->clear(g_ctx, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE);
  pump(100);
  m = after(from, RIC_M_DISPOSE);
  CHECK(F.n - from == 1 && m && m->len == 4 && memcmp(m->pl, "\0\0\0\xC8", 4) == 0);
  ric_get_stats(&s);
  CHECK(s.state == RS_CONNECTED && !s.shown);
  /* nothing more while nothing is wanted */
  from = F.n;
  pump(4000);
  CHECK(F.n == from);
  /* next guidance: the session again, then everything */
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(200);
  CHECK(after(from, RIC_M_CREATE) && after(from, RIC_M_INITIALIZE) && after(from, 0x000B) && after(from, 0x000A));
  /* inactive state = clear */
  from = F.n;
  g.state = CHS_NAV_INACTIVE;
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(100);
  CHECK(after(from, RIC_M_DISPOSE) != 0);
  close_all();
}

static void test_factory(void)
{
  struct chs_guidance g;
  struct ric_stats s;
  int from;
  open_session();
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 300, "Main Street");
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(100);
  /* BMW's navigation starts a route */
  g_changed = 0;
  factory_file("route\n");
  pump(400);
  CHECK(B->factory_active(g_ctx, CHS_DISPLAY_CLUSTER) == 1 && B->factory_active(g_ctx, CHS_DISPLAY_HUD) == 1);
  CHECK(g_changed & CHS_CHG_FACTORY);
  from = F.n;
  /* even if called: nothing goes out, not even the cancel */
  g.distance_m = 200;
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  B->clear(g_ctx, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE);
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(5000);
  CHECK(F.n == from);
  {
    struct chs_caps caps;
    memset(&caps, 0, sizeof caps);
    B->caps(g_ctx, &caps);
    CHECK(caps.display[0].factory == 1 && caps.display[0].area[0].available == 0);
  }
  /* route over: the core calls forget(), the session is set up again and everything resent */
  g_changed = 0;
  factory_file(0);
  pump(400);
  CHECK(B->factory_active(g_ctx, CHS_DISPLAY_CLUSTER) == 0 && (g_changed & CHS_CHG_FACTORY));
  B->forget(g_ctx, CHS_DISPLAY_CLUSTER);
  pump(300);
  CHECK(after(from, RIC_M_CREATE) && after(from, RIC_M_INITIALIZE) && after(from, 0x000E) && after(from, 0x000B));
  ric_get_stats(&s);
  CHECK(s.state == RS_OPEN && s.shown);
  close_all();
  /* factory at start: no session set-up at all */
  factory_file("cluster");
  CHECK(fake_start(&F) == 0);
  set_addr(F.port);
  CHECK(open_be(&g_test_codec) == 0);
  pump(5000);
  CHECK(F.accepted == 1 && F.n == 0);
  CHECK(B->factory_active(g_ctx, CHS_DISPLAY_CLUSTER) == 1 && B->factory_active(g_ctx, CHS_DISPLAY_HUD) == 0);
  factory_file(0);
  CHECK(pump_until_state(RS_OPEN, 4000));
  close_all();
}

static void test_reconnect(void)
{
  struct chs_guidance g;
  struct ric_stats s;
  int from;
  open_session();
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 300, "Main Street");
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(100);
  from = F.n;
  fake_drop(&F);
  pump(50);
  ric_get_stats(&s);
  CHECK(s.state == RS_IDLE && s.drops == 1);
  CHECK(pump_until_state(RS_OPEN, 3000));
  pump(100);
  CHECK(F.accepted == 2);
  CHECK(after(from, RIC_M_CREATE) && after(from, 0x000E) && after(from, 0x000B) && after(from, 0x000A));
  /* server gone for good: back-off grows, ticks stay short */
  fake_stop(&F);
  pump(60000);
  ric_get_stats(&s);
  CHECK(s.state == RS_IDLE || s.state == RS_CONNECTING);
  CHECK(s.connects == 2);
  /* unknown handle answer: set up again */
  B->close(g_ctx);
  open_session();
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(100);
  from = F.n;
  F.unknown_once = 1;
  g.distance_m = 100;
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(300);
  CHECK(after(from, RIC_M_CREATE) && after(from, 0x000B));
  ric_get_stats(&s);
  CHECK(s.state == RS_OPEN);
  close_all();
}

static void test_double_answers(void)
{
  struct ric_stats s;
  struct chs_caps caps;
  struct chs_guidance g;
  CHECK(fake_start(&F) == 0);
  F.twice = 1;
  set_addr(F.port);
  g_family[0] = 0;
  CHECK(open_be(&g_test_codec) == 0);
  CHECK(pump_until_state(RS_OPEN, 3000));
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 300, "Main Street");
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(500);
  g.distance_m = 200;
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(500);
  ric_get_stats(&s);
  CHECK(s.state == RS_OPEN && s.doubles >= 6 && s.errors == 0 && s.drops == 0);
  CHECK(fake_count(&F, RIC_M_CREATE) == 1 && fake_count(&F, RIC_M_INITIALIZE) == 1);
  memset(&caps, 0, sizeof caps);
  B->caps(g_ctx, &caps);
  CHECK(strcmp(caps.family, "supra-mid") == 0 && caps.display[0].source == CHS_SRC_MEASURED);
  CHECK(!caps.display[1].installed); /* Supra: guidance stays in the cluster */
  close_all();
  /* with the family set by the user, the profile stays */
  CHECK(fake_start(&F) == 0);
  F.twice = 1;
  set_addr(F.port);
  snprintf(g_family, sizeof g_family, "g30-mid");
  CHECK(open_be(&g_test_codec) == 0);
  CHECK(pump_until_state(RS_OPEN, 3000));
  pump(200);
  memset(&caps, 0, sizeof caps);
  B->caps(g_ctx, &caps);
  CHECK(strcmp(caps.family, "g30-mid") == 0 && caps.display[0].source == CHS_SRC_PROFILE && caps.display[1].installed);
  close_all();
  g_family[0] = 0;
}

static double wall_ms(void)
{
  struct timeval tv;
  gettimeofday(&tv, 0);
  return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0;
}

/* "A tick never blocks": a tick that waited on a socket would take a time-out (seconds) every time it tried, so a few ticks that
 * the scheduler of a loaded machine delayed past 20 ms (at most 2 in 100) are not blocking; none may take half a second. */
static double g_worst; static int g_nticks, g_nslow;
static void tick_timed(void)
{
  double t = wall_ms();
  B->tick(g_ctx);
  t = wall_ms() - t;
  if (t > g_worst) g_worst = t;
  g_nticks++;
  if (t >= 20.0) g_nslow++;
}
static int ticks_short(void) { return g_nslow * 50 <= g_nticks && g_worst < 500.0 * chs_test_slack(); }
static void ticks_reset(void) { g_worst = 0; g_nticks = g_nslow = 0; }

static void test_nonblocking(void)
{
  int i, from;
  struct ric_stats s;
  /* absent: a port nobody listens on */
  CHECK(fake_start(&F) == 0);
  set_addr(F.port);
  fake_stop(&F);
  CHECK(open_be(&g_test_codec) == 0);
  ticks_reset();
  for (i = 0; i < 2000; i++) {
    g_now += 50;
    tick_timed();
  }
  CHECK(ticks_short());
  B->close(g_ctx);
  /* an address that never answers (TEST-NET-1, RFC 5737): connect stays in progress, then times out */
  setenv("CHS_RIC_ADDR", "192.0.2.1:30502", 1);
  CHECK(open_be(&g_test_codec) == 0);
  ticks_reset();
  for (i = 0; i < 200; i++) {
    g_now += 50;
    tick_timed();
  }
  CHECK(ticks_short());
  ric_get_stats(&s);
  CHECK(s.connects == 0);
  B->close(g_ctx);
  /* silent cluster: accepts, never answers; create repeated every 3 s, ticks short */
  CHECK(fake_start(&F) == 0);
  F.silent = 1;
  set_addr(F.port);
  CHECK(open_be(&g_test_codec) == 0);
  ticks_reset();
  for (i = 0; i < 400; i++) {
    g_now += 50;
    tick_timed();
    fake_step(&F);
    usleep(100);
  }
  for (i = 0; i < 20; i++) { usleep(500); fake_step(&F); }
  CHECK(ticks_short());
  from = fake_count(&F, RIC_M_CREATE);
  if (from < 6 || from > 8) fprintf(stderr, "  creates: %d\n", from);
  CHECK(from >= 6 && from <= 8); /* 20 s / 3 s */
  ric_get_stats(&s);
  CHECK(s.state == RS_CREATE);
  close_all();
}

/* a codec that cannot build guidance (complete = 0, every part refused, cancel by ric_dispose) */
static int incomplete_build(const struct ric_codec *c, uint8_t part, unsigned k, const struct ric_model *m, uint32_t handle,
                            uint8_t *out, unsigned cap, uint16_t *method)
{
  (void)c; (void)k; (void)m; (void)handle; (void)out; (void)cap; (void)method;
  return part == RIC_PART_CANCEL ? 0 : -1;
}
static const struct ric_codec g_incomplete = {
  "incomplete", 0, { 0, 0, 0 }, { 0 }, { 0 }, { 0 }, incomplete_build,
};

static void test_doc_codec_and_families(void)
{
  struct chs_caps caps;
  struct chs_guidance g;
  struct chs_bitmap_info bi;
  struct chs_area_info ai;
  struct ric_stats s;
  /* a codec that cannot build guidance: session works, guidance is refused and not available */
  CHECK(fake_start(&F) == 0);
  set_addr(F.port);
  CHECK(open_be(&g_incomplete) == 0);
  CHECK(pump_until_state(RS_OPEN, 3000));
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 300, "Main Street");
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g) == CHS_E_UNSUPPORTED);
  memset(&caps, 0, sizeof caps);
  B->caps(g_ctx, &caps);
  CHECK(caps.display[0].installed && caps.display[0].area[0].installed == CHS_KIND_GUIDANCE &&
        caps.display[0].area[0].allowed == CHS_KIND_GUIDANCE && caps.display[0].area[0].available == 0);
  CHECK(B->bitmap_probe(g_ctx, 0, CHS_AREA_MAP, &bi) == 1 && !bi.supported);
  CHECK(B->show_drawing == 0); /* the cluster draws guidance itself: no drawings here */
  CHECK(B->show_bitmap(g_ctx, 0, CHS_AREA_MAP, 0, 0) == CHS_E_UNSUPPORTED);
  CHECK(B->video_start(g_ctx, 0, CHS_AREA_MAP, 0) == CHS_E_UNSUPPORTED);
  CHECK(B->area_info(g_ctx, 0, CHS_AREA_GUIDANCE, &ai) == CHS_OK && ai.installed == CHS_KIND_GUIDANCE && ai.available == 0);
  /* marker for tools/ric_clear */
  B->leave_marker(g_ctx);
  {
    char p[300], buf[64] = { 0 };
    FILE *f;
    snprintf(p, sizeof p, "%s/%s", g_dir, RIC_MARKER_NAME);
    f = fopen(p, "r");
    CHECK(f != 0);
    if (f) {
      fgets(buf, sizeof buf, f);
      fclose(f);
      CHECK(strcmp(buf, "ric 127.0.0.1 ") < 0 || strncmp(buf, "ric 127.0.0.1 ", 14) == 0);
      CHECK(strstr(buf, " 200\n") != 0);
    }
  }
  ric_get_stats(&s);
  CHECK(s.sent == 2); /* create + initialize, nothing else */
  close_all();
  /* families from the switch */
  snprintf(g_family, sizeof g_family, "mini-f5x-hud");
  CHECK(open_be(0) < 0);
  snprintf(g_family, sizeof g_family, "g30-high");
  CHECK(fake_start(&F) == 0);
  set_addr(F.port);
  CHECK(open_be(&g_test_codec) == 0);
  CHECK(pump_until_state(RS_OPEN, 3000));
  memset(&caps, 0, sizeof caps);
  B->caps(g_ctx, &caps);
  CHECK(caps.display[0].either_or && caps.display[1].either_or && caps.display[0].width == 1920);
  CHECK(B->navi_here(g_ctx, CHS_DISPLAY_CLUSTER) == 1 && B->navi_here(g_ctx, CHS_DISPLAY_HUD) == 0);
  CHECK(caps.display[0].area[CHS_AREA_MAP].installed == 0); /* MAP is the picture-in-picture back end's */
  close_all();
  snprintf(g_family, sizeof g_family, "rr-bo");
  CHECK(fake_start(&F) == 0);
  set_addr(F.port);
  CHECK(open_be(&g_test_codec) == 0);
  CHECK(pump_until_state(RS_OPEN, 3000));
  memset(&caps, 0, sizeof caps);
  B->caps(g_ctx, &caps);
  CHECK(!caps.display[0].installed && caps.display[1].installed && caps.display[1].available);
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 300, "Main Street");
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g) == CHS_E_UNSUPPORTED);
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_HUD, &g) == CHS_OK);
  CHECK(B->navi_here(g_ctx, CHS_DISPLAY_HUD) == 1);
  close_all();
  g_family[0] = 0;
}


/* ---- the firmware codec: golden payloads of docs/RIC_MODELS.md section 7 (a left turn in 250 m into
 * "Main Street", handle 0xC8), the fake cluster's firmware-like checks, the back end end to end ---- */
static unsigned unhex(uint8_t *o, const char *h)
{
  unsigned n = 0;
  while (h[0] && h[1]) {
    unsigned v;
    sscanf(h, "%2x", &v);
    o[n++] = (uint8_t)v;
    h += 2;
  }
  return n;
}

static const char *const g_gold[] = {
  /* ROAD: 0003 text, 000E coming road list */
  "000000c803000000030000002500000004030000000300000000001afeff004d00610069006e00200053007400720065006500740000",
  "000000c827000000280000001500000002270000002800000000000a00000004030000000000",
  /* MANEUVER: 000A distance, 000A thresholds, 000A description, 0009 CCP, 0009 list state */
  "000000c81d0000001d00000029000000041d0000001d000000000000000000000000000000000afeff003200350030000003406f400000000000",
  "000000c822000000220000002a00000005220000002240c388000000000040b3880000000000408f40000000000040690000000000000000000000",
  "000000c80f0000000f0000002d000000010f0000000f0100000000000000000000062700000022000000ffffffff1d000000000000000000000000000000",
  "000000c8110000001100000038000000011100000011406f400000000000000000000004feff0000000000000000000000000000000000000000000000000000000000000000000000",
  "000000c821000000210000002a0000000221000000210f000000000000010200000000000000000000000000000000000000000000000000000000",
  /* CANCEL: 0009 list state, guidance state 0 */
  "000000c821000000210000002a000000022100000021ffffffff000000010000000000000000000000000000000000000000000000000000000000",
};
static const uint16_t g_gold_method[] = { 0x0003, 0x000E, 0x000A, 0x000A, 0x000A, 0x0009, 0x0009, 0x0009 };

static void test_fw_codec(void)
{
  static const uint8_t parts[] = { RIC_PART_ROAD, RIC_PART_MANEUVER, RIC_PART_CANCEL };
  struct chs_guidance g;
  struct ric_model m;
  struct fc_view v;
  struct fake_cluster *fk = &F;
  uint8_t out[600], exp[600];
  unsigned p, k, gi = 0, n;
  int len;
  uint16_t method;

  guidance(&g, CHS_MAN_TURN, CHS_DIR_LEFT, 250, "Main Street");
  ric_map(&g, &m);
  CHECK(m.mclass == RIC_MC_TURN_LEFT && m.dist_unit == CHS_UNIT_M && m.dist_tenths == 2500);
  CHECK(ric_codec_fw.complete && ric_codec_fw.man_code[RIC_MC_TURN_LEFT] == 6 && ric_codec_fw.unit_code[CHS_UNIT_M] == 3);
  memset(fk, 0, sizeof *fk);
  fk->handle = 0xC8;
  for (p = 0; p < sizeof parts; p++) {
    for (k = 0; k < 16; k++) {
      method = 0;
      len = ric_codec_fw.build(&ric_codec_fw, parts[p], k, &m, 0xC8, out, sizeof out, &method);
      CHECK(len >= 0);
      if (len <= 0) break;
      CHECK(gi < sizeof g_gold / sizeof g_gold[0]);
      if (gi >= sizeof g_gold / sizeof g_gold[0]) break;
      n = unhex(exp, g_gold[gi]);
      CHECK(method == g_gold_method[gi] && (unsigned)len == n && memcmp(out, exp, n) == 0);
      if (!((unsigned)len == n && memcmp(out, exp, n) == 0)) fprintf(stderr, "  golden payload %u differs\n", gi);
      CHECK(fake_validate(fk, method, out, (unsigned)len) == 0);
      gi++;
      if (parts[p] == RIC_PART_MANEUVER && k == 4) {
        fake_view(fk, &v);
        CHECK(v.shown && v.arrow == 6 && v.unit == 3 && strcmp(v.dist, "250") == 0 && strcmp(v.road, "Main Street") == 0);
        CHECK(v.gstate == 2 && v.ccp_m == 250);
      }
    }
  }
  CHECK(gi == sizeof g_gold / sizeof g_gold[0]);
  fake_view(fk, &v);
  CHECK(!v.shown && v.gstate == 0);

  /* the distance part alone: distance + CCP; tenths shown with one decimal */
  g.distance_m = 1400;
  ric_map(&g, &m);
  CHECK(m.dist_unit == CHS_UNIT_KM && m.dist_tenths == 14);
  len = ric_codec_fw.build(&ric_codec_fw, RIC_PART_DISTANCE, 0, &m, 0xC8, out, sizeof out, &method);
  CHECK(len > 0 && method == 0x000A && fake_validate(fk, method, out, (unsigned)len) == 0 && strcmp(fk->dist_txt, "1.4") == 0);
  CHECK(fk->dist_unit == 0); /* km */
  len = ric_codec_fw.build(&ric_codec_fw, RIC_PART_DISTANCE, 1, &m, 0xC8, out, sizeof out, &method);
  CHECK(len > 0 && method == 0x0009 && fake_validate(fk, method, out, (unsigned)len) == 0 && fk->ccp_m == 1400);
  CHECK(ric_codec_fw.build(&ric_codec_fw, RIC_PART_DISTANCE, 2, &m, 0xC8, out, sizeof out, &method) == 0);
  /* lanes: no codes derived, nothing sent; too small a buffer: refused */
  CHECK(ric_codec_fw.build(&ric_codec_fw, RIC_PART_LANES, 0, &m, 0xC8, out, sizeof out, &method) == 0);
  CHECK(ric_codec_fw.build(&ric_codec_fw, RIC_PART_MANEUVER, 2, &m, 0xC8, out, 20, &method) < 0);

  /* what the firmware refuses, the fake refuses with the same code */
  n = unhex(exp, g_gold[2]);
  CHECK(fake_validate(fk, 0x000A, exp, n - 1) == 0x09);              /* union longer than the message */
  exp[3] = 0xC9;
  CHECK(fake_validate(fk, 0x000A, exp, n) == 0x21);                  /* unknown handle */
  exp[3] = 0xC8;
  exp[16] = 5;
  CHECK(fake_validate(fk, 0x000A, exp, n) == 0x25);                  /* union member of another type */
  exp[16] = 4;
  exp[8] = 0x22;
  CHECK(fake_validate(fk, 0x000A, exp, n) == 0x25);
  exp[8] = 0x1d;
  CHECK(fake_validate(fk, 0x0009, exp, n) == 0x25);                  /* a type method 0009 does not take */
  n = unhex(exp, g_gold[3]);
  exp[4] = 0x1d;                                                     /* thresholds under the distance's id */
  CHECK(fake_validate(fk, 0x000A, exp, n) == 0x27);
  n = unhex(exp, g_gold[2]);
  exp[12] = 0x2a;                                                    /* member length 0x2a: one byte past the end */
  CHECK(fake_validate(fk, 0x000A, exp, n) == 0x09);

  /* the back end end to end with the default (firmware) codec against the validating fake */
  CHECK(fake_start(&F) == 0);
  F.validate = 1;
  set_addr(F.port);
  CHECK(open_be(0) == 0);
  CHECK(pump_until_state(RS_OPEN, 3000));
  guidance(&g, CHS_MAN_TURN, CHS_DIR_LEFT, 250, "Main Street");
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g) == CHS_OK);
  pump(200);
  fake_view(&F, &v);
  CHECK(F.bad == 0 && v.shown && v.arrow == 6 && strcmp(v.dist, "250") == 0 && strcmp(v.road, "Main Street") == 0);
  g.distance_m = 120;
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g) == CHS_OK);
  pump(200);
  fake_view(&F, &v);
  CHECK(F.bad == 0 && v.shown && strcmp(v.dist, "120") == 0 && v.ccp_m == 120);
  guidance(&g, CHS_MAN_ROUNDABOUT, 0, 300, "Ring Road");
  g.angle = 90;
  g.exit_number = 2;
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g) == CHS_OK);
  pump(200);
  fake_view(&F, &v);
  CHECK(F.bad == 0 && v.shown && v.arrow == 18 && strcmp(v.road, "Ring Road") == 0);
  B->clear(g_ctx, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE);
  pump(200);
  fake_view(&F, &v);
  CHECK(F.bad == 0 && !v.shown);
  /* no distance (CHS_DIST_NONE): the model says so, the maneuver goes out without a distance text or unit, the distance part
   * sends the CCP only; the fake takes it all */
  guidance(&g, CHS_MAN_TURN, CHS_DIR_LEFT, CHS_DIST_NONE, "Far Road");
  ric_map(&g, &m);
  CHECK(m.no_dist == 1 && m.dist_tenths == 0 && m.distance_m == CHS_DIST_NONE);
  {
    struct ric_model m2;
    guidance(&g, CHS_MAN_TURN, CHS_DIR_LEFT, 250, "Far Road");
    ric_map(&g, &m2);
    CHECK(m2.no_dist == 0 && (ric_model_diff(&m2, &m) & RIC_PART_DISTANCE) != 0);
    guidance(&g, CHS_MAN_TURN, CHS_DIR_LEFT, CHS_DIST_NONE, "Far Road");
  }
  for (k = 0; k < 16; k++) {
    len = ric_codec_fw.build(&ric_codec_fw, RIC_PART_DISTANCE, k, &m, 0xC8, out, sizeof out, &method);
    CHECK(len >= 0);
    if (len <= 0) break;
    CHECK(method != 0x000A); /* no distance text */
  }
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g) == CHS_OK);
  pump(200);
  fake_view(&F, &v);
  /* guiding (state 2) with the arrow and the road; the description names no distance model, so the fake shows no distance */
  CHECK(F.bad == 0 && v.gstate == 2 && v.arrow == 6 && v.dist[0] == 0 && strcmp(v.road, "Far Road") == 0);
  /* a distance again: shown */
  g.distance_m = 90;
  CHECK(B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g) == CHS_OK);
  pump(200);
  fake_view(&F, &v);
  CHECK(F.bad == 0 && v.shown && strcmp(v.dist, "90") == 0);
  close_all();
}

/* tools/ric_clear: the service died with guidance shown; the helper ends it from the marker */
static void test_clear_tool(void)
{
  const char *bin = getenv("RIC_CLEAR_BIN");
  struct chs_guidance g;
  int from, st = 0, i;
  pid_t pid;
  char p[300];
  if (!bin) return;
  open_session();
  B->leave_marker(g_ctx);
  guidance(&g, CHS_MAN_TURN, CHS_DIR_RIGHT, 300, "Main Street");
  B->show_guidance(g_ctx, CHS_DISPLAY_CLUSTER, &g);
  pump(100);
  /* the service "dies": its connection goes, the marker stays */
  fake_drop(&F);
  from = F.n;
  pid = fork();
  if (pid == 0) { execl(bin, bin, (char *)0); _exit(127); }
  for (i = 0; i < 5000 * chs_test_slack(); i++) {
    fake_step(&F);
    if (waitpid(pid, &st, WNOHANG) == pid) break;
    usleep(1000);
  }
  CHECK(i < 5000 * chs_test_slack() && WIFEXITED(st) && WEXITSTATUS(st) == 0);
  CHECK(after(from, RIC_M_CREATE) != 0);
  {
    const struct fc_msg *m = after(from, RIC_M_DISPOSE);
    CHECK(m && m->len == 4 && memcmp(m->pl, "\0\0\0\xC8", 4) == 0);
  }
  snprintf(p, sizeof p, "%s/%s", g_dir, RIC_MARKER_NAME);
  CHECK(access(p, F_OK) != 0);
  /* with BMW's navigation guiding: nothing at all */
  {
    FILE *f = fopen(p, "w");
    fputs("ric 127.0.0.1 1 200\n", f);
    fclose(f);
  }
  factory_file("both");
  from = F.n;
  pid = fork();
  if (pid == 0) { execl(bin, bin, (char *)0); _exit(127); }
  waitpid(pid, &st, 0);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0 && F.n == from && access(p, F_OK) == 0);
  factory_file(0);
  unlink(p);
  B->close(g_ctx);
  fake_stop(&F);
}

/* Port candidates (ric.h RIC_ALT_PORT): nothing on the first port, the cluster on the second; the port that stood is kept */
static void test_port_candidates(void)
{
  struct fake_cluster dead;
  struct ric_stats s;
  char a[80];
  uint16_t pl[4];
  CHECK(ric_parse_ports("30502 32502", pl) == 2 && pl[0] == 30502 && pl[1] == 32502);
  CHECK(ric_parse_ports("30502,32502\n", pl) == 2);
  CHECK(ric_parse_ports("1 2 3 4", pl) == 4 && ric_parse_ports("1 2 3 4 5", pl) == 0);
  CHECK(ric_parse_ports("30502 x", pl) == 0 && ric_parse_ports("70000", pl) == 0 && ric_parse_ports("0", pl) == 0);
  CHECK(ric_parse_ports("", pl) == 0);
  memset(&dead, 0, sizeof dead);
  CHECK(fake_start(&dead) == 0);
  fake_stop(&dead);                  /* a port nobody listens on */
  CHECK(fake_start(&F) == 0);
  snprintf(a, sizeof a, "127.0.0.1:%u,%u", (unsigned)dead.port, (unsigned)F.port);
  setenv("CHS_RIC_ADDR", a, 1);
  CHECK(open_be(&g_test_codec) == 0);
  CHECK(pump_until_state(RS_OPEN, 12000));
  ric_get_stats(&s);
  CHECK(s.connects == 1 && F.accepted == 1);
  /* a drop after it stood: back on the same port, the dead one is not tried again */
  fake_drop(&F);
  pump(50);
  CHECK(pump_until_state(RS_OPEN, 3000));
  CHECK(F.accepted == 2);
  close_all();
}

int main(void)
{
  const char *tmp = getenv("TMPDIR");
  g_verbose = getenv("RIC_TEST_VERBOSE") != 0;
  signal(SIGPIPE, SIG_IGN);
  snprintf(g_dir, sizeof g_dir, "%s/chs-ric-test.%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
  mkdir(g_dir, 0700);
  setenv("CHS_SHM_DIR", g_dir, 1);
  test_codec_init();

  test_golden_frames();
  test_strings();
  test_addr_and_tenths();
  test_reassembly();
  test_classes();
  test_distance();
  test_session_split();
  test_guidance_parts();
  test_cancel();
  test_factory();
  test_reconnect();
  test_port_candidates();
  test_double_answers();
  test_nonblocking();
  test_doc_codec_and_families();
  test_fw_codec();
  test_clear_tool();

  factory_file(0);
  {
    char p[300];
    snprintf(p, sizeof p, "%s/%s", g_dir, RIC_MARKER_NAME);
    unlink(p);
  }
  rmdir(g_dir);
  printf("ric tests: %d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
