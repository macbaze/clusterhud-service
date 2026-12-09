/* ric.c - the "someip-ric" back end: turn-by-turn guidance into the cluster's
 * own guidance session, SOME/IP service 0xB006 over TCP (160.48.199.96:30502).
 *
 * Written for clusterhud from the maintainer's protocol notes and the cluster
 * firmware (see ric_wire.h and docs/RIC_MODELS.md for the list). What it does:
 *
 *  connection   non-blocking TCP; connect progress and reads driven from tick(); back-off 1 s doubling to 30 s
 *               after a failed connect, a drop or a silent cluster. Magic cookies from the cluster are skipped.
 *  session      ric_create ("BMW.IC.Guidance", "ICGuidanceControl", "", 3, 3, 1; with the picture-in-picture back end a
 *               controller of our own: "ICGuidanceController", "BMW AG", 3, 2, 16) -> the handle (0xC8 on every cluster
 *               seen), the pre-initialize hook's requests (the video resource), then ric_initialize(handle). Each step is repeated every 3 s until the cluster
 *               answers: it does not answer before its own start-up is done (about 40 s in the emulation).
 *               Answers are matched by SOME/IP session id; a second answer to a request already answered is
 *               counted and ignored (Supra answers everything twice, CHS_QUIRK_DOUBLE_ANSWER).
 *  guidance     struct chs_guidance -> ric_model (ric_map.c) -> the codec's messages; only the parts that
 *               changed go out (a distance update is the distance part alone).
 *  end          clear(): the codec's cancel, or ric_dispose(handle) when it has none.
 *  factory      a ric_factory_src (flag file by default): while BMW's navigation guides, nothing at all is sent
 *               - no session set-up, no guidance, no cancel; queued messages not yet started are dropped.
 *  family       pref `family` (PROFILE); else supra-mid when answers come twice (MEASURED); else the family whose
 *               display sink has the size the cluster's B009 event 8001 asks for (MEASURED, ric_session_sink_size:
 *               g30-high 620x313 / 277x160, supra-mid 460x237); else generic-someip (GUESSED). The documents name no
 *               identification call that tells g30-mid, g30-high and rr-bo apart; g30-mid and rr-bo have no sink.
 *  shared       the picture-in-picture back end (someip-pip) uses this session (ric_session.h): its requests go into
 *               the same queue, the description names its guiding element, its hook runs when a session opens.
 *
 * Rules (docs/BUILD_RULES.md): C99, no floating point, no division by a variable, no allocation (one static
 * context), nothing blocks.
 */
#include "../../port/chs_port.h"
#include "ric.h"
#include "ric_sock.h"
#include "ric_wire.h"
#include "ric_session.h"

#define CONNECT_TIMEOUT_MS 3000u
#define STEP_RETRY_MS      3000u  /* create / initialize repeated this often until answered */
#define ANSWER_TIMEOUT_MS  10000u /* a guidance call unanswered this long: the connection is taken as dead */
#define BACKOFF_MIN_MS     1000u
#define BACKOFF_MAX_MS     30000u
#define READS_PER_TICK     8u
#define TX_MAX             4096u
#define TX_MSGS            32u
#define PEND_MAX           16u
#define DONE_MAX           16u
#define FRAME_MAX          600u   /* one outgoing message: the road string is the longest part (96 chars) */

struct pend { uint16_t sess, method; uint32_t at; uint8_t used, pad[3]; };

struct ric_ctx {
  struct chs_env env;
  const struct chs_profile *prof;
  const struct ric_codec *codec;
  const struct ric_factory_src *fsrc;
  uint8_t  src, fam_pref, state, reached;
  uint8_t  have_handle, session_wanted, factory, shown;
  uint8_t  sent_valid, marker_wanted, marker_written, avail_last;
  uint32_t ip;
  uint16_t port, session;
  uint16_t ports[RIC_PORTS_MAX]; /* candidates (RIC_PORTS in ric.h); port = ports[port_i] */
  uint8_t  nports, port_i, port_found;
  int      fd;
  uint32_t t_state, next_try, backoff, f_next;
  uint32_t handle, dirty;
  uint32_t element;          /* guiding element for the description (ric_session_element) */
  uint8_t  want[CHS_DISPLAYS];
  struct ric_model want_m, sent_m;
  struct pend pend[PEND_MAX];
  uint16_t done[DONE_MAX];
  uint8_t  done_i;
  struct ric_rx rx;
  uint8_t  tx[TX_MAX];
  uint32_t tx_have, tx_sent;
  uint16_t tx_end[TX_MSGS];
  uint8_t  tx_n;
  uint8_t  frame[FRAME_MAX];
  struct ric_stats st;
  uint8_t  shown_logged, want_logged;
  uint8_t  hold, placeholder;   /* hold: the picture-in-picture back end wants a guidance view; placeholder: ours is that view, no app's */
  uint32_t sum_next, sum_sent, sum_answers, sum_errors; /* the 30 s summary line */
  uint8_t  preinit;              /* inside the pre-initialize hook: its requests go out before ric_initialize */
  uint8_t  own;                  /* this session's instance is a controller of our own (ric_pl_create own 1) */
};

static struct ric_ctx g_ric;
static const struct ric_codec *g_codec_next;
static const struct ric_factory_src *g_fsrc_next;
/* shared-session state that outlives open(): set by the picture-in-picture back end, which may open first */
static void (*g_hook)(void *);
static void *g_hook_user;
static void (*g_prehook)(void *);
static void *g_prehook_user;
static uint8_t g_own;            /* ric_session_own_controller: our own instance, not the navigation's */
static uint8_t g_own_env;        /* CHS_RIC_CONTROLLER: 1 factory, 2 own, 0 not set (the back ends decide) */
static uint8_t g_sink = 0xFF;

void ric_codec_use(const struct ric_codec *c) { g_codec_next = c; }
void ric_factory_use(const struct ric_factory_src *s) { g_fsrc_next = s; }

