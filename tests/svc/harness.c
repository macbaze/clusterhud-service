#include "harness.h"
#include "../slack.h"
#include <poll.h>

int g_fail, g_checks;
uint32_t g_T = 100000;
uint32_t test_clock(void) { return g_T; }

/* ---- fake back end ------------------------------------------------------- */
char g_log[FK_LOG][200];
int g_nlog;
struct fake g_fk[4];
struct chs_profile g_profile;

static void rec(int be, const char *fmt, ...)
{
  va_list ap;
  int n;
  if (g_nlog >= FK_LOG) return;
  n = snprintf(g_log[g_nlog], sizeof g_log[0], "%d:", be);
  va_start(ap, fmt);
  vsnprintf(g_log[g_nlog] + n, sizeof g_log[0] - (size_t)n, fmt, ap);
  va_end(ap);
  g_nlog++;
}

int fk_count_from(int from, const char *needle)
{
  int i, n = 0;
  for (i = from; i < g_nlog; i++)
    if (strstr(g_log[i], needle)) n++;
  return n;
}
int fk_count(const char *needle) { return fk_count_from(0, needle); }
int fk_find_from(int from, const char *needle)
{
  int i;
  for (i = from; i < g_nlog; i++)
    if (strstr(g_log[i], needle)) return i;
  return -1;
}

void fk_display_all(int be, int d)
{
  struct chs_display_caps *dc = &g_fk[be].caps.display[d];
  int a;
  dc->installed = dc->allowed = dc->available = 1;
  dc->transport = CHS_TRANSPORT_MOST;
  dc->most_tx = 4;
  dc->source = CHS_SRC_PROFILE;
  dc->width = 480;
  dc->height = 240;
  for (a = 0; a < CHS_AREAS; a++) {
    dc->area[a].installed = dc->area[a].allowed = dc->area[a].available = 0x39; /* guidance, bitmap, video, drawing */
    dc->area[a].owner_level = 255;
  }
}

void fk_reset(void)
{
  memset(g_fk, 0, sizeof g_fk);
  memset(&g_profile, 0, sizeof g_profile);
  g_nlog = 0;
  g_fk[0].present = 1;
  strcpy(g_fk[0].caps.family, "fake-family");
  g_profile.display[CHS_DISPLAY_HUD].near_m_div10 = 20; /* 200 m */
  g_profile.display[CHS_DISPLAY_CLUSTER].near_m_div10 = 0;
}

static int fk_open(int i, const struct chs_env *env, void **ctx)
{
  if (!g_fk[i].present) return -1;
  g_fk[i].env = env;
  g_fk[i].opened++;
  *ctx = &g_fk[i];
  return 0;
}
static int open0(const struct chs_env *e, void **c) { return fk_open(0, e, c); }
static int open1(const struct chs_env *e, void **c) { return fk_open(1, e, c); }
static int idx(void *ctx) { return (int)((struct fake *)ctx - g_fk); }

