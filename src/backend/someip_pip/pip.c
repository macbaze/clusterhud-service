/* pip.c - the "someip-pip" back end: an app's picture or video in the G-series High cluster's map area through its
 * picture-in-picture video sink (pip.h; every fact and its source in docs/PIP_MODELS.md).
 *
 *  sink         B009 over TCP (CHS_PIP_SINK, default 160.48.199.96:30503), non-blocking, back-off 1 s doubling to 30 s.
 *               While connected a SOME/IP-SD SubscribeEventgroup (B009/1, eventgroup 1, our TCP end) goes to the SD port
 *               every 2 s (TTL 3 s). Each event 8001 names the display the sink is on (selection 0 HUD, 1 cluster) and
 *               its size; a new one is answered with SinkSwitchCompleted(selection, 0) - never while BMW's navigation
 *               guides. The selection also tells someip-ric where the guidance is (navi_here).
 *  session      the B006 session of someip-ric (ric_session.h). When a picture first goes out, and again every time a
 *               session opens or the sink changes: ric_checkResource(0x02000000), ric_setResource(0x02000000, the 800x480
 *               backing, colour depth 0, packaging 1) and ric_setGuidingData(detailed maneuver 0x07000000 with the
 *               resource as its high-guidance picture). clear() / video_stop() set that reference to "none" again.
 *  frames       a picture (bitmap, or a CHS_CODEC_RAW_BGRA video unit) is scaled with its aspect kept into the sink's
 *               size (chs_scale), laid into an 800x480 frame at row 1, header row 0 with a new frame id and the
 *               plane = selection, and handed to the output (pip_out.h). A unit that arrives while the previous frame
 *               is still going out is dropped (CHS_E_BUSY).
 *  available    output available, sink answered for this display, session open, our guidance on the cluster, no
 *               factory. The cluster shows the sink only inside its guidance view and only after the description
 *               names the element (docs/PIP_MODELS.md section 7).
 *  factory      someip-ric's factory source (BMW's navigation guides): nothing is sent then - no 0001 answer, no
 *               B006 message, no frame.
 */
#include "../../port/chs_port.h"
#include "../someip_ric/ric_session.h"
#include "../someip_ric/ric_sock.h"
#include "../someip_ric/ric_wire.h"
#include "pip.h"
#include "pip_out.h"

#define PIP_CONNECT_TIMEOUT_MS 3000u
#define PIP_SUB_MS             2000u
#define PIP_SUB_TTL_S          3u
#define PIP_BACKOFF_MIN_MS     1000u
#define PIP_BACKOFF_MAX_MS     30000u
#define PIP_READS_PER_TICK     8u
#define PIP_CLIENT             0x4348u

struct pip_ctx {
  struct chs_env env;
  uint8_t  state, reached, sel, answered;
  uint8_t  factory, avail_last, out_state, res_ok;
  uint8_t  playing, element_on, pending, measured;
  uint16_t sink_w, sink_h, frame_id, session, sd_session;
  uint16_t res_w, res_h;
  uint32_t sink_ip, sd_ip;
  uint16_t sink_port, sd_port;
  int      fd, ufd;
  uint32_t t_state, next_try, backoff, next_sub;
  struct ric_rx rx;
  uint8_t  tx[64];
  uint8_t *frame;      /* PIP_FRAME_BYTES */
  uint32_t *scratch;   /* PIP_MAX_W * PIP_MAX_H */
  struct pip_stats st;
  uint32_t sum_next, sum_frames;   /* the 30 s summary line */
};

static struct pip_ctx g_pip;

#define PLOG(p, ...) do { if ((p)->env.log) (p)->env.log(__VA_ARGS__); } while (0)

static uint32_t pip_now(struct pip_ctx *p) { return p->env.now_ms ? p->env.now_ms() : 0; }
static int32_t pip_since(uint32_t a, uint32_t b) { return (int32_t)(a - b); }
static void pip_changed(struct pip_ctx *p, uint32_t what)
{
  if (p->env.changed) p->env.changed(p->env.core, what);
}

static const struct chs_profile *pip_prof(void) { return ric_session_profile(); }