/* ---- small helpers ------------------------------------------------------ */

#define RLOG(r, ...) do { if ((r)->env.log) (r)->env.log(__VA_ARGS__); } while (0)

static uint32_t now_of(struct ric_ctx *r) { return r->env.now_ms ? r->env.now_ms() : 0; }
static int32_t since(uint32_t a, uint32_t b) { return (int32_t)(a - b); }

static void changed(struct ric_ctx *r, uint32_t what)
{
  if (r->env.changed) r->env.changed(r->env.core, what);
}

static int guidance_display(const struct ric_ctx *r, uint8_t d)
{
  return d < CHS_DISPLAYS && r->prof->display[d].transport == CHS_TRANSPORT_SOMEIP &&
         (r->prof->display[d].area[CHS_AREA_GUIDANCE].kinds & CHS_KIND_GUIDANCE);
}

static int available(const struct ric_ctx *r)
{
  return r->state == RS_OPEN && r->codec->complete && !r->factory;
}

/* capabilities depend on: reached, state open, factory, profile. Tell the core when the visible part moves. */
static void caps_check(struct ric_ctx *r)
{
  uint8_t a = (uint8_t)((available(r) ? 1 : 0) | (r->reached ? 2 : 0));
  if (a != r->avail_last) {
    r->avail_last = a;
    changed(r, CHS_CHG_CAPS);
  }
}

/* ---- sending ------------------------------------------------------------ */

static void tx_reset(struct ric_ctx *r) { r->tx_have = r->tx_sent = 0; r->tx_n = 0; }

/* keeps only a message whose first bytes are already on the wire (the stream must stay whole) */
static void tx_drop_unsent(struct ric_ctx *r)
{
  if (r->tx_sent == 0) { tx_reset(r); return; }
  r->tx_have = r->tx_end[0];
  r->tx_n = 1;
}

static void drop_conn(struct ric_ctx *r, const char *why);

static void tx_flush(struct ric_ctx *r)
{
  uint32_t k = 0;
  unsigned i, n;
  while (r->fd >= 0 && r->tx_sent < r->tx_have) {
    long w = ric_tcp_send(r->fd, r->tx + r->tx_sent, r->tx_have - r->tx_sent);
    if (w < 0) { drop_conn(r, "send failed"); return; }
    if (w == 0) break;
    r->tx_sent += (uint32_t)w;
  }
  for (n = 0; n < r->tx_n && r->tx_end[n] <= r->tx_sent; n++) k = r->tx_end[n];
  if (!n) return;
  memmove(r->tx, r->tx + k, r->tx_have - k);
  r->tx_have -= k;
  r->tx_sent -= k;
  for (i = n; i < r->tx_n; i++) r->tx_end[i - n] = (uint16_t)(r->tx_end[i] - k);
  r->tx_n = (uint8_t)(r->tx_n - n);
}

static uint16_t next_session(struct ric_ctx *r)
{
  r->session = (uint16_t)(r->session + 1u);
  if (!r->session) r->session = 1;
  return r->session;
}

static void pend_add(struct ric_ctx *r, uint16_t sess, uint16_t method, uint32_t now)
{
  unsigned i, old = 0;
  for (i = 0; i < PEND_MAX; i++) {
    if (!r->pend[i].used) { old = i; break; }
    if (since(r->pend[old].at, r->pend[i].at) > 0) old = i;
  }
  r->pend[old].used = 1;
  r->pend[old].sess = sess;
  r->pend[old].method = method;
  r->pend[old].at = now;
}

static void pend_clear(struct ric_ctx *r) { memset(r->pend, 0, sizeof r->pend); }

/* Queues one request (payload already in r->frame + RIC_HDR). 0, or -1 when the queue is full. */
static int request(struct ric_ctx *r, uint16_t method, unsigned n)
{
  unsigned len;
  uint16_t s;
  if (r->factory) return -1;                     /* nothing at all while BMW's output holds the cluster */
  if (r->fd < 0 || r->tx_n >= TX_MSGS || r->tx_have + RIC_HDR + n > TX_MAX) return -1;
  s = next_session(r);
  len = ric_frame(r->frame, sizeof r->frame, method, s, RIC_T_REQUEST, r->frame + RIC_HDR, n);
  if (!len) return -1;
  memcpy(r->tx + r->tx_have, r->frame, len);
  r->tx_have += len;
  r->tx_end[r->tx_n++] = (uint16_t)r->tx_have;
  pend_add(r, s, method, now_of(r));
  r->st.sent++;
  return 0;
}

static int req_create(struct ric_ctx *r)
{
  unsigned n;
  r->own = g_own_env ? (uint8_t)(g_own_env == 2) : g_own;
  n = ric_pl_create(r->frame + RIC_HDR, sizeof r->frame - RIC_HDR, r->own);
  return n ? request(r, RIC_M_CREATE, n) : -1;
}

static int req_handle(struct ric_ctx *r, uint16_t method)
{
  unsigned n = ric_pl_handle(r->frame + RIC_HDR, sizeof r->frame - RIC_HDR, r->handle);
  return n ? request(r, method, n) : -1;
}

static void enter(struct ric_ctx *r, uint8_t state)
{
  r->state = state;
  r->t_state = now_of(r);
  r->st.state = state;
  caps_check(r);
}

/* ---- marker for tools/ric_clear ----------------------------------------- */

static void marker_path(char *p, unsigned cap)
{
  const char *dir = getenv("CHS_SHM_DIR");
  if (!dir || !*dir) dir = CHS_SHM_DEFAULT;
  snprintf(p, cap, "%s/%s", dir, RIC_MARKER_NAME);
}