static void f_close(void *ctx) { g_fk[idx(ctx)].closed++; }
static void f_tick(void *ctx) { g_fk[idx(ctx)].ticks++; }
static void f_caps(void *ctx, struct chs_caps *out)
{
  struct fake *f = ctx;
  unsigned d;
  for (d = 0; d < CHS_DISPLAYS; d++)
    if (f->caps.display[d].installed) out->display[d] = f->caps.display[d];
  memcpy(out->family, f->caps.family, sizeof out->family);
  out->night = f->caps.night ? f->caps.night : 255;
}
static const struct chs_profile *f_profile(void *ctx)
{
  (void)ctx;
  return &g_profile;
}
int g_fk_textonly; /* 1: areas report 0 x 0 (text lines only) */
static int f_area_info(void *ctx, uint8_t d, uint8_t a, struct chs_area_info *out)
{
  (void)ctx;
  out->installed = 0x39;
  out->width = (uint16_t)(100 + d * 10 + a);
  out->height = 60;
  if (g_fk_textonly) out->width = out->height = 0;
  out->text_slots = a == CHS_AREA_GUIDANCE ? 3 : 2;
  out->text_roles = a == CHS_AREA_GUIDANCE ? 0x07 : 0x18; /* ROAD, DISTANCE, UNIT / LINE1, LINE2 */
  out->bar = a == CHS_AREA_GUIDANCE;
  out->poly_flags = CHS_POLY_FILLED | CHS_POLY_CONCAVE;
  out->poly_points = FK_POINTS;
  out->poly_count = FK_POLYS;
  return 0;
}
static int f_probe(void *ctx, uint8_t d, uint8_t a, struct chs_bitmap_info *out)
{
  struct fake *f = ctx;
  (void)d; (void)a;
  out->supported = 1;
  out->nominal.h = 60;
  out->video = (uint8_t)f->probe_video;
  if (f->probe_measured) {
    out->nominal.w = 200;
    out->source = CHS_SRC_MEASURED;
    return 1;
  }
  out->nominal.w = 100;
  out->source = CHS_SRC_PROFILE;
  return f->probe_final;
}
static int f_factory(void *ctx, uint8_t d) { return ((struct fake *)ctx)->factory[d]; }
static int f_guid(void *ctx, uint8_t d, const struct chs_guidance *g)
{
  rec(idx(ctx), "show_guidance d=%u dist=%u road=%s", d, (unsigned)g->distance_m, g->road);
  return ((struct fake *)ctx)->rc_guidance;
}
static int f_drawing(void *ctx, uint8_t d, uint8_t a, const struct chs_drawing *dr, struct chs_limit *lim)
{
  struct fake *f = ctx;
  char texts[200] = "";
  unsigned i;
  for (i = 0; i < dr->n_text; i++) {
    char one[120];
    snprintf(one, sizeof one, "%s%u=%s", i ? "," : "", dr->text[i].role, dr->text[i].text);
    strncat(texts, one, sizeof texts - strlen(texts) - 1);
  }
  rec(idx(ctx), "show_drawing d=%u a=%u polys=%u pts=%u bar=%u urgent=%u texts=%s", d, a, dr->n_poly, dr->n_pt, dr->bar,
      dr->urgent, texts);
  if (f->rc_drawing) *lim = f->lim_drawing;
  return f->rc_drawing;
}
static int f_bitmap(void *ctx, uint8_t d, uint8_t a, const struct chs_picture *p, struct chs_limit *lim)
{
  struct fake *f = ctx;
  rec(idx(ctx), "show_bitmap d=%u a=%u %ux%u x=%d y=%d px=%08x fl=%u col=%u", d, a, p->w, p->h, p->x, p->y, p->argb[0], p->flags,
      (unsigned)p->colours);
  if (f->rc_bitmap) *lim = f->lim_bitmap;
  return f->rc_bitmap;
}
static int f_vstart(void *ctx, uint8_t d, uint8_t a, const struct chs_video *v)
{
  rec(idx(ctx), "video_start d=%u a=%u codec=%u bytes=%u b0=%u", d, a, v->codec, v->bytes, ((const uint8_t *)v->data)[0]);
  return 0;
}
static int f_vpush(void *ctx, uint8_t d, uint8_t a, const struct chs_video *v)
{
  rec(idx(ctx), "video_push d=%u a=%u bytes=%u b0=%u", d, a, v->bytes, ((const uint8_t *)v->data)[0]);
  return 0;
}
static void f_vstop(void *ctx, uint8_t d, uint8_t a) { rec(idx(ctx), "video_stop d=%u a=%u", d, a); }
static int f_busy(void *ctx, uint8_t d, uint8_t a) { (void)d; (void)a; return ((struct fake *)ctx)->busy; }
static void f_clear(void *ctx, uint8_t d, uint8_t a) { rec(idx(ctx), "clear d=%u a=%u", d, a); }
static void f_forget(void *ctx, uint8_t d) { rec(idx(ctx), "forget d=%u", d); }
static void f_marker(void *ctx) { (void)ctx; }
static int f_navi(void *ctx, uint8_t d) { return ((struct fake *)ctx)->navi[d]; }
static void f_seen(void *ctx, const struct chs_seen *m)
{
  rec(idx(ctx), "seen %04x>%04x %02x/%02x fkt %03x op %x n %u full %u hash %08x d0 %02x", m->src, m->dst, m->fb, m->inst, m->fkt,
      m->op, m->n, (unsigned)m->full, (unsigned)m->hash, m->n ? m->d[0] : 0);
}