/* the profile's map area for display d, when it takes video */
static const struct chs_profile_area *pip_area(uint8_t d)
{
  const struct chs_profile *pr = pip_prof();
  const struct chs_profile_area *a;
  if (!pr || d >= CHS_DISPLAYS || pr->display[d].transport != CHS_TRANSPORT_SOMEIP) return 0;
  a = &pr->display[d].area[CHS_AREA_MAP];
  return (a->kinds & CHS_KIND_VIDEO) && a->bmp.video == 1 ? a : 0;
}

/* the sink's size on display d: what the cluster told (MEASURED), else the profile's */
static void pip_size(struct pip_ctx *p, uint8_t d, uint16_t *w, uint16_t *h, uint8_t *src)
{
  const struct chs_profile_area *a = pip_area(d);
  if (p->sel != PIP_SEL_NONE && pip_display_of(p->sel) == d && p->sink_w && p->sink_h) {
    *w = p->sink_w > PIP_MAX_W ? PIP_MAX_W : p->sink_w;
    *h = p->sink_h > PIP_MAX_H ? PIP_MAX_H : p->sink_h;
    *src = CHS_SRC_MEASURED;
    return;
  }
  *w = a ? a->bmp.video_w : 0;
  *h = a ? a->bmp.video_h : 0;
  *src = CHS_SRC_PROFILE;
}

static int pip_installed(struct pip_ctx *p, uint8_t d) { return p->reached && pip_area(d) != 0; }

static int pip_available(struct pip_ctx *p, uint8_t d)
{
  return pip_installed(p, d) && p->out_state == 1 && p->answered && pip_display_of(p->sel) == d &&
         !((p->factory >> d) & 1u) && ric_session_guiding();
}

static const char *pip_sel_name(uint8_t sel)
{
  return sel == PIP_SEL_CLUSTER ? "cluster" : sel == PIP_SEL_HUD ? "HUD" : "none yet";
}

/* every condition of pip_available() for the display the sink is on: what keeps the map area from being available */
static void pip_log_why(struct pip_ctx *p)
{
  const struct chs_profile *pr = pip_prof();
  uint8_t d = pip_display_of(p->sel);
  PLOG(p, 1, "pip: map area %s on the %s: family %s with a video sink there %s, output %s %s%s%s, sink switch answered %s, "
       "BMW navigation %s, our guidance on the cluster %s",
       d < CHS_DISPLAYS && pip_available(p, d) ? "AVAILABLE" : "not available", pip_sel_name(p->sel), pr ? pr->family : "-",
       d < CHS_DISPLAYS && pip_area(d) ? "yes" : "NO", p->st.out_name, p->out_state == 1 ? "ready" : "NOT READY",
       p->out_state == 1 ? "" : ": ", p->out_state == 1 ? "" : p->st.out_why, p->answered ? "yes" : "NO",
       d < CHS_DISPLAYS && ((p->factory >> d) & 1u) ? "HOLDS IT" : "idle", ric_session_guiding() ? "yes" : "NO");
}

static void pip_caps_check(struct pip_ctx *p)
{
  uint8_t a = (uint8_t)((pip_available(p, 0) ? 1 : 0) | (pip_available(p, 1) ? 2 : 0) | (p->reached ? 4 : 0) |
                        (p->sel == PIP_SEL_CLUSTER ? 8 : 0) | (p->sel == PIP_SEL_HUD ? 16 : 0));
  if (a != p->avail_last) {
    p->avail_last = a;
    if (p->reached) pip_log_why(p);
    pip_changed(p, CHS_CHG_CAPS);
  }
}

/* every 30 s once the sink was reached: sink, map area, what was played and what the output made of it */
static void pip_summary(struct pip_ctx *p, uint32_t now)
{
  char out[160];
  if (pip_since(now, p->sum_next) < 0) return;
  p->sum_next = now + 30000u;
  if (!p->reached) return;
  pip_out_report(out, sizeof out);
  PLOG(p, 1, "pip: 30 s: sink %s %ux%u (%s), playing %s, %u frames (%u in 30 s), %u dropped, resource %s | output %s: %s",
       pip_sel_name(p->sel), (unsigned)p->sink_w, (unsigned)p->sink_h, p->state == PS_CONNECTED ? "connected" : "not connected",
       p->playing ? "yes" : "no", (unsigned)p->st.frames, (unsigned)(p->st.frames - p->sum_frames), (unsigned)p->st.frames_dropped,
       p->res_ok ? "set" : "not set", p->st.out_name, out);
  p->sum_frames = p->st.frames;
}