static void marker_write(struct ric_ctx *r)
{
  char p[220], line[96];
  int fd, n;
  if (!r->marker_wanted || !r->have_handle) return;
  marker_path(p, sizeof p);
  n = snprintf(line, sizeof line, "ric %u.%u.%u.%u %u %u\n", (unsigned)(r->ip >> 24), (unsigned)((r->ip >> 16) & 255u),
               (unsigned)((r->ip >> 8) & 255u), (unsigned)(r->ip & 255u), (unsigned)r->port, (unsigned)r->handle);
  if (n <= 0 || n >= (int)sizeof line) return;
  fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, CHS_FILE_MODE);
  if (fd < 0) return;
  chs_shared(p, CHS_FILE_MODE);
  if (write(fd, line, (size_t)n) != n) { /* nothing to do: the marker is a help, not a must */ }
  close(fd);
  r->marker_written = 1;
}

static void marker_remove(struct ric_ctx *r)
{
  char p[220];
  if (!r->marker_written) return;
  marker_path(p, sizeof p);
  unlink(p);
  r->marker_written = 0;
}

/* ---- connection --------------------------------------------------------- */

/* A connection that never stood: the next port candidate, until one has stood (then it is the cluster's and kept). */
static void next_port(struct ric_ctx *r)
{
  uint16_t was = r->port;
  if (r->port_found || r->nports < 2) return;
  if (++r->port_i >= r->nports) r->port_i = 0;
  r->port = r->ports[r->port_i];
  RLOG(r, 1, "ric: nothing on port %u, trying %u", (unsigned)was, (unsigned)r->port);
}

static void drop_conn(struct ric_ctx *r, const char *why)
{
  uint32_t now = now_of(r);
  if (r->fd >= 0 && r->state == RS_CONNECTING) next_port(r);
  if (r->fd >= 0) {
    RLOG(r, 1, "ric: connection dropped (%s), retry in %u ms", why, (unsigned)r->backoff);
    ric_tcp_close(r->fd);
    r->st.drops++;
  }
  r->fd = -1;
  r->have_handle = 0;
  r->sent_valid = 0;             /* what the cluster shows is not known any more */
  if (r->want_m.active) r->dirty = RIC_PARTS_ALL;
  else r->dirty = 0;
  pend_clear(r);
  tx_reset(r);
  ric_rx_reset(&r->rx);
  r->next_try = now + r->backoff;
  r->st.backoff_ms = r->backoff;
  r->backoff = r->backoff >= BACKOFF_MAX_MS / 2 ? BACKOFF_MAX_MS : r->backoff * 2u;
  enter(r, RS_IDLE);
}

static void start_session(struct ric_ctx *r)
{
  if (r->factory || r->fd < 0) return;
  if (req_create(r) == 0) enter(r, RS_CREATE);
}

/* ---- answers ------------------------------------------------------------ */

static int done_seen(struct ric_ctx *r, uint16_t sess)
{
  unsigned i;
  for (i = 0; i < DONE_MAX; i++)
    if (r->done[i] == sess && sess) return 1;
  return 0;
}

static void done_add(struct ric_ctx *r, uint16_t sess)
{
  r->done[r->done_i] = sess;
  r->done_i = (uint8_t)((r->done_i + 1u) & (DONE_MAX - 1u));
}

static void double_seen(struct ric_ctx *r)
{
  const struct chs_profile *p;
  r->st.doubles++;
  if (r->st.doubles != 1) return;
  RLOG(r, 1, "ric: the cluster answers twice");
  /* the one documented observable that names a family: only the Supra's cluster does it (supra-mid.md section 8) */
  if (r->fam_pref) return;
  p = chs_profile_find("supra-mid");
  if (p && p != r->prof) {
    r->prof = p;
    r->src = CHS_SRC_MEASURED;
    RLOG(r, 1, "ric: family %s (measured: double answers)", p->family);
    changed(r, CHS_CHG_CAPS);
  }
}

static void on_answer(struct ric_ctx *r, const struct ric_msg *m)
{
  unsigned i;
  uint16_t method = 0;
  int found = 0;
  for (i = 0; i < PEND_MAX; i++)
    if (r->pend[i].used && r->pend[i].sess == m->session) {
      method = r->pend[i].method;
      r->pend[i].used = 0;
      found = 1;
      break;
    }
  if (!found) {
    if (done_seen(r, m->session)) double_seen(r);
    return;                               /* not ours, or a copy: never acted on */
  }
  done_add(r, m->session);
  r->st.answers++;
  if (m->method != method) RLOG(r, 1, "ric: answer for method %04x came as %04x", (unsigned)method, (unsigned)m->method);

  switch (method) {
  case RIC_M_CREATE:
    if (r->state != RS_CREATE) return;
    if (m->rc == RIC_RC_OK && m->type == RIC_T_RESPONSE && m->len >= 4) {
      r->handle = ric_rd32(m->payload);
      r->have_handle = 1;
      r->st.handle = r->handle;
      r->st.have_handle = 1;
      r->st.model_list_len = m->full_len - 4u;
      memset(r->st.model_list, 0, sizeof r->st.model_list);
      for (i = 0; i < sizeof r->st.model_list && 4u + i < m->len; i++) r->st.model_list[i] = m->payload[4 + i];
      if (r->own)
        RLOG(r, 1, "ric: own controller, handle 0x%x", (unsigned)r->handle);
      else if (r->handle != RIC_HANDLE_FAMILY)
        RLOG(r, 1, "ric: handle 0x%x (0x%x expected)", (unsigned)r->handle, RIC_HANDLE_FAMILY);
      if (g_prehook) {
        /* the picture-in-picture's resource before ric_initialize, in the order NBT-AAD's car-verified producer sets up its
         * instance (create, checkResource, setResource, initialize) */
        r->preinit = 1;
        g_prehook(g_prehook_user);
        r->preinit = 0;
      }
      if (req_handle(r, RIC_M_INITIALIZE) == 0) enter(r, RS_INIT);
    } else {
      r->st.errors++;
      RLOG(r, 1, "ric: ric_create refused, code %02x, type %02x", (unsigned)m->rc, (unsigned)m->type);
      r->t_state = now_of(r);             /* tried again after STEP_RETRY_MS */
    }
    return;
  case RIC_M_INITIALIZE:
    if (r->state != RS_INIT) return;
    if (m->rc == RIC_RC_OK) {
      r->backoff = BACKOFF_MIN_MS;
      RLOG(r, 1, "ric: guidance session open, handle 0x%x", (unsigned)r->handle);
      enter(r, RS_OPEN);
      if (g_hook) g_hook(g_hook_user);    /* the picture-in-picture's resource and element before the description */
      if (r->want_m.active && !r->sent_valid) r->dirty |= RIC_PARTS_ALL;
      marker_write(r);
    } else {
      r->st.errors++;
      RLOG(r, 1, "ric: ric_initialize refused, code %02x", (unsigned)m->rc);
      r->have_handle = 0;
      enter(r, RS_CONNECTED);
      r->t_state = now_of(r) - STEP_RETRY_MS + 1000u; /* create again in a second */
    }
    return;
  case RIC_M_DISPOSE:
    return;
  default:
    if (m->rc == RIC_RC_OK) return;
    r->st.errors++;
    if (m->rc == RIC_RC_UNKNOWN_HANDLE && r->state == RS_OPEN) {
      /* someone ended the instance under us (BMW's navigation ending or starting its route?): set it up again */
      RLOG(r, 1, "ric: method %04x: unknown handle, session set up again", (unsigned)method);
      r->fsrc->note(RIC_NOTE_HANDLE_LOST, now_of(r));
      r->have_handle = 0;
      r->sent_valid = 0;
      if (r->want_m.active) r->dirty = RIC_PARTS_ALL;
      enter(r, RS_CONNECTED);
      r->t_state = now_of(r) - STEP_RETRY_MS;
    } else {
      RLOG(r, 1, "ric: method %04x answered code %02x", (unsigned)method, (unsigned)m->rc);
    }
    return;
  }
}