#define FAKE(nm, op, navi, vs, vp, vst, gd, dw) { nm, op, f_close, f_tick, f_caps, f_profile, f_area_info, f_probe, f_factory, gd, \
  dw, f_bitmap, vs, vp, vst, f_busy, f_clear, f_forget, navi, f_marker, f_seen }
static const struct chs_backend be0 = FAKE("fake0", open0, f_navi, f_vstart, f_vpush, f_vstop, f_guid, f_drawing);
/* navi_here may be NULL, and this back end has no video sink at all: video into its areas is shown as bitmaps */
static const struct chs_backend be1 = FAKE("fake1", open1, 0, 0, 0, 0, f_guid, f_drawing);
/* back ends 2 and 3 serve units that draw nothing of one kind: the core must never offer that kind (set .present, and leave
 * back ends 0 and 1 absent, to use them) */
static int open2(const struct chs_env *e, void **c) { return fk_open(2, e, c); }
static int open3(const struct chs_env *e, void **c) { return fk_open(3, e, c); }
static const struct chs_backend be2 = FAKE("fake2-data-less", open2, 0, 0, 0, 0, 0, f_drawing);       /* takes drawings only */
static const struct chs_backend be3 = FAKE("fake3-draws-nothing", open3, 0, 0, 0, 0, f_guid, 0);      /* takes guidance data only */
const struct chs_backend *const chs_backends[] = {&be0, &be1, &be2, &be3, 0};

/* profile stubs: the core does not call them, but a real back end would */
const struct chs_profile *chs_profile_find(const char *f) { (void)f; return &g_profile; }
const struct chs_profile *chs_profile_generic(uint8_t t) { (void)t; return &g_profile; }
unsigned chs_profile_count(void) { return 1; }
const struct chs_profile *chs_profile_at(unsigned i) { return i == 0 ? &g_profile : 0; }

/* ---- fake H.264 decoder ---- */
int g_h264_present, g_h264_units;
static struct chs_h264 *const k_h264 = (struct chs_h264 *)&g_h264_units; /* any non-NULL address */
static uint32_t g_h264_pix[100 * 60];
struct chs_h264 *chs_h264_open(void) { return g_h264_present ? k_h264 : 0; }
int chs_h264_decode(struct chs_h264 *d, const struct chs_video *unit, const uint8_t *data, struct chs_picture *out)
{
  (void)d;
  (void)unit;
  g_h264_units++;
  memset(g_h264_pix, 0, sizeof g_h264_pix);
  g_h264_pix[0] = (uint32_t)data[0] << 16;
  memset(out, 0, sizeof *out);
  out->w = 100;
  out->h = 60;
  out->argb = g_h264_pix;
  return 1;
}
void chs_h264_close(struct chs_h264 *d) { (void)d; }

/* ---- test arbiter: urgent, then user order, then most recent -------------- */
struct arb_claim g_claims[ARB_MAX_CLAIMS];
unsigned g_nclaims;
struct arb_env g_aenv;
struct arb_owner g_arb_force[CHS_DISPLAYS][CHS_AREAS];
int g_arb_force_on[CHS_DISPLAYS][CHS_AREAS];

const struct arb_claim *claim_of(const char *app, int d, int a)
{
  unsigned i;
  for (i = 0; i < g_nclaims; i++)
    if (!strcmp(g_claims[i].app, app) && g_claims[i].display == d && g_claims[i].area == a) return &g_claims[i];
  return 0;
}

static unsigned rank_of(const struct arb_env *e, const struct arb_claim *c)
{
  unsigned i;
  for (i = 0; i < ARB_ORDER_MAX && e->order[c->display][c->area][i][0]; i++)
    if (!strcmp(e->order[c->display][c->area][i], c->app)) return i;
  return ARB_ORDER_MAX;
}
static int app_off(const struct arb_env *e, const char *app)
{
  unsigned i;
  for (i = 0; i < ARB_ORDER_MAX; i++)
    if (e->off_app[i][0] && !strcmp(e->off_app[i], app)) return 1;
  return 0;
}