/* ---- B006: resource and element ---------------------------------------- */

static int pip_setup(struct pip_ctx *p)
{
  uint8_t pl[72];
  unsigned n;
  uint8_t d = pip_display_of(p->sel);
  if (d >= CHS_DISPLAYS || !ric_session_ready() || (p->factory >> d) & 1u) return -1;
  if (ric_session_room() < 3u * (RIC_HDR + sizeof pl)) return -1;
  n = pip_pl_check(pl, sizeof pl, ric_session_handle());
  if (!n || ric_session_request(PIP_M_CHECK_RES, pl, n) < 0) return -1;
  n = pip_pl_resource(pl, sizeof pl, ric_session_handle(), PIP_BACK_W, PIP_BACK_H);
  if (!n || ric_session_request(PIP_M_SET_RES, pl, n) < 0) return -1;
  n = pip_pl_attach(pl, sizeof pl, ric_session_handle(), PIP_RES_ID);
  if (!n || ric_session_request(PIP_M_GUIDING, pl, n) < 0) return -1;
  p->res_ok = 1;
  p->res_w = PIP_BACK_W;
  p->res_h = PIP_BACK_H;
  p->st.res_sent++;
  ric_session_element(PIP_JUNC_ID);    /* the description names it: the emulated cluster shows no picture without (docs/PIP_MODELS.md, run f2) */
  p->element_on = 1;
  return 0;
}

/* a session (re)opened: the resource and the detailed maneuver's reference first, before the guidance goes out */
static void pip_on_open(void *user)
{
  struct pip_ctx *p = (struct pip_ctx *)user;
  p->res_ok = 0;
  if (p->playing) (void)pip_setup(p);
}

static void pip_unplay(struct pip_ctx *p)
{
  uint8_t pl[72];
  unsigned n;
  p->playing = 0;
  if (p->element_on) {
    /* the detailed maneuver holds "no picture" again: the cluster's own view comes back (not while BMW's navigation
     * guides: the request is refused then and its own graph replaces ours) */
    n = pip_pl_attach(pl, sizeof pl, ric_session_handle(), PIP_UNSET);
    if (n) (void)ric_session_request(PIP_M_GUIDING, pl, n);
  }
  ric_session_element(PIP_UNSET);
  p->element_on = 0;
  pip_out_hide();                      /* our window off the video link: the navigation's own picture again */
}

/* ---- B009: connection, subscription, events ----------------------------- */

static void pip_enter(struct pip_ctx *p, uint8_t s)
{
  p->state = s;
  p->t_state = pip_now(p);
  p->st.sink_state = s;
}

static void pip_drop(struct pip_ctx *p, const char *why)
{
  if (p->fd >= 0) {
    PLOG(p, 1, "pip: sink connection dropped (%s), retry in %u ms", why, (unsigned)p->backoff);
    ric_tcp_close(p->fd);
    p->st.drops++;
  }
  p->fd = -1;
  ric_rx_reset(&p->rx);
  p->next_try = pip_now(p) + p->backoff;
  p->backoff = p->backoff >= PIP_BACKOFF_MAX_MS / 2 ? PIP_BACKOFF_MAX_MS : p->backoff * 2u;
  pip_enter(p, PS_IDLE);
  pip_caps_check(p);
}

/* 1 sent, 0 not (no room now: tried again next tick) */
static int pip_send_msg(struct pip_ctx *p, uint16_t method, uint8_t type, const uint8_t *pl, unsigned n)
{
  long w;
  if (p->fd < 0 || n + 16u > sizeof p->tx) return 0;
  p->session = (uint16_t)(p->session + 1u);
  if (!p->session) p->session = 1;
  p->tx[0] = (uint8_t)(PIP_SVC_SINK >> 8); p->tx[1] = (uint8_t)PIP_SVC_SINK;
  p->tx[2] = (uint8_t)(method >> 8); p->tx[3] = (uint8_t)method;
  ric_be32(p->tx + 4, 8u + n);
  ric_be16(p->tx + 8, PIP_CLIENT);
  ric_be16(p->tx + 10, p->session);
  p->tx[12] = 1;                       /* protocol version */
  p->tx[13] = PIP_SINK_MAJOR;          /* interface version */
  p->tx[14] = type;
  p->tx[15] = 0;
  memcpy(p->tx + 16, pl, n);
  /* 18 bytes on a fresh socket: taken whole or the connection is in trouble */
  w = ric_tcp_send(p->fd, p->tx, 16u + n);
  if (w == 0) return 0;
  if (w < 0 || (unsigned long)w != 16u + n) {
    pip_drop(p, "send failed");
    return 0;
  }
  return 1;
}