static void on_message(struct ric_ctx *r, const struct ric_msg *m)
{
  if (m->service != RIC_SVC_GUIDANCE) return;
  if (m->type == RIC_T_NOTIFICATION) {
    RLOG(r, 2, "ric: event %04x, %u bytes", (unsigned)m->method, (unsigned)m->full_len);
    if (m->method == RIC_EV_8002) r->fsrc->note(RIC_NOTE_EVENT_8002, now_of(r));
    return;
  }
  if (m->type == RIC_T_RESPONSE || m->type == RIC_T_ERROR) on_answer(r, m);
}

static void read_all(struct ric_ctx *r)
{
  unsigned i, room;
  struct ric_msg m;
  for (i = 0; i < READS_PER_TICK && r->fd >= 0; i++) {
    uint8_t *p = ric_rx_space(&r->rx, &room);
    long n;
    if (!room) break;
    n = ric_tcp_recv(r->fd, p, room);
    if (n < 0) { drop_conn(r, "closed by the cluster"); return; }
    if (n == 0) break;
    ric_rx_commit(&r->rx, (unsigned)n);
    while (ric_rx_next(&r->rx, &m)) {
      on_message(r, &m);
      if (r->fd < 0) return;
    }
    r->st.cookies = r->rx.cookies;
    if (r->rx.bad) { drop_conn(r, "not SOME/IP"); return; }
  }
}

/* ---- guidance ----------------------------------------------------------- */

/* one part: every message the codec makes for it. 1 done, 0 no room now (try next tick), -1 codec cannot. */
static int send_part(struct ric_ctx *r, uint8_t part)
{
  unsigned k;
  for (k = 0; k < 16u; k++) {
    uint16_t method = 0;
    int n = r->codec->build(r->codec, part, k, &r->want_m, r->handle, r->frame + RIC_HDR,
                            (unsigned)(sizeof r->frame - RIC_HDR), &method);
    if (n < 0) return k ? 1 : -1;
    if (n == 0) return 1;
    if (request(r, method, (unsigned)n) < 0) return 0;
  }
  return 1;
}

static void guidance_flush(struct ric_ctx *r)
{
  static const uint8_t order[4] = { RIC_PART_ROAD, RIC_PART_MANEUVER, RIC_PART_LANES, RIC_PART_DISTANCE };
  unsigned i;
  if (r->state != RS_OPEN || r->factory || !r->dirty) return;
  /* room for a whole update first, so that a model never goes out half */
  if (r->tx_n + 8u > TX_MSGS || r->tx_have + 4u * FRAME_MAX > TX_MAX) return;
  if (r->dirty & RIC_PART_CANCEL) {
    int n;
    uint16_t method = 0;
    r->dirty = 0;
    n = r->codec->build(r->codec, RIC_PART_CANCEL, 0, &r->want_m, r->handle, r->frame + RIC_HDR,
                        (unsigned)(sizeof r->frame - RIC_HDR), &method);
    if (n > 0) {
      (void)send_part(r, RIC_PART_CANCEL); /* builds it again, with the queue's own session ids */
    } else {
      /* no cancel layout: end the session (ric_dispose), set it up again with the next guidance */
      (void)req_handle(r, RIC_M_DISPOSE);
      r->have_handle = 0;
      r->session_wanted = 0;
      enter(r, RS_CONNECTED);
    }
    r->shown = 0;
    r->st.shown = 0;
    r->sent_valid = 0;
    marker_remove(r);
    return;
  }
  for (i = 0; i < 4; i++) {
    int rc;
    if (!(r->dirty & order[i])) continue;
    rc = send_part(r, order[i]);
    if (rc == 0) return;                /* no room: the rest next tick */
    r->dirty &= ~(uint32_t)order[i];
  }
  r->sent_m = r->want_m;
  r->sent_valid = 1;
  r->shown = 1;
  r->st.shown = 1;
}

/* ---- the interface ------------------------------------------------------ */