void arb_decide(const struct arb_claim *claims, unsigned n, const struct arb_env *env, struct arb_result *out)
{
  unsigned d, a, i;
  g_nclaims = n;
  memcpy(g_claims, claims, n * sizeof *claims);
  g_aenv = *env;
  memset(out, 0, sizeof *out);
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) {
      struct arb_owner *o = &out->owner[d][a];
      int best = -1;
      uint8_t bk = 0;
      o->level = 255;
      if (env->standalone || env->display[d].off) continue;
      if (env->display[d].factory) { o->level = 0; continue; }
      for (i = 0; i < n; i++) {
        const struct arb_claim *c = &claims[i], *b = best >= 0 ? &claims[best] : 0;
        uint8_t k;
        if (c->display != d || c->area != a || app_off(env, c->app)) continue;
        k = (uint8_t)(c->fresh & c->kinds & env->display[d].usable[a]);
        if (!k) continue;
        if (!b || c->urgent > b->urgent ||
            (c->urgent == b->urgent && (rank_of(env, c) < rank_of(env, b) ||
             (rank_of(env, c) == rank_of(env, b) && (int32_t)(c->active_since - b->active_since) > 0)))) {
          best = (int)i;
          bk = k;
        }
      }
      if (best >= 0) {
        o->session = claims[best].session;
        o->kinds = bk;
        o->level = 1;
      }
      if (g_arb_force_on[d][a]) *o = g_arb_force[d][a];
    }
}

/* ---- clients ---------------------------------------------------------------- */
char g_dir[256];
uint16_t g_port;
static uint32_t g_draw_frame[CHS_DISPLAYS][CHS_AREAS]; /* per display and area, over all clients: setup() starts them again */
static struct client *g_keep[4];

static uint16_t free_port(void)
{
  struct sockaddr_in sa;
  socklen_t l = sizeof sa;
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  uint16_t p;
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  bind(fd, (struct sockaddr *)&sa, sizeof sa);
  getsockname(fd, (struct sockaddr *)&sa, &l);
  p = ntohs(sa.sin_port);
  close(fd);
  return p;
}

void setup(void)
{
  g_fk_textonly = 0;
  char home[300], port[16];
  snprintf(g_dir, sizeof g_dir, "/tmp/chs-svc-test-XXXXXX");
  if (!mkdtemp(g_dir)) { perror("mkdtemp"); exit(2); }
  snprintf(home, sizeof home, "%s/home", g_dir);
  g_port = free_port();
  snprintf(port, sizeof port, "%u", g_port);
  setenv("CHS_SHM_DIR", g_dir, 1);
  setenv("CLUSTERHUD_HOME", home, 1);
  setenv("CHS_PORT", port, 1);
  fk_reset();
  memset(g_arb_force_on, 0, sizeof g_arb_force_on);
  g_h264_present = 0;
  g_h264_units = 0;
  g_T = 100000;
  memset(g_keep, 0, sizeof g_keep);
  memset(g_draw_frame, 0, sizeof g_draw_frame);
  chs_core_set_clock(test_clock);
}

void teardown(void)
{
  char cmd[320];
  chs_core_shutdown();
  snprintf(cmd, sizeof cmd, "rm -rf %s", g_dir);
  if (system(cmd)) {}
}

void cl_open(struct client *c, const char *app)
{
  struct sockaddr_in sa;
  memset(c, 0, sizeof *c);
  c->fd = socket(AF_INET, SOCK_DGRAM, 0);
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  bind(c->fd, (struct sockaddr *)&sa, sizeof sa);
  fcntl(c->fd, F_SETFL, O_NONBLOCK);
  snprintf(c->app, sizeof c->app, "%s", app);
}

void cl_close(struct client *c)
{
  if (c->fd >= 0) close(c->fd);
  c->fd = -1;
}