static void pip_answer(struct pip_ctx *p)
{
  uint8_t pl[4];
  unsigned n = pip_pl_switch_done(pl, sizeof pl, p->sel);
  if (p->factory) return;              /* BMW's navigation answers its own sink switches */
  if (!pip_send_msg(p, PIP_M_SWITCH_DONE, RIC_T_REQUEST_NORET, pl, n)) return;
  p->answered = 1;
  p->pending = 0;
  p->st.answers++;
  p->st.answered = 1;
}

static void pip_on_event(struct pip_ctx *p, const struct ric_msg *m)
{
  uint16_t w, h;
  uint8_t sel;
  if (m->service != PIP_SVC_SINK || m->method != PIP_EV_SWITCH) return;
  if (pip_parse_switch(m->payload, m->len, &w, &h, &sel) < 0) return;
  p->st.events++;
  if (sel != p->sel || w != p->sink_w || h != p->sink_h) {
    PLOG(p, 1, "pip: sink on %s, %ux%u", sel == PIP_SEL_CLUSTER ? "cluster" : sel == PIP_SEL_HUD ? "HUD" : "?",
         (unsigned)w, (unsigned)h);
    p->sel = sel;
    p->sink_w = w;
    p->sink_h = h;
    p->answered = 0;
    p->pending = 1;
    p->res_ok = 0;
    p->st.answered = 0;
    p->st.selection = sel;
    p->st.sink_w = w;
    p->st.sink_h = h;
    ric_session_sink_size(pip_display_of(sel), w, h); /* may name the family: pip_area follows ric_session_profile() */
    ric_session_sink(sel);
    pip_changed(p, CHS_CHG_PROBE | CHS_CHG_CAPS);
  }
  if (!p->answered) pip_answer(p);
}

static void pip_read(struct pip_ctx *p)
{
  unsigned i, room;
  struct ric_msg m;
  for (i = 0; i < PIP_READS_PER_TICK && p->fd >= 0; i++) {
    uint8_t *b = ric_rx_space(&p->rx, &room);
    long n;
    if (!room) break;
    n = ric_tcp_recv(p->fd, b, room);
    if (n < 0) { pip_drop(p, "closed by the cluster"); return; }
    if (n == 0) break;
    ric_rx_commit(&p->rx, (unsigned)n);
    while (ric_rx_next(&p->rx, &m)) {
      if (m.type == RIC_T_NOTIFICATION) pip_on_event(p, &m);
      if (p->fd < 0) return;
    }
    if (p->rx.bad) { pip_drop(p, "not SOME/IP"); return; }
  }
}

static void pip_subscribe(struct pip_ctx *p)
{
  uint8_t sd[96];
  uint32_t ip;
  uint16_t port;
  unsigned n;
  if (p->ufd < 0) p->ufd = ric_udp_open();
  if (p->ufd < 0 || ric_tcp_local(p->fd, &ip, &port) < 0) return;
  p->sd_session = (uint16_t)(p->sd_session + 1u);
  if (!p->sd_session) p->sd_session = 1;
  n = pip_sd_subscribe(sd, sizeof sd, p->sd_session, ip, port, PIP_SUB_TTL_S);
  if (n && ric_udp_send(p->ufd, p->sd_ip, p->sd_port, sd, n) > 0) p->st.subscribes++;
}

/* ---- the interface ------------------------------------------------------ */

static void pip_addr(const char *var, uint32_t *ip, uint16_t *port, uint32_t dip, uint16_t dport, struct pip_ctx *p)
{
  const char *a = getenv(var);
  *ip = dip;
  *port = dport;
  if (a && *a && ric_parse_addr(a, ip, port) != 0) {
    PLOG(p, 0, "pip: %s \"%s\" is not a.b.c.d:port", var, a);
    *ip = dip;
    *port = dport;
  }
}