static int ric_open(const struct chs_env *env, void **ctx)
{
  struct ric_ctx *r = &g_ric;
  char fam[32];
  const char *a;
  memset(r, 0, sizeof *r);
  if (env) r->env = *env;
  if (ric_sock_load() < 0) return -1;
  r->prof = 0;
  {
    /* CHS_RIC_CONTROLLER=factory: the navigation's controller even when the picture-in-picture back end asks for our own */
    const char *c = getenv("CHS_RIC_CONTROLLER");
    g_own_env = (uint8_t)(c && !strcmp(c, "factory") ? 1 : c && !strcmp(c, "own") ? 2 : 0);
  }
  if (r->env.pref && r->env.pref("family", fam, sizeof fam) == 0 && fam[0]) {
    const struct chs_profile *p = chs_profile_find(fam);
    if (p) {
      if (p->display[0].transport != CHS_TRANSPORT_SOMEIP && p->display[1].transport != CHS_TRANSPORT_SOMEIP) {
        RLOG(r, 1, "ric: family %s has no SOME/IP guidance", p->family);
        return -1;
      }
      r->prof = p;
      r->src = CHS_SRC_PROFILE;
      r->fam_pref = 1;
    }
  }
  if (!r->prof) {
    r->prof = chs_profile_generic(CHS_TRANSPORT_SOMEIP);
    r->src = CHS_SRC_GUESSED;
  }
  if (!r->prof) return -1;
  r->ip = RIC_DEFAULT_IP;
  r->ports[0] = RIC_DEFAULT_PORT;
  r->ports[1] = RIC_ALT_PORT;
  r->nports = 2;
  {
    char pl[64];
    if (r->env.pref && r->env.pref("ric_ports", pl, sizeof pl) == 0 && pl[0]) {
      uint16_t got[RIC_PORTS_MAX];
      uint8_t n = ric_parse_ports(pl, got), k;
      for (k = 0; k < n; k++) r->ports[k] = got[k];
      if (n) r->nports = n;
      else RLOG(r, 0, "ric: switch ric_ports \"%s\" is not a list of ports", pl);
    }
  }
  a = getenv("CHS_RIC_ADDR");
  if (a && *a) {
    char one[32];
    unsigned i = 0;
    uint16_t p0 = 0;
    while (a[i] && a[i] != ',' && i + 1 < sizeof one) {
      one[i] = a[i];
      i++;
    }
    one[i] = 0;
    if (ric_parse_addr(one, &r->ip, &p0) != 0) {
      RLOG(r, 0, "ric: CHS_RIC_ADDR \"%s\" is not a.b.c.d:port[,port...]", a);
      r->ip = RIC_DEFAULT_IP;
    } else {
      uint16_t more[RIC_PORTS_MAX];
      uint8_t n = a[i] == ',' ? ric_parse_ports(a + i + 1, more) : 0, k;
      r->ports[0] = p0;
      r->nports = 1;
      for (k = 0; k < n && r->nports < RIC_PORTS_MAX; k++) r->ports[r->nports++] = more[k];
    }
  }
  r->port_i = 0;
  r->port_found = 0;
  r->port = r->ports[0];
  r->codec = g_codec_next ? g_codec_next : &ric_codec_fw;
  r->fsrc = g_fsrc_next ? g_fsrc_next : &ric_factory_file;
  r->fsrc->start();
  r->fd = -1;
  r->backoff = BACKOFF_MIN_MS;
  r->session_wanted = 1;
  r->next_try = now_of(r);
  r->state = RS_IDLE;
  RLOG(r, 1, "ric: open, family %s, codec %s (complete %u)", r->prof->family, r->codec->name, (unsigned)r->codec->complete);
  *ctx = r;
  return 0;
}

static void ric_close(void *ctx)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  if (r->fd >= 0) {
    if (r->shown && !r->factory && r->have_handle) {
      r->dirty = RIC_PART_CANCEL;       /* best effort: one try, no waiting */
      guidance_flush(r);
      tx_flush(r);
    }
    ric_tcp_close(r->fd);
    r->fd = -1;
  }
  if (!r->shown) marker_remove(r);
}

static const char *ric_state_name(uint8_t s)
{
  static const char *const n[] = { "not connected", "connecting", "connected", "creating the session", "initializing", "open" };
  return s < 6 ? n[s] : "?";
}

/* where the guidance is: a line when an app's guidance arrives or ends and when ours goes onto or off the cluster, and every
 * 30 s (while connected or wanted) the session's state and the message counts, so that "the session opens, then nothing" shows
 * which step it stops at */
static void ric_log_flow(struct ric_ctx *r, uint32_t now)
{
  uint8_t want = r->want_m.active && !r->placeholder ? 1 : 0;
  if (want != r->want_logged) {
    r->want_logged = want;
    RLOG(r, 1, "ric: guidance %s (session %s%s)", want ? "arrived from an app" : "ended by the app", ric_state_name(r->state),
         r->factory ? ", BMW navigation guides: nothing is sent" : "");
  }
  if (r->shown != r->shown_logged) {
    r->shown_logged = r->shown;
    RLOG(r, 1, "ric: our guidance %s", r->shown ? "sent whole to the cluster (road, maneuver, lanes, distance)" : "off the cluster");
  }
  if (since(now, r->sum_next) < 0) return;
  r->sum_next = now + 30000u;
  if (r->state == RS_IDLE && !want && r->st.sent == r->sum_sent) return;
  RLOG(r, 1, "ric: 30 s: session %s, handle %s, guidance %s, ours on the cluster %s, BMW navigation %s, family %s | "
       "requests %u (+%u), answered %u (+%u), refused %u (+%u), drops %u",
       ric_state_name(r->state), r->have_handle ? "yes" : "no", want ? "wanted" : "none", r->shown ? "yes" : "no",
       r->factory ? "guides" : "idle", r->prof ? r->prof->family : "-", (unsigned)r->st.sent, (unsigned)(r->st.sent - r->sum_sent),
       (unsigned)r->st.answers, (unsigned)(r->st.answers - r->sum_answers), (unsigned)r->st.errors,
       (unsigned)(r->st.errors - r->sum_errors), (unsigned)r->st.drops);
  r->sum_sent = r->st.sent;
  r->sum_answers = r->st.answers;
  r->sum_errors = r->st.errors;
}