void cl_pump(struct client *c)
{
  for (;;) {
    uint8_t buf[CHS_MAX_DGRAM + 100];
    ssize_t n = recv(c->fd, buf, sizeof buf, 0);
    struct msg *m;
    if (n < (ssize_t)sizeof(struct chs_hdr)) return;
    if (c->nq == 256) { memmove(&c->q[0], &c->q[1], 255 * sizeof c->q[0]); c->nq--; }
    m = &c->q[c->nq++];
    memcpy(&m->h, buf, sizeof m->h);
    m->n = (int)n - (int)sizeof m->h;
    memcpy(m->pl, buf + sizeof m->h, (size_t)m->n);
  }
}

static int wait_fd(int fd, int ms)
{
  struct pollfd p;
  p.fd = fd;
  p.events = POLLIN;
  p.revents = 0;
  return poll(&p, 1, ms) > 0;
}

/* Loopback delivery is not instant on every system, and a loaded machine may keep this process off the CPU between the
 * service's send and our poll: wait for the first message (the wait ends as soon as it is there; only a test that expects
 * silence pays all of it, scaled by CHS_TEST_SLACK), then until the socket has been quiet for a moment. */
void cl_pump_wait(struct client *c, int first_ms)
{
  if (wait_fd(c->fd, first_ms * chs_test_slack())) {
    do cl_pump(c);
    while (wait_fd(c->fd, 2 * chs_test_slack()));
  } else {
    cl_pump(c);
  }
}

void pump(void) { chs_core_step(100); }

void cl_send_raw(struct client *c, const void *dg, unsigned n)
{
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons(g_port);
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  sendto(c->fd, dg, n, 0, (struct sockaddr *)&sa, sizeof sa);
  pump();
  cl_pump_wait(c, 30);
}

uint32_t cl_send_as(struct client *c, uint32_t session, uint16_t type, const void *pl, unsigned n)
{
  uint8_t buf[CHS_MAX_DGRAM];
  struct chs_hdr h;
  h.magic = CHS_MAGIC;
  h.version = CHS_WIRE_VERSION;
  h.type = type;
  h.session = session;
  h.seq = ++c->seq;
  memcpy(buf, &h, sizeof h);
  if (n) memcpy(buf + sizeof h, pl, n);
  cl_send_raw(c, buf, (unsigned)sizeof h + n);
  return h.seq;
}
uint32_t cl_send(struct client *c, uint16_t type, const void *pl, unsigned n)
{
  return cl_send_as(c, c->session, type, pl, n);
}

int cl_take(struct client *c, uint16_t type, struct msg *out)
{
  int i;
  cl_pump_wait(c, 3);
  for (i = 0; i < c->nq; i++)
    if (c->q[i].h.type == type) {
      if (out) *out = c->q[i];
      memmove(&c->q[i], &c->q[i + 1], (size_t)(c->nq - i - 1) * sizeof c->q[0]);
      c->nq--;
      return 1;
    }
  return 0;
}
int cl_take_ack(struct client *c, struct chs_m_ack *out)
{
  struct msg m;
  if (!cl_take(c, CHS_M_ACK, &m)) return 0;
  memcpy(out, m.pl, sizeof *out);
  return 1;
}
int cl_take_event(struct client *c, uint8_t evtype, struct chs_m_event *out)
{
  int i;
  cl_pump_wait(c, 3);
  for (i = 0; i < c->nq; i++)
    if (c->q[i].h.type == CHS_M_EVENT) {
      struct chs_m_event e;
      memcpy(&e, c->q[i].pl, sizeof e);
      if (e.ev.type != evtype) continue;
      if (out) *out = e;
      memmove(&c->q[i], &c->q[i + 1], (size_t)(c->nq - i - 1) * sizeof c->q[0]);
      c->nq--;
      return 1;
    }
  return 0;
}
int cl_has_event(struct client *c, uint8_t evtype)
{
  struct chs_m_event e;
  int r = cl_take_event(c, evtype, &e);
  return r;
}
void cl_clear(struct client *c) { c->nq = 0; }