static int pip_open(const struct chs_env *env, void **ctx)
{
  struct pip_ctx *p = &g_pip;
  uint8_t *fr = p->frame;
  uint32_t *sc = p->scratch;
  memset(p, 0, sizeof *p);
  if (env) p->env = *env;
  if (ric_sock_load() < 0) return -1;
  /* the two buffers: allocated once, kept for the life of the process */
  if (!fr) fr = (uint8_t *)malloc(PIP_FRAME_BYTES);
  if (!sc) sc = (uint32_t *)malloc((size_t)PIP_MAX_W * PIP_MAX_H * 4u);
  if (!fr || !sc) {
    PLOG(p, 0, "pip: no memory for the frame buffers");
    if (fr) free(fr);
    if (sc) free(sc);
    return -1;
  }
  p->frame = fr;
  p->scratch = sc;
  pip_addr("CHS_PIP_SINK", &p->sink_ip, &p->sink_port, PIP_CLUSTER_IP, PIP_SINK_PORT, p);
  pip_addr("CHS_PIP_SD", &p->sd_ip, &p->sd_port, PIP_CLUSTER_IP, PIP_SD_PORT, p);
  p->fd = -1;
  p->ufd = -1;
  p->sel = PIP_SEL_NONE;
  p->backoff = PIP_BACKOFF_MIN_MS;
  p->next_try = pip_now(p);
  p->st.selection = PIP_SEL_NONE;
  p->out_state = (uint8_t)pip_out_open(p->st.out_name, sizeof p->st.out_name, p->st.out_why, sizeof p->st.out_why);
  p->st.out_state = p->out_state;
  ric_session_hook(pip_on_open, p);
  ric_session_sink(PIP_SEL_NONE);
  PLOG(p, 1, "pip: open, output %s%s%s", p->st.out_name, p->out_state == 1 ? "" : " (not available: ",
       p->out_state == 1 ? "" : p->st.out_why);
  *ctx = p;
  return 0;
}

static void pip_close(void *ctx)
{
  struct pip_ctx *p = (struct pip_ctx *)ctx;
  if (p->playing) pip_unplay(p);
  ric_session_hook(0, 0);
  if (p->fd >= 0) ric_tcp_close(p->fd);
  if (p->ufd >= 0) ric_tcp_close(p->ufd);
  p->fd = p->ufd = -1;
  pip_out_close();
  /* the frame buffers stay allocated: a later open takes them again */
}

static void pip_tick(void *ctx)
{
  struct pip_ctx *p = (struct pip_ctx *)ctx;
  uint32_t now = pip_now(p);
  uint8_t f = ric_session_factory();

  if (f != p->factory) {
    p->factory = f;
    /* BMW's map wins: we stop at once; someip-ric sends nothing while factory, so the detached reference only goes
     * out with our next guidance after it */
    if (f && p->playing) pip_unplay(p);
    pip_changed(p, CHS_CHG_FACTORY | CHS_CHG_CAPS);
  }

  if (p->state == PS_IDLE && pip_since(now, p->next_try) >= 0) {
    p->fd = ric_tcp_start(p->sink_ip, p->sink_port);
    if (p->fd < 0) {
      p->next_try = now + p->backoff;
      p->backoff = p->backoff >= PIP_BACKOFF_MAX_MS / 2 ? PIP_BACKOFF_MAX_MS : p->backoff * 2u;
    } else {
      pip_enter(p, PS_CONNECTING);
    }
  }
  if (p->state == PS_CONNECTING) {
    if (ric_tcp_connected(p->fd)) {
      p->st.connects++;
      ric_rx_reset(&p->rx);
      if (!p->reached) PLOG(p, 1, "pip: display sink reached");
      p->reached = 1;
      p->backoff = PIP_BACKOFF_MIN_MS;
      p->answered = 0;                 /* a new connection: the next event is answered again */
      pip_enter(p, PS_CONNECTED);
      p->next_sub = now;
    } else if (pip_since(now, p->t_state) > (int32_t)PIP_CONNECT_TIMEOUT_MS) {
      pip_drop(p, "connect timed out");
    }
  }
  if (p->state == PS_CONNECTED) {
    if (pip_since(now, p->next_sub) >= 0) {
      pip_subscribe(p);
      p->next_sub = now + PIP_SUB_MS;
    }
    pip_read(p);
    if (p->fd >= 0 && p->pending && !p->answered) pip_answer(p);
  }
  if (p->playing && !p->res_ok) (void)pip_setup(p);
  pip_out_pump();
  pip_caps_check(p);
  pip_summary(p, now);
}