static void ric_tick(void *ctx)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  uint32_t now = now_of(r);
  unsigned i;

  ric_log_flow(r, now);

  /* factory */
  if (since(now, r->f_next) >= 0) {
    uint8_t f = r->fsrc->poll(now);
    r->f_next = now + RIC_FACTORY_POLL_MS;
    if (f != r->factory) {
      RLOG(r, 1, "ric: BMW navigation %s (displays %u)", f ? "guides" : "stopped", (unsigned)f);
      r->factory = f;
      r->st.factory = f;
      if (f) tx_drop_unsent(r);
      changed(r, CHS_CHG_FACTORY | CHS_CHG_CAPS);
      caps_check(r);
    }
  }

  /* connection */
  if (r->state == RS_IDLE) {
    if (since(now, r->next_try) >= 0) {
      r->fd = ric_tcp_start(r->ip, r->port);
      if (r->fd < 0) {
        next_port(r);
        r->next_try = now + r->backoff;
        r->backoff = r->backoff >= BACKOFF_MAX_MS / 2 ? BACKOFF_MAX_MS : r->backoff * 2u;
      } else {
        enter(r, RS_CONNECTING);
      }
    }
  }
  if (r->state == RS_CONNECTING) {
    if (ric_tcp_connected(r->fd)) {
      r->st.connects++;
      ric_rx_reset(&r->rx);
      tx_reset(r);
      if (!r->reached) RLOG(r, 1, "ric: cluster reached on port %u", (unsigned)r->port);
      r->reached = 1;
      r->port_found = 1;
      enter(r, RS_CONNECTED);
      r->t_state = now - STEP_RETRY_MS; /* set up the session at once */
    } else if (since(now, r->t_state) > (int32_t)CONNECT_TIMEOUT_MS) {
      drop_conn(r, "connect timed out");
    }
  }
  if (r->fd < 0 || r->state < RS_CONNECTED) return;

  read_all(r);
  if (r->fd < 0) return;

  /* session */
  if (!r->factory) {
    if (r->state == RS_CONNECTED && (r->session_wanted || r->want_m.active) &&
        since(now, r->t_state) >= (int32_t)STEP_RETRY_MS)
      start_session(r);
    else if (r->state == RS_CREATE && since(now, r->t_state) >= (int32_t)STEP_RETRY_MS) {
      if (req_create(r) == 0) r->t_state = now;
    } else if (r->state == RS_INIT && since(now, r->t_state) >= (int32_t)STEP_RETRY_MS) {
      if (req_handle(r, RIC_M_INITIALIZE) == 0) r->t_state = now;
    }
    guidance_flush(r);
  }
  tx_flush(r);
  if (r->fd < 0) return;

  /* a guidance call nobody answers: the connection is dead even if TCP has not noticed */
  for (i = 0; i < PEND_MAX; i++)
    if (r->pend[i].used && since(now, r->pend[i].at) > (int32_t)ANSWER_TIMEOUT_MS) {
      if (r->pend[i].method == RIC_M_CREATE || r->pend[i].method == RIC_M_INITIALIZE) {
        r->pend[i].used = 0;          /* the set-up steps are just repeated: the cluster may still be starting */
        continue;
      }
      drop_conn(r, "no answer");
      return;
    }
}

static void ric_caps(void *ctx, struct chs_caps *caps)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  unsigned d;
  int i;
  if (!r->reached) return;            /* no B006 here (yet): leave everything to the other back ends */
  for (i = 0; i < (int)sizeof caps->family - 1 && r->prof->family[i]; i++) caps->family[i] = r->prof->family[i];
  caps->family[i] = 0;
  for (d = 0; d < CHS_DISPLAYS; d++) {
    const struct chs_profile_display *pd = &r->prof->display[d];
    struct chs_display_caps *dc = &caps->display[d];
    struct chs_area_caps *ac = &dc->area[CHS_AREA_GUIDANCE];
    if (!guidance_display(r, (uint8_t)d)) continue;
    dc->installed = 1;
    dc->allowed = 1;
    dc->available = (uint8_t)(available(r) ? 1 : 0);
    dc->transport = CHS_TRANSPORT_SOMEIP;
    dc->most_tx = 0xFF;
    dc->factory = (uint8_t)((r->factory >> d) & 1u);
    dc->source = r->src;
    dc->either_or = pd->either_or;
    dc->width = pd->width;
    dc->height = pd->height;
    ac->installed = CHS_KIND_GUIDANCE;
    ac->allowed = CHS_KIND_GUIDANCE;  /* coding is not visible on this transport */
    ac->available = (uint8_t)(available(r) ? CHS_KIND_GUIDANCE : 0);
    ac->shares = pd->area[CHS_AREA_GUIDANCE].shares;
  }
}

static const struct chs_profile *ric_profile(void *ctx) { return ((struct ric_ctx *)ctx)->prof; }

static int ric_area_info(void *ctx, uint8_t d, uint8_t a, struct chs_area_info *out)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  const struct chs_profile_area *pa;
  if (d >= CHS_DISPLAYS || a >= CHS_AREAS) return CHS_E_ARG;
  memset(out, 0, sizeof *out);
  out->source = r->src;
  if (a != CHS_AREA_GUIDANCE || !guidance_display(r, d)) return CHS_OK;
  pa = &r->prof->display[d].area[a];
  out->installed = r->reached ? CHS_KIND_GUIDANCE : 0;
  out->allowed = out->installed;
  out->available = (uint8_t)(available(r) ? CHS_KIND_GUIDANCE : 0);
  out->width = pa->box.w;
  out->height = pa->box.h;
  out->text_slots = pa->text_slots;
  out->text_chars = pa->text_chars;
  out->lanes = pa->lanes;
  out->refresh_ms = pa->refresh_ms;
  return CHS_OK;
}