int cl_hello(struct client *c, const char *app)
{
  struct chs_m_hello h;
  struct msg m;
  memset(&h, 0, sizeof h);
  snprintf(h.app, sizeof h.app, "%s", app);
  snprintf(c->app, sizeof c->app, "%s", app);
  h.abi = CHS_ABI;
  h.pid = (uint32_t)getpid();
  cl_send_as(c, 0, CHS_M_HELLO, &h, sizeof h);
  if (!cl_take(c, CHS_M_WELCOME, &m)) return 0;
  c->session = m.h.session;
  return 1;
}

int cl_ack(struct client *c, uint16_t type, const void *pl, unsigned n)
{
  struct chs_m_ack a;
  uint32_t seq = cl_send(c, type, pl, n);
  int i;
  for (i = 0; i < c->nq; i++)
    if (c->q[i].h.type == CHS_M_ACK && c->q[i].h.seq == seq) {
      memcpy(&a, c->q[i].pl, sizeof a);
      memmove(&c->q[i], &c->q[i + 1], (size_t)(c->nq - i - 1) * sizeof c->q[0]);
      c->nq--;
      return a.code;
    }
  return 99999;
}

int cl_claim(struct client *c, int d, int a, int kinds)
{
  struct chs_m_where w;
  memset(&w, 0, sizeof w);
  w.display = (uint8_t)d;
  w.area = (uint8_t)a;
  w.kinds = (uint8_t)kinds;
  return cl_ack(c, CHS_M_CLAIM, &w, sizeof w);
}

int cl_guidance(struct client *c, int state, uint32_t dist, const char *road)
{
  struct chs_guidance g;
  memset(&g, 0, sizeof g);
  g.state = (uint8_t)state;
  g.maneuver = CHS_MAN_TURN;
  g.direction = CHS_DIR_LEFT;
  g.distance_m = dist;
  snprintf(g.road, sizeof g.road, "%s", road);
  return cl_ack(c, CHS_M_GUIDANCE, &g, sizeof g);
}

int cl_pref_set(struct client *c, const char *key, const char *val)
{
  struct chs_m_pref p;
  memset(&p, 0, sizeof p);
  snprintf(p.key, sizeof p.key, "%s", key);
  snprintf(p.value, sizeof p.value, "%s", val);
  return cl_ack(c, CHS_M_PREF_SET, &p, sizeof p);
}

void keepalive(struct client *c)
{
  int i;
  for (i = 0; i < 4; i++)
    if (!g_keep[i]) { g_keep[i] = c; return; }
}

void step_ms(int ms)
{
  static int since_beat;
  while (ms > 0) {
    int dt = ms > 500 ? 500 : ms, i;
    g_T += (uint32_t)dt;
    ms -= dt;
    since_beat += dt;
    if (since_beat >= 1000) {
      since_beat = 0;
      for (i = 0; i < 4; i++)
        if (g_keep[i]) cl_send(g_keep[i], CHS_M_BEAT, 0, 0);
    }
    chs_core_step(0);
  }
  for (int i = 0; i < 4; i++)
    if (g_keep[i]) cl_pump_wait(g_keep[i], 3);
}

void shm_put(const struct client *c, int d, int a, uint32_t frame, const void *data, uint32_t bytes)
{
  shm_put_magic(c, d, a, frame, data, bytes, CHS_MAGIC);
}

void shm_put_magic(const struct client *c, int d, int a, uint32_t frame, const void *data, uint32_t bytes, uint32_t magic)
{
  char p[400];
  struct chs_shm_hdr h;
  FILE *f;
  snprintf(p, sizeof p, "%s/clusterhud-%08x-%d%d", g_dir, c->session, d, a);
  f = fopen(p, "wb");
  h.magic = magic;
  h.frame = frame;
  h.bytes = bytes;
  h.taken = 0;
  fwrite(&h, sizeof h, 1, f);
  fwrite(data, 1, bytes, f);
  fclose(f);
}

uint32_t shm_taken(const struct client *c, int d, int a)
{
  char p[400];
  struct chs_shm_hdr h;
  FILE *f;
  snprintf(p, sizeof p, "%s/clusterhud-%08x-%d%d", g_dir, c->session, d, a);
  f = fopen(p, "rb");
  if (!f) return 0xFFFFFFFFu;
  if (fread(&h, sizeof h, 1, f) != 1) h.taken = 0xFFFFFFFEu;
  fclose(f);
  return h.taken;
}