static void pip_caps(void *ctx, struct chs_caps *caps)
{
  struct pip_ctx *p = (struct pip_ctx *)ctx;
  const struct chs_profile *pr = pip_prof();
  uint8_t d;
  int i;
  if (!p->reached || !pr) return;
  if (!caps->family[0]) {
    for (i = 0; i < (int)sizeof caps->family - 1 && pr->family[i]; i++) caps->family[i] = pr->family[i];
    caps->family[i] = 0;
  }
  for (d = 0; d < CHS_DISPLAYS; d++) {
    struct chs_display_caps *dc = &caps->display[d];
    struct chs_area_caps *ac = &dc->area[CHS_AREA_MAP];
    const struct chs_profile_area *pa = pip_area(d);
    if (!pa) continue;
    dc->installed = 1;
    dc->allowed = 1;
    dc->available = (uint8_t)(pip_available(p, d) ? 1 : 0);
    dc->transport = CHS_TRANSPORT_SOMEIP;
    dc->most_tx = 0xFF;
    dc->factory = (uint8_t)((p->factory >> d) & 1u);
    dc->source = CHS_SRC_PROFILE;
    dc->either_or = pr->display[d].either_or;
    dc->width = pr->display[d].width;
    dc->height = pr->display[d].height;
    ac->installed = (uint8_t)(CHS_KIND_VIDEO | CHS_KIND_BITMAP);
    ac->allowed = ac->installed;
    ac->available = (uint8_t)(pip_available(p, d) ? ac->installed : 0);
    ac->shares = pa->shares;
  }
}

static const struct chs_profile *pip_profile(void *ctx) { (void)ctx; return pip_prof(); }

static int pip_area_info(void *ctx, uint8_t d, uint8_t a, struct chs_area_info *out)
{
  struct pip_ctx *p = (struct pip_ctx *)ctx;
  uint16_t w, h;
  uint8_t src;
  if (d >= CHS_DISPLAYS || a >= CHS_AREAS) return CHS_E_ARG;
  memset(out, 0, sizeof *out);
  if (a != CHS_AREA_MAP || !pip_installed(p, d)) return CHS_OK;
  pip_size(p, d, &w, &h, &src);
  out->source = src;
  out->installed = (uint8_t)(CHS_KIND_VIDEO | CHS_KIND_BITMAP);
  out->allowed = out->installed;
  out->available = (uint8_t)(pip_available(p, d) ? out->installed : 0);
  out->width = w;
  out->height = h;
  out->refresh_ms = 40;                /* the capture polls its input at that order; not measured */
  return CHS_OK;
}

static int pip_bitmap_probe(void *ctx, uint8_t d, uint8_t a, struct chs_bitmap_info *out)
{
  struct pip_ctx *p = (struct pip_ctx *)ctx;
  uint16_t w, h;
  uint8_t src;
  memset(out, 0, sizeof *out);
  if (d >= CHS_DISPLAYS || a != CHS_AREA_MAP || !pip_installed(p, d)) return 1;
  pip_size(p, d, &w, &h, &src);
  out->supported = 1;
  out->source = src;
  out->native_format = CHS_PIX_ARGB8888; /* BGRA bytes = ARGB words on the little-endian unit */
  out->replaces = 1;
  out->most_tx = 0xFF;
  out->slots = 1;
  out->nominal.w = w;
  out->nominal.h = h;
  out->extended = out->nominal;
  out->max_picture_bytes = (uint32_t)PIP_MAX_W * PIP_MAX_H * 4u;
  out->max_segment_bytes = out->max_picture_bytes;
  out->calls_per_picture = 1;
  out->video = 1;
  out->video_codecs = (uint8_t)(1u << CHS_CODEC_RAW_BGRA);
  out->video_decode = 0;
  out->video_w = w;
  out->video_h = h;
  return 1;                            /* the sink's size comes with its event, never asked for */
}

static int pip_factory_active(void *ctx, uint8_t d)
{
  struct pip_ctx *p = (struct pip_ctx *)ctx;
  return d < CHS_DISPLAYS ? (int)((p->factory >> d) & 1u) : 0;
}