static int ric_bitmap_probe(void *ctx, uint8_t d, uint8_t a, struct chs_bitmap_info *out)
{
  (void)ctx; (void)d; (void)a;
  memset(out, 0, sizeof *out); /* pictures go through the picture-in-picture back end */
  return 1;
}

static int ric_factory_active(void *ctx, uint8_t d)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  return d < CHS_DISPLAYS ? (int)((r->factory >> d) & 1u) : 0;
}

/* The cluster shows the picture-in-picture sink only inside a guidance view (docs/PIP_MODELS.md section 7). While the
 * picture-in-picture back end holds one (ric_session_hold) and no app guides, this empty view stands in: a turn in 0 m
 * with no road, which the picture covers. An app's guidance replaces it and, when that ends, it comes back. */
static void placeholder_on(struct ric_ctx *r)
{
  struct ric_model m;
  struct chs_guidance g;
  if (!r->prof || !r->codec->complete) return;
  /* A left turn in 0 m and no road: the emulated cluster shows the picture only with a distance model (a guidance with the
   * distance left out, ric_model.no_dist, or with a blank road, drew nothing there; docs/PIP_MODELS.md section 8, run n1-n5).
   * The distance model goes with an empty text and its bar hidden (blank_dist, NBT-AAD's way), so the map shows alone
   * instead of over a "0 m" box. The picture covers the arrow. */
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE;
  g.maneuver = CHS_MAN_TURN;
  g.direction = CHS_DIR_LEFT;
  g.raw_type = 0xFFFF;
  g.index = 1;
  ric_map(&g, &m);
  m.element = r->element;
  m.blank_dist = 1;
  r->dirty &= ~(uint32_t)RIC_PART_CANCEL;
  r->dirty |= r->sent_valid ? ric_model_diff(&m, &r->sent_m) : RIC_PARTS_ALL;
  r->want_m = m;
  r->session_wanted = 1;
  r->placeholder = 1;
  guidance_flush(r);
  tx_flush(r);
}

static int app_wants(const struct ric_ctx *r)
{
  unsigned i;
  for (i = 0; i < CHS_DISPLAYS; i++)
    if (r->want[i]) return 1;
  return 0;
}

static int ric_show_guidance(void *ctx, uint8_t d, const struct chs_guidance *g)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  struct ric_model m;
  unsigned i;
  if (!g || !guidance_display(r, d)) return CHS_E_UNSUPPORTED;
  if (!r->codec->complete) return CHS_E_UNSUPPORTED;
  ric_map(g, &m);
  m.element = r->element;
  if (!m.active) {
    r->want[d] = 0;
    for (i = 0; i < CHS_DISPLAYS; i++)
      if (r->want[i]) return CHS_OK;   /* still wanted on the other display */
    if (r->hold) {
      placeholder_on(r);               /* the picture still plays: the empty view stays */
      return CHS_OK;
    }
    if (r->shown || r->sent_valid) r->dirty = RIC_PART_CANCEL;
    r->want_m.active = 0;
    r->placeholder = 0;
    return CHS_OK;
  }
  r->want[d] = 1;
  r->placeholder = 0;
  /* one guidance session for the whole car: the cluster decides where it draws */
  r->dirty &= ~(uint32_t)RIC_PART_CANCEL;
  r->dirty |= r->sent_valid ? ric_model_diff(&m, &r->sent_m) : RIC_PARTS_ALL;
  r->want_m = m;
  r->session_wanted = 1;
  guidance_flush(r);
  tx_flush(r);
  return CHS_OK;
}

static int ric_unsupported_b(void *ctx, uint8_t d, uint8_t a, const struct chs_picture *p, struct chs_limit *lim)
{
  (void)ctx; (void)d; (void)a; (void)p; (void)lim;
  return CHS_E_UNSUPPORTED;
}

static int ric_unsupported_v(void *ctx, uint8_t d, uint8_t a, const struct chs_video *v)
{
  (void)ctx; (void)d; (void)a; (void)v;
  return CHS_E_UNSUPPORTED;
}

static void ric_video_stop(void *ctx, uint8_t d, uint8_t a) { (void)ctx; (void)d; (void)a; }

static int ric_busy(void *ctx, uint8_t d, uint8_t a)
{
  (void)d;
  return a == CHS_AREA_GUIDANCE && ((struct ric_ctx *)ctx)->tx_have != 0;
}

static void ric_clear(void *ctx, uint8_t d, uint8_t a)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  unsigned i;
  if (a != CHS_AREA_GUIDANCE || d >= CHS_DISPLAYS) return;
  r->want[d] = 0;
  for (i = 0; i < CHS_DISPLAYS; i++)
    if (r->want[i]) return;
  if (r->hold) {
    placeholder_on(r);
    return;
  }
  r->want_m.active = 0;
  r->placeholder = 0;
  if (r->shown || r->sent_valid) r->dirty = RIC_PART_CANCEL;
  else r->dirty = 0;
  guidance_flush(r);
  tx_flush(r);
}

static void ric_forget(void *ctx, uint8_t d)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  (void)d;
  /* BMW's navigation may have ended or replaced the instance: set the session up again and send everything */
  r->sent_valid = 0;
  r->shown = 0;
  r->dirty = r->want_m.active ? RIC_PARTS_ALL : 0;
  if (r->fd >= 0 && r->state >= RS_CONNECTED) {
    r->have_handle = 0;
    pend_clear(r);
    enter(r, RS_CONNECTED);
    r->t_state = now_of(r) - STEP_RETRY_MS;
  }
}