/* ---- drawings ---- */

static void draw_path(char *p, size_t n, const struct client *c, int d, int a)
{
  snprintf(p, n, "%s/clusterhud-%08x-%d%dd", g_dir, c->session, d, a);
}

void shm_put_draw(const struct client *c, int d, int a, uint32_t frame, const struct chs_drawing *dr)
{
  char p[400];
  struct chs_shm_hdr h;
  FILE *f;
  draw_path(p, sizeof p, c, d, a);
  f = fopen(p, "wb");
  h.magic = CHS_MAGIC;
  h.frame = frame;
  h.bytes = sizeof *dr;
  h.taken = 0;
  fwrite(&h, sizeof h, 1, f);
  fwrite(dr, 1, sizeof *dr, f);
  fclose(f);
}

uint32_t shm_taken_draw(const struct client *c, int d, int a)
{
  char p[400];
  struct chs_shm_hdr h;
  FILE *f;
  draw_path(p, sizeof p, c, d, a);
  f = fopen(p, "rb");
  if (!f) return 0xFFFFFFFFu;
  if (fread(&h, sizeof h, 1, f) != 1) h.taken = 0xFFFFFFFEu;
  fclose(f);
  return h.taken;
}

int cl_draw(struct client *c, int d, int a, const struct chs_drawing *dr, struct chs_m_ack *ack)
{
  uint32_t (*frame)[CHS_AREAS] = g_draw_frame;
  struct chs_m_draw m;
  struct chs_m_ack a2;
  uint32_t seq;
  int i;
  memset(&m, 0, sizeof m);
  m.display = (uint8_t)d;
  m.area = (uint8_t)a;
  m.frame = ++frame[d][a];
  m.bytes = sizeof *dr;
  shm_put_draw(c, d, a, m.frame, dr);
  seq = cl_send(c, CHS_M_DRAW, &m, sizeof m);
  for (i = 0; i < c->nq; i++)
    if (c->q[i].h.type == CHS_M_ACK && c->q[i].h.seq == seq) {
      memcpy(&a2, c->q[i].pl, sizeof a2);
      memmove(&c->q[i], &c->q[i + 1], (size_t)(c->nq - i - 1) * sizeof c->q[0]);
      c->nq--;
      if (ack) *ack = a2;
      return a2.code;
    }
  return 99999;
}

int cl_draw_remove(struct client *c, int d, int a)
{
  struct chs_m_draw m;
  memset(&m, 0, sizeof m);
  m.display = (uint8_t)d;
  m.area = (uint8_t)a;
  m.remove = 1;
  return cl_ack(c, CHS_M_DRAW, &m, sizeof m);
}

void dr_make(struct chs_drawing *dr, unsigned n_poly, unsigned pts_each)
{
  unsigned i, k;
  memset(dr, 0, sizeof *dr);
  for (i = 0; i < n_poly; i++) {
    dr->poly[i].first = (uint16_t)dr->n_pt;
    dr->poly[i].n = (uint16_t)pts_each;
    dr->poly[i].tone = CHS_TONE_ROUTE;
    dr->poly[i].flags = CHS_DRAW_FILLED;
    for (k = 0; k < pts_each; k++) { /* a parabola's arc closed by its chord: convex, inside a 100 x 60 picture */
      dr->pt[dr->n_pt].x = (int16_t)(5 + 2 * k + i);
      dr->pt[dr->n_pt].y = (int16_t)(5 + ((k * k) >> 2));
      dr->n_pt++;
    }
  }
  dr->n_poly = (uint16_t)n_poly;
  dr->bar = CHS_DRAW_NO_BAR;
}

void dr_text(struct chs_drawing *dr, uint8_t role, const char *text)
{
  struct chs_draw_text *t = &dr->text[dr->n_text++];
  t->role = role;
  snprintf(t->text, sizeof t->text, "%s", text);
}