/* one picture into the sink of display d */
static int pip_put(struct pip_ctx *p, uint8_t d, const struct chs_picture *pic)
{
  uint16_t w, h;
  uint8_t src;
  if (!pip_installed(p, d)) return CHS_E_UNSUPPORTED;
  if (p->out_state != 1) return CHS_E_UNSUPPORTED;    /* no way to the video link on this build (pip_out.c) */
  if ((p->factory >> d) & 1u) return CHS_E_NOT_ALLOWED;
  if (!p->answered || pip_display_of(p->sel) != d) return CHS_E_NOT_ALLOWED; /* the sink is on the other display */
  if (pip_out_busy()) {
    p->st.frames_dropped++;
    return CHS_E_BUSY;
  }
  pip_size(p, d, &w, &h, &src);
  p->frame_id = (uint16_t)(p->frame_id + 1u);
  if (!p->frame_id) p->frame_id = 1;   /* the cluster wants a frame id different from the last one */
  if (pip_compose(p->frame, p->scratch, pic, w, h, p->frame_id, p->sel) < 0) return CHS_E_TOO_BIG;
  p->playing |= (uint8_t)(1u << d);
  if (!p->res_ok) (void)pip_setup(p);   /* not ready yet: tried again on every tick */
  if (pip_out_begin(p->frame, p->frame_id) < 0) {
    p->st.frames_dropped++;
    return CHS_E_BUSY;
  }
  p->st.frames++;
  p->st.frame_id = p->frame_id;
  return CHS_OK;
}

static int pip_show_bitmap(void *ctx, uint8_t d, uint8_t a, const struct chs_picture *pic, struct chs_limit *lim)
{
  (void)lim;
  if (a != CHS_AREA_MAP || d >= CHS_DISPLAYS || !pic) return CHS_E_UNSUPPORTED;
  return pip_put((struct pip_ctx *)ctx, d, pic);
}

static int pip_video(void *ctx, uint8_t d, uint8_t a, const struct chs_video *v)
{
  struct chs_picture pic;
  if (a != CHS_AREA_MAP || d >= CHS_DISPLAYS || !v) return CHS_E_UNSUPPORTED;
  if (v->codec != CHS_CODEC_RAW_BGRA) return CHS_E_UNSUPPORTED;
  if (!v->w || !v->h || !v->data || v->bytes != (uint32_t)v->w * v->h * 4u) return CHS_E_ARG;
  memset(&pic, 0, sizeof pic);
  pic.w = v->w;
  pic.h = v->h;
  pic.stride = (uint32_t)v->w * 4u;
  pic.argb = (const uint32_t *)v->data;
  return pip_put((struct pip_ctx *)ctx, d, &pic);
}

static void pip_stop(void *ctx, uint8_t d, uint8_t a)
{
  struct pip_ctx *p = (struct pip_ctx *)ctx;
  if (a != CHS_AREA_MAP || d >= CHS_DISPLAYS) return;
  p->playing &= (uint8_t)~(1u << d);
  if (!p->playing) pip_unplay(p);
}

static int pip_busy(void *ctx, uint8_t d, uint8_t a)
{
  (void)ctx; (void)d;
  return a == CHS_AREA_MAP && pip_out_busy();
}

static int pip_no_guidance(void *ctx, uint8_t d, const struct chs_guidance *g)
{
  (void)ctx; (void)d; (void)g;
  return CHS_E_UNSUPPORTED;
}

static void pip_forget(void *ctx, uint8_t d)
{
  struct pip_ctx *p = (struct pip_ctx *)ctx;
  (void)d;
  p->res_ok = 0;                       /* resource and reference go out again with the next picture */
}

void pip_get_stats(struct pip_stats *s)
{
  *s = g_pip.st;
  s->sink_state = g_pip.state;
  s->playing = g_pip.playing;
  s->element_on = g_pip.element_on;
}

const struct chs_backend chs_backend_pip = {
  "someip-pip",
  pip_open, pip_close, pip_tick,
  pip_caps, pip_profile, pip_area_info, pip_bitmap_probe,
  pip_factory_active,
  pip_no_guidance, 0 /* show_drawing: this unit takes none */, pip_show_bitmap,
  pip_video, pip_video, pip_stop,
  pip_busy,
  pip_stop, pip_forget,
  0,
  0,
  0, /* seen: no MOST here */
};