static int ric_navi_here(void *ctx, uint8_t d)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  if (!guidance_display(r, d)) return 0;
  /* Either-or (g30-high): the HMI's switch between cluster panel and HUD (TS_Navi_Switch, signals 0x1FD / 0x1BF,
   * g30-high.md section 7.6) is not visible on B006. The display sink of B009 follows it (docs/PIP_MODELS.md:
   * selection 0 HUD while the HUD guides, 1 cluster): when the picture-in-picture back end has seen it, that
   * decides; else the cluster is reported as the place. */
  if (r->prof->display[d].either_or) {
    if (g_sink == 0) return d == CHS_DISPLAY_HUD;
    if (g_sink == 1) return d == CHS_DISPLAY_CLUSTER;
    return d == CHS_DISPLAY_CLUSTER;
  }
  return 1;
}

static void ric_leave_marker(void *ctx)
{
  struct ric_ctx *r = (struct ric_ctx *)ctx;
  r->marker_wanted = 1;
  marker_write(r);
}

void ric_get_stats(struct ric_stats *s)
{
  *s = g_ric.st;
  s->state = g_ric.state;
  s->factory = g_ric.factory;
}

/* ---- the shared session (ric_session.h) -------------------------------- */

int ric_session_ready(void)
{
  struct ric_ctx *r = &g_ric;
  return r->prof && r->fd >= 0 && r->state == RS_OPEN && r->have_handle && !r->factory;
}

uint32_t ric_session_handle(void) { return g_ric.have_handle ? g_ric.handle : 0; }

int ric_session_preinit(void) { return g_ric.preinit; }

void ric_session_own_controller(uint8_t on) { g_own = on ? 1 : 0; }

void ric_session_prehook(void (*before_init)(void *user), void *user)
{
  g_prehook = before_init;
  g_prehook_user = user;
}

int ric_session_guiding(void)
{
  struct ric_ctx *r = &g_ric;
  return ric_session_ready() && r->shown && r->sent_valid && r->want_m.active;
}

void ric_session_hold(uint8_t on)
{
  struct ric_ctx *r = &g_ric;
  on = on ? 1 : 0;
  if (r->hold == on) return;
  r->hold = on;
  if (on) {
    if (!r->want_m.active) placeholder_on(r);
    return;
  }
  if (r->placeholder && !app_wants(r)) {
    r->placeholder = 0;
    r->want_m.active = 0;
    if (r->shown || r->sent_valid) r->dirty = RIC_PART_CANCEL;
    else r->dirty = 0;
    guidance_flush(r);
    tx_flush(r);
  }
}

int ric_session_can_open(void)
{
  struct ric_ctx *r = &g_ric;
  return r->prof && r->reached && !r->factory && r->codec->complete;
}

uint8_t ric_session_factory(void) { return g_ric.factory; }

const struct chs_profile *ric_session_profile(void) { return g_ric.prof; }

int ric_session_request(uint16_t method, const uint8_t *payload, unsigned n)
{
  struct ric_ctx *r = &g_ric;
  int pre = r->preinit && r->prof && r->fd >= 0 && r->have_handle && !r->factory;
  if ((!pre && !ric_session_ready()) || n > sizeof r->frame - RIC_HDR) return -1;
  memcpy(r->frame + RIC_HDR, payload, n);
  if (request(r, method, n) < 0) return -1;
  tx_flush(r);
  return 0;
}

unsigned ric_session_room(void)
{
  struct ric_ctx *r = &g_ric;
  if (r->tx_n >= TX_MSGS || r->tx_have >= TX_MAX) return 0;
  return TX_MAX - r->tx_have;
}

void ric_session_element(uint32_t id)
{
  struct ric_ctx *r = &g_ric;
  struct ric_model m;
  if (r->element == id) return;
  r->element = id;
  if (!r->prof || !r->want_m.active) return;
  m = r->want_m;
  m.element = id;
  r->dirty &= ~(uint32_t)RIC_PART_CANCEL;
  r->dirty |= r->sent_valid ? ric_model_diff(&m, &r->sent_m) : RIC_PARTS_ALL;
  r->want_m = m;
  guidance_flush(r);
  tx_flush(r);
}

void ric_session_hook(void (*on_open)(void *user), void *user)
{
  g_hook = on_open;
  g_hook_user = user;
}

void ric_session_sink(uint8_t selection) { g_sink = selection; }

void ric_session_sink_size(uint8_t display, uint16_t w, uint16_t h)
{
  struct ric_ctx *r = &g_ric;
  const struct chs_profile *hit = 0;
  unsigned i, n = 0;
  /* the second observable that names a family (the first: double answers, double_seen) */
  if (!r->prof || r->fam_pref || display >= CHS_DISPLAYS || !w || !h) return;
  for (i = 0; i < chs_profile_count(); i++) {
    const struct chs_profile *p = chs_profile_at(i);
    const struct chs_profile_area *a;
    if (!p || p->display[display].transport != CHS_TRANSPORT_SOMEIP) continue;
    a = &p->display[display].area[CHS_AREA_MAP];
    if ((a->kinds & CHS_KIND_VIDEO) && a->bmp.video == 1 && a->bmp.video_w == w && a->bmp.video_h == h) {
      hit = p;
      n++;
    }
  }
  if (n != 1 || hit == r->prof) return;
  r->prof = hit;
  r->src = CHS_SRC_MEASURED;
  RLOG(r, 1, "ric: family %s (measured: display sink %ux%u)", hit->family, (unsigned)w, (unsigned)h);
  changed(r, CHS_CHG_CAPS);
}

const struct chs_backend chs_backend_ric = {
  "someip-ric",
  ric_open, ric_close, ric_tick,
  ric_caps, ric_profile, ric_area_info, ric_bitmap_probe,
  ric_factory_active,
  ric_show_guidance, 0 /* show_drawing: this unit draws guidance itself */, ric_unsupported_b,
  ric_unsupported_v, ric_unsupported_v, ric_video_stop,
  ric_busy,
  ric_clear, ric_forget,
  ric_navi_here,
  ric_leave_marker,
  0, /* seen: the factory session's own route start / stop is the sign here */
};
