/* clusterhud_client.c - the client library (package A).
 *
 * One allocation (chs_open), no threads, no blocking, no floating point, no
 * division by a variable. The library keeps the latest claims, urgency,
 * guidance and drawings so it can resend them to a service that came back (the
 * drawings are kept in the one allocation of chs_open, 5.2 KB per display and
 * area, not re-read from the shared files: the service removes those with the
 * session); it keeps answers to the questions apps ask so that asking is cheap.
 *
 * Reading of the contract that is not spelled out in docs/PROTOCOL.md:
 *  - Content calls return as soon as the datagram is out. A refusal that comes
 *    in the ACK arrives as CHS_EV_REFUSED (and chs_last_limit for TOO_BIG).
 *    chs_claim additionally checks the cached chs_caps, when there is one, and
 *    returns UNSUPPORTED / NOT_ALLOWED at once.
 *  - State set before the WELCOME is kept and sent with it.
 *  - Questions (caps, area, probe) go out with session 0; they work without a
 *    session. Preferences need the session.
 *  - The shared-file magic is CHS_MAGIC.
 */
#include "../port/chs_port.h"
#include "clusterhud.h"
#include "chs_wire.h"
#include "net.h"
#include "spawn.h"

#define EVQ        16
#define PENDQ      16
#define PREFC      4
#define HELLO_MS   250   /* HELLO resend while no WELCOME */
#define SPAWN_MS   300   /* silence before the service is started */
#define NOSVC_MS   3000  /* after the spawn, no WELCOME this long: give up reporting OK */
#define SILENT_MS  2500  /* nothing heard from a welcomed service: it is gone */
#define ASK_MS     500   /* a question unanswered this long is asked again */
#define CAPS_MS    5000
#define SHM_MAX    (8u * 1024u * 1024u)
#define KINDS_ALL  (CHS_KIND_GUIDANCE | CHS_KIND_DRAWING | CHS_KIND_BITMAP | CHS_KIND_VIDEO)
#define DRAW_BIT   6 /* shm_made: bits 0..5 bitmap/video files, 6..11 drawing files */

#define ST_HELLO 0
#define ST_READY 1

#define SHM_DEFAULT CHS_SHM_DEFAULT
/* the shared-file directory: one limit for the library and the service (CHS_SHM_DIR_MAX, src/port/chs_port.h), checked at chs_open */
typedef char chs_shm_default_fits[(sizeof SHM_DEFAULT <= CHS_SHM_DIR_MAX) ? 1 : -1];

/* The wire sizes this file relies on; the headers check the others. */
#define SZ_CHECK(name, t, bytes) typedef char chs_sz_##name[(sizeof(t) == (bytes)) ? 1 : -1]
SZ_CHECK(hello, struct chs_m_hello, 24);
SZ_CHECK(welcome, struct chs_m_welcome, 16);
SZ_CHECK(ack, struct chs_m_ack, 20);
SZ_CHECK(event, struct chs_m_event, 24);
SZ_CHECK(where, struct chs_m_where, 12);
SZ_CHECK(draw, struct chs_m_draw, 12);
SZ_CHECK(area, struct chs_m_area, 140);
SZ_CHECK(probe, struct chs_m_probe, 60);
SZ_CHECK(pref, struct chs_m_pref, 192);
SZ_CHECK(shm, struct chs_shm_hdr, 16);

struct q_state { uint8_t valid, asking, stale, final; uint32_t t; };
struct claim_st { uint8_t valid, kinds; uint32_t flags; };
struct urg_st { uint8_t level; uint32_t ms, t; };
struct pend_st { uint32_t seq; uint8_t display, area, used, type; };
struct draw_st { uint8_t valid, sent; uint32_t seq; struct chs_drawing d; };
struct pref_st { uint8_t used; struct q_state q; char key[32]; char value[160]; };

struct chs {
  struct chs_net net;
  int      fd;
  uint32_t session, epoch, seq, abi, pid;
  uint8_t  state, restarting, spawned, spawn_failed, nosvc, abi_err, caps_wanted, have_limit;
  uint32_t now, hello_t0, last_hello, last_tx, last_rx, spawn_t;
  uint16_t shm_made;           /* bit d*3+a: a shared file this session created */
  char     app[16];
  char     shm[CHS_SHM_DIR_MAX];

  struct claim_st claim[CHS_DISPLAYS][CHS_AREAS];
  struct urg_st   urg[CHS_DISPLAYS][CHS_AREAS];
  uint8_t         guid_valid;
  uint32_t        guid_t;      /* when the app last called chs_guidance */
  struct chs_guidance guid;
  struct draw_st  draw[CHS_DISPLAYS][CHS_AREAS];

  struct chs_drawing draw_old; /* chs_draw's copy of the stored drawing while the new one is written (not on the app's stack: 5 KB) */

  struct chs_limit limit;
  struct chs_event evq[EVQ];
  uint8_t  ev_head, ev_n;
  struct pend_st pend[PENDQ];
  uint8_t  pend_next;

  struct q_state caps_q;
  struct chs_caps caps;
  struct q_state area_q[CHS_DISPLAYS * CHS_AREAS];
  struct chs_area_info area[CHS_DISPLAYS * CHS_AREAS];
  struct q_state probe_q[CHS_DISPLAYS * CHS_AREAS];
  struct chs_bitmap_info probe[CHS_DISPLAYS * CHS_AREAS];
  struct q_state ovl_q[CHS_DISPLAYS * CHS_AREAS];
  struct chs_overlay_info ovl[CHS_DISPLAYS * CHS_AREAS];
  struct pref_st pref[PREFC];
  uint8_t  pref_next;

  uint8_t  txbuf[CHS_MAX_DGRAM];
  uint8_t  rxbuf[CHS_MAX_DGRAM + 64];
};

/* ---- small helpers ------------------------------------------------------ */

static uint32_t clock_ms(void)
{
  struct timespec ts;
  uint32_t f;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  /* nsec / 1e6 without a division: (nsec / 1024) * 1074 / 2^20 */
  f = (((uint32_t)ts.tv_nsec >> 10) * 1074u) >> 20;
  if (f > 999u) f = 999u;
  return (uint32_t)ts.tv_sec * 1000u + f;
}

static uint32_t since(uint32_t now, uint32_t t) { return now - t; }

/* Keeps a fixed char array NUL terminated and cut at a UTF-8 character
 * boundary, clears the bytes after it. cap includes the NUL. */
static void cut_field(char *s, uint32_t cap)
{
  uint32_t n = 0, i, need;
  unsigned char lead;
  while (n < cap && s[n]) n++;
  if (n >= cap) n = cap - 1;
  if (n > 0) {
    i = n - 1;
    while (i > 0 && ((unsigned char)s[i] & 0xC0u) == 0x80u) i--;
    lead = (unsigned char)s[i];
    if (lead < 0x80u) need = 1;
    else if ((lead & 0xE0u) == 0xC0u) need = 2;
    else if ((lead & 0xF0u) == 0xE0u) need = 3;
    else if ((lead & 0xF8u) == 0xF0u) need = 4;
    else need = 1; /* stray continuation byte: keep what the app wrote */
    if (i + need > n) n = i;
  }
  memset(s + n, 0, cap - n);
}

static int key_ok(const char *k)
{
  uint32_t n = 0;
  if (!k) return 0;
  while (k[n]) {
    char ch = k[n];
    if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) return 0;
    if (++n > 31) return 0;
  }
  return n >= 1;
}

static int where_ok(uint8_t display, uint8_t area) { return display < CHS_DISPLAYS && area < CHS_AREAS; }

/* ---- sending ------------------------------------------------------------ */

static uint32_t tx(struct chs *c, uint16_t type, uint32_t session, const void *p, uint32_t n)
{
  struct chs_hdr h;
  if (++c->seq == 0) c->seq = 1;
  h.magic = CHS_MAGIC;
  h.version = CHS_WIRE_VERSION;
  h.type = type;
  h.session = session;
  h.seq = c->seq;
  memcpy(c->txbuf, &h, sizeof h);
  if (n) memcpy(c->txbuf + sizeof h, p, n);
  chs_net_send(&c->net, c->txbuf, (unsigned)(sizeof h + n));
  c->last_tx = c->now;
  return c->seq;
}

/* A request that has an ACK worth watching: remember where it was about. */
static void send_req(struct chs *c, uint16_t type, const void *p, uint32_t n, uint8_t display, uint8_t area)
{
  uint32_t seq;
  struct pend_st *e;
  if (c->state != ST_READY) return;
  seq = tx(c, type, c->session, p, n);
  e = &c->pend[c->pend_next];
  c->pend_next = (uint8_t)((c->pend_next + 1) % PENDQ); /* constant modulo */
  e->seq = seq; e->display = display; e->area = area; e->used = 1; e->type = (uint8_t)type;
}

static void send_hello(struct chs *c)
{
  struct chs_m_hello m;
  memset(&m, 0, sizeof m);
  memcpy(m.app, c->app, sizeof m.app);
  m.abi = c->abi;
  m.pid = c->pid;
  tx(c, CHS_M_HELLO, 0, &m, sizeof m);
  c->last_hello = c->now;
}

static void send_where(struct chs *c, uint16_t type, uint8_t d, uint8_t a, uint8_t kinds, uint8_t level, uint32_t flags, uint32_t ms)
{
  struct chs_m_where m;
  memset(&m, 0, sizeof m);
  m.display = d; m.area = a; m.kinds = kinds; m.level = level; m.flags = flags; m.ms = ms;
  send_req(c, type, &m, sizeof m, d, a);
}

static void send_urgent(struct chs *c, uint8_t d, uint8_t a, uint32_t ms)
{
  if (ms > CHS_URGENT_MAX_MS) ms = CHS_URGENT_MAX_MS;
  send_where(c, CHS_M_URGENT, d, a, 0, c->urg[d][a].level, 0, ms);
}

static int send_draw(struct chs *c, uint8_t d, uint8_t a);

/* Everything the app has said that the service must know again. */
static void resend_state(struct chs *c)
{
  uint8_t d, a;
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) {
      if (c->claim[d][a].valid)
        send_where(c, CHS_M_CLAIM, d, a, c->claim[d][a].kinds, 0, c->claim[d][a].flags, 0);
      if (c->draw[d][a].valid) send_draw(c, d, a); /* a drawing stays until replaced, so it is replayed */
      if (c->urg[d][a].level) {
        uint32_t used = since(c->now, c->urg[d][a].t);
        if (used < c->urg[d][a].ms) send_urgent(c, d, a, c->urg[d][a].ms - used);
        else c->urg[d][a].level = 0;
      }
    }
  /* guidance the app stopped repeating is not replayed after a restart: it would count as fresh again */
  if (c->guid_valid && since(c->now, c->guid_t) <= CHS_GUIDANCE_FRESH_MS) send_req(c, CHS_M_GUIDANCE, &c->guid, sizeof c->guid, 0xFF, 0xFF);
}

/* ---- events ------------------------------------------------------------- */

static void push_event(struct chs *c, uint8_t type, uint8_t display, uint8_t area, uint8_t detail, const char *app)
{
  struct chs_event *e;
  if (c->ev_n == EVQ) { c->ev_head = (uint8_t)((c->ev_head + 1) % EVQ); c->ev_n--; } /* drop the oldest */
  e = &c->evq[(c->ev_head + c->ev_n) % EVQ];
  memset(e, 0, sizeof *e);
  e->type = type; e->display = display; e->area = area; e->detail = detail;
  if (app) {
    uint32_t i;
    for (i = 0; i + 1 < sizeof e->app && app[i]; i++) e->app[i] = app[i];
  }
  c->ev_n++;
}

/* ---- questions ---------------------------------------------------------- */

static int q_due(const struct q_state *q, uint32_t now, uint32_t refresh)
{
  if (!q->valid) return !q->asking || since(now, q->t) >= ASK_MS;
  if (q->stale) return 1;
  return refresh && since(now, q->t) >= refresh;
}

static void q_sent(struct q_state *q, uint32_t now) { q->asking = 1; q->stale = 0; q->t = now; }

static void ask_caps(struct chs *c) { tx(c, CHS_M_CAPS_REQ, 0, 0, 0); q_sent(&c->caps_q, c->now); }

static void ask_where(struct chs *c, uint16_t type, uint8_t d, uint8_t a, struct q_state *q)
{
  struct chs_m_where m;
  memset(&m, 0, sizeof m);
  m.display = d; m.area = a;
  tx(c, type, 0, &m, sizeof m);
  q_sent(q, c->now);
}

/* OVERLAY_REQ needs the session (the answer is about this session's claim): only once there is one */
static void ask_ovl(struct chs *c, uint8_t d, uint8_t a)
{
  struct chs_m_where m;
  uint32_t i = (uint32_t)d * CHS_AREAS + a;
  if (c->state != ST_READY) return;
  memset(&m, 0, sizeof m);
  m.display = d; m.area = a;
  tx(c, CHS_M_OVERLAY_REQ, c->session, &m, sizeof m);
  q_sent(&c->ovl_q[i], c->now);
}

static void ask_pref(struct chs *c, struct pref_st *p)
{
  struct chs_m_pref m;
  memset(&m, 0, sizeof m);
  memcpy(m.key, p->key, sizeof m.key);
  tx(c, CHS_M_PREF_GET, c->session, &m, sizeof m);
  q_sent(&p->q, c->now);
}

static void mark_stale(struct chs *c)
{
  uint32_t i;
  if (c->caps_q.valid) c->caps_q.stale = 1; else c->caps_q.asking = 0;
  for (i = 0; i < CHS_DISPLAYS * CHS_AREAS; i++) {
    if (c->area_q[i].valid) c->area_q[i].stale = 1; else c->area_q[i].asking = 0;
    if (c->probe_q[i].valid) c->probe_q[i].stale = 1; else c->probe_q[i].asking = 0;
    if (c->ovl_q[i].valid) c->ovl_q[i].stale = 1; else c->ovl_q[i].asking = 0;
  }
}

/* ---- session ------------------------------------------------------------ */

static void lose_session(struct chs *c, int silent)
{
  c->state = ST_HELLO;
  c->restarting = 1;
  c->hello_t0 = c->now;
  if (silent) { c->spawned = 0; c->spawn_failed = 0; c->nosvc = 0; }
  send_hello(c);
}

/* A new epoch in any datagram of a welcomed session means a new service. */
static int epoch_changed(struct chs *c, uint32_t epoch)
{
  if (c->state == ST_READY && epoch && c->epoch && epoch != c->epoch) {
    lose_session(c, 0);
    return 1;
  }
  return 0;
}

static void on_welcome(struct chs *c, const struct chs_hdr *h, const struct chs_m_welcome *w)
{
  c->session = h->session;
  c->epoch = w->epoch;
  c->state = ST_READY;
  c->nosvc = 0;
  c->last_tx = c->now;
  resend_state(c);
  mark_stale(c);
  if (c->restarting) {
    c->restarting = 0;
    push_event(c, CHS_EV_RESTARTED, 0, 0, 0, 0);
  }
}

/* CHS_EV_REFUSED names the refused call (include/clusterhud.h struct chs_event): the five content and claim calls; "" for any other
 * (a refused preference or urgency) and for an answer whose request is no longer known */
static const char *call_name(uint8_t type)
{
  switch (type) {
  case CHS_M_CLAIM: return "claim";
  case CHS_M_GUIDANCE: return "guidance";
  case CHS_M_DRAW: return "draw";
  case CHS_M_BITMAP: return "bitmap";
  case CHS_M_VIDEO: return "video";
  default: return "";
  }
}

static void on_ack(struct chs *c, const struct chs_hdr *h, const struct chs_m_ack *a)
{
  uint32_t i;
  if (c->state != ST_READY) {
    if (a->code == CHS_E_ABI) c->abi_err = 1;
    return;
  }
  if (epoch_changed(c, a->epoch)) return;
  if (a->code == CHS_E_NOSVC) { lose_session(c, 0); return; }
  if (a->code == CHS_E_ABI) { c->abi_err = 1; return; }
  if (a->code == CHS_E_TOO_BIG || (a->code == CHS_E_UNSUPPORTED && a->limit.what)) { c->limit = a->limit; c->have_limit = 1; }
  if (a->code < 0) {
    uint8_t d = 0xFF, ar = 0xFF, type = 0;
    for (i = 0; i < PENDQ; i++)
      if (c->pend[i].used && c->pend[i].seq == h->seq) {
        d = c->pend[i].display; ar = c->pend[i].area; type = c->pend[i].type; c->pend[i].used = 0;
        /* a refused drawing is not replayed after a restart (a newer one, with another seq, stays) */
        if (c->pend[i].type == CHS_M_DRAW && d < CHS_DISPLAYS && ar < CHS_AREAS && c->draw[d][ar].seq == h->seq)
          c->draw[d][ar].valid = 0;
        break;
      }
    push_event(c, CHS_EV_REFUSED, d, ar, (uint8_t)(-a->code), call_name(type));
  }
}

static void on_event(struct chs *c, const struct chs_m_event *m)
{
  if (c->state != ST_READY) return;
  if (epoch_changed(c, m->epoch)) return;
  push_event(c, m->ev.type, m->ev.display, m->ev.area, m->ev.detail, m->ev.app);
  if (m->ev.type == CHS_EV_CAPS_CHANGED) mark_stale(c);
  else if ((m->ev.detail & CHS_EVD_OVERLAY) && where_ok(m->ev.display, m->ev.area)) { /* where the overlay stands changed */
    uint32_t i = (uint32_t)m->ev.display * CHS_AREAS + m->ev.area;
    if (c->ovl_q[i].valid) c->ovl_q[i].stale = 1;
  }
}

static void on_datagram(struct chs *c, const uint8_t *buf, uint32_t n)
{
  struct chs_hdr h;
  const uint8_t *p = buf + sizeof h;
  uint32_t pl;
  if (n < sizeof h) return;
  memcpy(&h, buf, sizeof h);
  if (h.magic != CHS_MAGIC || h.version != CHS_WIRE_VERSION) return;
  pl = n - (uint32_t)sizeof h;
  c->last_rx = c->now;

  switch (h.type) {
  case CHS_M_WELCOME: {
    struct chs_m_welcome w;
    if (pl != sizeof w || c->state != ST_HELLO) return;
    memcpy(&w, p, sizeof w);
    on_welcome(c, &h, &w);
    break;
  }
  case CHS_M_ACK: {
    struct chs_m_ack a;
    if (pl != sizeof a) return;
    memcpy(&a, p, sizeof a);
    on_ack(c, &h, &a);
    break;
  }
  case CHS_M_EVENT: {
    struct chs_m_event m;
    if (pl != sizeof m) return;
    memcpy(&m, p, sizeof m);
    on_event(c, &m);
    break;
  }
  case CHS_M_CAPS:
    if (pl < sizeof c->caps) return; /* a newer service may send more */
    memcpy(&c->caps, p, sizeof c->caps);
    c->caps_q.valid = 1; c->caps_q.asking = 0; c->caps_q.stale = 0;
    break;
  case CHS_M_AREA: {
    struct chs_m_area m;
    if (pl != sizeof m) return;
    memcpy(&m, p, sizeof m);
    if (where_ok(m.display, m.area)) {
      uint32_t i = (uint32_t)m.display * CHS_AREAS + m.area;
      c->area[i] = m.info;
      c->area_q[i].valid = 1; c->area_q[i].asking = 0;
    }
    break;
  }
  case CHS_M_PROBE: {
    struct chs_m_probe m;
    if (pl != sizeof m) return;
    memcpy(&m, p, sizeof m);
    if (where_ok(m.display, m.area)) {
      uint32_t i = (uint32_t)m.display * CHS_AREAS + m.area;
      if (c->probe_q[i].valid && c->probe_q[i].final && !m.final) break; /* late profile answer */
      c->probe[i] = m.info;
      c->probe_q[i].valid = 1; c->probe_q[i].asking = 0; c->probe_q[i].final = m.final ? 1 : 0;
    }
    break;
  }
  case CHS_M_OVERLAY: {
    struct chs_m_overlay m;
    if (pl != sizeof m) return;
    memcpy(&m, p, sizeof m);
    if (where_ok(m.display, m.area)) {
      uint32_t i = (uint32_t)m.display * CHS_AREAS + m.area;
      m.info.base_app[sizeof m.info.base_app - 1] = 0;
      c->ovl[i] = m.info;
      c->ovl_q[i].valid = 1; c->ovl_q[i].asking = 0;
    }
    break;
  }
  case CHS_M_PREF: {
    struct chs_m_pref m;
    uint32_t i;
    if (pl != sizeof m) return;
    memcpy(&m, p, sizeof m);
    m.key[sizeof m.key - 1] = 0;
    m.value[sizeof m.value - 1] = 0;
    for (i = 0; i < PREFC; i++)
      if (c->pref[i].used && strcmp(c->pref[i].key, m.key) == 0) {
        memcpy(c->pref[i].value, m.value, sizeof m.value);
        c->pref[i].q.valid = 1; c->pref[i].q.asking = 0;
      }
    break;
  }
  default:
    break;
  }
}

static void drain(struct chs *c)
{
  int i, n;
  for (i = 0; i < 64; i++) {
    n = chs_net_recv(&c->net, c->rxbuf, sizeof c->rxbuf);
    if (n <= 0) break;
    on_datagram(c, c->rxbuf, (uint32_t)n);
  }
}

/* Every public call starts here: read, heartbeat, hello, start the service. */
static void tick(struct chs *c)
{
  uint32_t i;
  c->now = clock_ms();
  drain(c);
  if (c->state == ST_READY) {
    if (since(c->now, c->last_rx) >= SILENT_MS) lose_session(c, 1);
    else if (since(c->now, c->last_tx) >= CHS_BEAT_MS) tx(c, CHS_M_BEAT, c->session, 0, 0);
  }
  if (c->state == ST_HELLO) {
    if (since(c->now, c->last_hello) >= (c->nosvc ? 1000u : HELLO_MS)) send_hello(c);
    if (!c->spawned && !c->spawn_failed && since(c->now, c->hello_t0) >= SPAWN_MS) {
      if (chs_spawn_service() == 0) { c->spawned = 1; c->spawn_t = c->now; }
      else c->spawn_failed = 1;
    }
    if (c->spawn_failed || (c->spawned && since(c->now, c->spawn_t) >= NOSVC_MS)) c->nosvc = 1;
  }
  if (c->caps_wanted && q_due(&c->caps_q, c->now, CAPS_MS)) ask_caps(c);
  /* stale answers (after a restart or CAPS_CHANGED) are refreshed once */
  for (i = 0; i < CHS_DISPLAYS * CHS_AREAS; i++) {
    uint8_t d = (uint8_t)(i >= CHS_AREAS), a = (uint8_t)(i - (d ? CHS_AREAS : 0));
    if (c->area_q[i].valid && c->area_q[i].stale) ask_where(c, CHS_M_AREA_REQ, d, a, &c->area_q[i]);
    if (c->probe_q[i].valid && c->probe_q[i].stale) ask_where(c, CHS_M_PROBE_REQ, d, a, &c->probe_q[i]);
    if (c->ovl_q[i].valid && c->ovl_q[i].stale && c->claim[d][a].valid && (c->claim[d][a].flags & CHS_CLAIM_OVERLAY))
      ask_ovl(c, d, a);
  }
}

static int status(const struct chs *c)
{
  if (c->abi_err) return CHS_E_ABI;
  if (c->state != ST_READY && c->nosvc) return CHS_E_NOSVC;
  return CHS_OK;
}

/* ---- open / close / poll ------------------------------------------------ */

#ifdef CHS_HOST
static uint32_t parse_u(const char *s, uint32_t dflt)
{
  uint32_t v = 0;
  if (!s || !*s) return dflt;
  while (*s >= '0' && *s <= '9') v = v * 10u + (uint32_t)(*s++ - '0');
  return v ? v : dflt;
}
#endif

static void copy_str(char *dst, uint32_t cap, const char *s)
{
  uint32_t n = 0;
  while (s[n] && n < cap - 1) { dst[n] = s[n]; n++; }
  dst[n] = 0;
}

chs_t *chs_open(const char *app_id, uint32_t abi)
{
  struct chs *c;
  uint32_t n = 0, port = CHS_PORT;
  const char *dir = SHM_DEFAULT;
  if (!app_id || !*app_id) return 0;
  while (app_id[n]) if (++n > 15) return 0;

  c = (struct chs *)calloc(1, sizeof *c); /* the one allocation */
  if (!c) return 0;
  memcpy(c->app, app_id, n);
  c->abi = abi;
  c->pid = (uint32_t)getpid();
  c->seq = 0;
#ifdef CHS_HOST
  { const char *e = getenv("CHS_SHM_DIR"); if (e && *e) dir = e; }
  port = parse_u(getenv("CHS_PORT"), CHS_PORT);
#endif
  /* a directory that does not fit would cut every shared-file name: no session at all rather than chs_draw failing call by call */
  { uint32_t k = 0; while (dir[k]) if (++k >= CHS_SHM_DIR_MAX) { free(c); return 0; } }
  copy_str(c->shm, sizeof c->shm, dir);
  c->fd = chs_net_open(&c->net, port);
  c->now = clock_ms();
  c->hello_t0 = c->now;
  c->last_rx = c->now;
  c->state = ST_HELLO;
  if (c->fd < 0) { c->nosvc = 1; c->spawn_failed = 1; return c; } /* every call then says CHS_E_NOSVC */
  send_hello(c);
  return c;
}

static void shm_path(const struct chs *c, uint8_t d, uint8_t a, int drawing, char *out, uint32_t cap)
{
  static const char hex[] = "0123456789abcdef";
  uint32_t n = 0, i;
  const char *pre = "/clusterhud-";
  while (c->shm[n] && n < cap - 25) { out[n] = c->shm[n]; n++; }
  for (i = 0; pre[i]; i++) out[n++] = pre[i];
  for (i = 0; i < 8; i++) out[n++] = hex[(c->session >> (28 - 4 * i)) & 0xFu];
  out[n++] = '-';
  out[n++] = (char)('0' + d);
  out[n++] = (char)('0' + a);
  if (drawing) out[n++] = 'd';
  out[n] = 0;
}

void chs_close(chs_t *c)
{
  uint8_t d, a, k;
  if (!c) return;
  c->now = clock_ms();
  if (c->state == ST_READY) tx(c, CHS_M_BYE, c->session, 0, 0);
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++)
      for (k = 0; k < 2; k++)
        if (c->shm_made & (1u << (k * DRAW_BIT + d * CHS_AREAS + a))) {
          char path[CHS_SHM_PATH_MAX];
          shm_path(c, d, a, k, path, sizeof path);
          unlink(path);
        }
  chs_net_close(&c->net);
  free(c);
}

int chs_fd(chs_t *c) { return c ? c->fd : -1; }

int chs_poll(chs_t *c, struct chs_event *ev)
{
  if (!c) return CHS_E_ARG;
  tick(c);
  chs_spawn_reap();
  if (c->ev_n) {
    if (!ev) return 1;
    *ev = c->evq[c->ev_head];
    c->ev_head = (uint8_t)((c->ev_head + 1) % EVQ);
    c->ev_n--;
    return 1;
  }
  return status(c);
}

/* ---- caps and questions ------------------------------------------------- */

int chs_caps(chs_t *c, struct chs_caps *out)
{
  if (!c || !out) return CHS_E_ARG;
  c->caps_wanted = 1;
  tick(c);
  if (q_due(&c->caps_q, c->now, CAPS_MS)) ask_caps(c);
  if (!c->caps_q.valid) return c->abi_err ? CHS_E_ABI : (status(c) == CHS_E_NOSVC ? CHS_E_NOSVC : CHS_E_PENDING);
  memcpy(out, &c->caps, sizeof *out);
  return CHS_OK;
}

int chs_area_info(chs_t *c, uint8_t display, uint8_t area, struct chs_area_info *out)
{
  uint32_t i;
  if (!c || !out || !where_ok(display, area)) return CHS_E_ARG;
  tick(c);
  i = (uint32_t)display * CHS_AREAS + area;
  if (q_due(&c->area_q[i], c->now, 0)) ask_where(c, CHS_M_AREA_REQ, display, area, &c->area_q[i]);
  if (!c->area_q[i].valid) return status(c) == CHS_E_NOSVC ? CHS_E_NOSVC : CHS_E_PENDING;
  *out = c->area[i];
  return CHS_OK;
}

int chs_bitmap_probe(chs_t *c, uint8_t display, uint8_t area, struct chs_bitmap_info *out)
{
  uint32_t i;
  if (!c || !out || !where_ok(display, area)) return CHS_E_ARG;
  tick(c);
  i = (uint32_t)display * CHS_AREAS + area;
  if (q_due(&c->probe_q[i], c->now, 0)) ask_where(c, CHS_M_PROBE_REQ, display, area, &c->probe_q[i]);
  if (!c->probe_q[i].valid) return status(c) == CHS_E_NOSVC ? CHS_E_NOSVC : CHS_E_PENDING;
  *out = c->probe[i];
  return CHS_OK;
}

int chs_last_limit(chs_t *c, struct chs_limit *out)
{
  if (!c || !out) return CHS_E_ARG;
  tick(c);
  if (!c->have_limit) return CHS_E_PENDING;
  *out = c->limit;
  return CHS_OK;
}

/* ---- claiming and urgency ----------------------------------------------- */

int chs_claim(chs_t *c, uint8_t display, uint8_t area, uint8_t kinds, uint32_t flags)
{
  if (!c || !where_ok(display, area) || !kinds || (kinds & ~(uint8_t)KINDS_ALL)) return CHS_E_ARG;
  if (!chs_claim_flags_ok(kinds, flags)) return CHS_E_ARG; /* the overlay flags' combinations (chs_wire.h) */
  tick(c);
  if (c->abi_err) return CHS_E_ABI;
  if (c->caps_q.valid) { /* the car is known: say no at once when it can never show */
    const struct chs_area_caps *ac = &c->caps.display[display].area[area];
    if (!(kinds & ac->installed)) return CHS_E_UNSUPPORTED;
    if (!(kinds & ac->allowed)) return CHS_E_NOT_ALLOWED;
  }
  c->claim[display][area].valid = 1;
  c->claim[display][area].kinds = kinds;
  c->claim[display][area].flags = flags;
  memset(&c->ovl_q[(uint32_t)display * CHS_AREAS + area], 0, sizeof c->ovl_q[0]); /* a new claim: ask afresh */
  send_where(c, CHS_M_CLAIM, display, area, kinds, 0, flags, 0);
  return status(c);
}

/* Overlays are not composited yet by any service (none sets CHS_FEAT_OVERLAY): the answer is the claim check and the feature bit.
 * The request that fills the struct comes with the service's compositing (docs/COMPOSITING_PLAN.md, step 5). */
int chs_overlay_info(chs_t *c, uint8_t display, uint8_t area, struct chs_overlay_info *out)
{
  uint32_t i;
  if (!c || !out || !where_ok(display, area)) return CHS_E_ARG;
  tick(c);
  if (c->abi_err) return CHS_E_ABI;
  if (!c->claim[display][area].valid || !(c->claim[display][area].flags & CHS_CLAIM_OVERLAY)) return CHS_E_NO_CLAIM;
  c->caps_wanted = 1;
  if (q_due(&c->caps_q, c->now, CAPS_MS)) ask_caps(c);
  if (!c->caps_q.valid) return status(c) == CHS_E_NOSVC ? CHS_E_NOSVC : CHS_E_PENDING;
  if (!(c->caps.features & CHS_FEAT_OVERLAY)) return CHS_E_UNSUPPORTED; /* an older service: the claim is an ordinary one there */
  i = (uint32_t)display * CHS_AREAS + area;
  if (q_due(&c->ovl_q[i], c->now, 0)) ask_ovl(c, display, area);
  if (!c->ovl_q[i].valid) return status(c) == CHS_E_NOSVC ? CHS_E_NOSVC : CHS_E_PENDING;
  *out = c->ovl[i];
  return CHS_OK;
}

int chs_release(chs_t *c, uint8_t display, uint8_t area)
{
  if (!c || !where_ok(display, area)) return CHS_E_ARG;
  tick(c);
  c->claim[display][area].valid = 0;
  c->urg[display][area].level = 0;
  send_where(c, CHS_M_RELEASE, display, area, 0, 0, 0, 0);
  return status(c);
}

int chs_urgent(chs_t *c, uint8_t display, uint8_t area, uint8_t level, uint32_t ms)
{
  if (!c || !where_ok(display, area) || level > CHS_URGENT_CRITICAL) return CHS_E_ARG;
  tick(c);
  if (ms > CHS_URGENT_MAX_MS) ms = CHS_URGENT_MAX_MS;
  c->urg[display][area].level = level;
  c->urg[display][area].ms = ms;
  c->urg[display][area].t = c->now;
  send_urgent(c, display, area, ms);
  return status(c);
}

/* ---- guidance ----------------------------------------------------------- */

int chs_guidance(chs_t *c, const struct chs_guidance *g)
{
  if (!c || !g) return CHS_E_ARG;
  tick(c);
  c->guid = *g;
  if (c->guid.n_angles > 8) c->guid.n_angles = 8;
  if (c->guid.n_lanes > 8) c->guid.n_lanes = 8;
  cut_field(c->guid.dist_text, sizeof c->guid.dist_text);
  cut_field(c->guid.road, sizeof c->guid.road);
  cut_field(c->guid.now_road, sizeof c->guid.now_road);
  c->guid_valid = 1;
  c->guid_t = c->now;
  send_req(c, CHS_M_GUIDANCE, &c->guid, sizeof c->guid, 0xFF, 0xFF);
  return status(c);
}


/* ---- shared files: bitmaps and video ------------------------------------ */

static int wr_all(int fd, const void *p, uint32_t n)
{
  const uint8_t *b = (const uint8_t *)p;
  while (n) {
    ssize_t r = write(fd, b, n);
    if (r < 0) { if (errno == EINTR) continue; return -1; }
    if (r == 0) return -1;
    b += r; n -= (uint32_t)r;
  }
  return 0;
}

/* Writes one picture or unit into the session's shared file for display/area
 * (PROTOCOL.md "Shared files"): check taken == frame, write the data, then
 * rewrite the 16-byte header at offset 0 with `bytes` and frame + 1. The only
 * seek is to offset 0 (QNX /dev/shmem: no seeking to other offsets): the data
 * follows the header sequentially, from the position the header read or write
 * left the file at. `stride` apart rows are written as they lie in the
 * caller's buffer, gaps included: the file holds (rows - 1) * stride + row
 * bytes, which is the buffer's own extent. */
static int shm_put(struct chs *c, uint8_t d, uint8_t a, int drawing, const uint8_t *data,
                   uint32_t row, uint32_t rows, uint32_t stride, uint32_t *frame, uint32_t *bytes)
{
  char path[CHS_SHM_PATH_MAX];
  struct chs_shm_hdr h;
  uint32_t total = (rows - 1) * stride + row;
  int fd, fresh = 1;

  shm_path(c, d, a, drawing, path, sizeof path);
  fd = open(path, O_RDWR | O_CREAT, CHS_FILE_MODE);
  if (fd < 0) return CHS_E_NOSVC;
  chmod(path, CHS_FILE_MODE); /* the umask may have cut it; the service may run as another user (EntryNav2: 0666, it writes too) */
  if (read(fd, &h, sizeof h) == (ssize_t)sizeof h && h.magic == CHS_MAGIC) fresh = 0;
  if (fresh) { /* a new file (or one that is not ours): header first, the position is then right behind it */
    h.magic = CHS_MAGIC; h.frame = 0; h.bytes = 0; h.taken = 0;
    if (chs_lseek(fd, 0, SEEK_SET) < 0 || wr_all(fd, &h, sizeof h) < 0) { close(fd); return CHS_E_NOSVC; }
    c->shm_made |= (uint16_t)(1u << ((drawing ? DRAW_BIT : 0) + d * CHS_AREAS + a));
  } else if (h.taken != h.frame) {
    close(fd);
    return CHS_E_BUSY;
  }
  /* the position is 16 here on both paths */
  if (wr_all(fd, data, total) < 0) { close(fd); return CHS_E_NOSVC; }
  h.frame += 1u;
  h.bytes = total;
  if (chs_lseek(fd, 0, SEEK_SET) < 0 || wr_all(fd, &h, sizeof h) < 0) { close(fd); return CHS_E_NOSVC; }
  close(fd);
  *frame = h.frame;
  *bytes = total;
  return CHS_OK;
}

/* Common gate of bitmap and video: a session must exist to name the file. */
static int shm_gate(struct chs *c, uint8_t display, uint8_t area)
{
  if (c->abi_err) return CHS_E_ABI;
  if (!where_ok(display, area)) return CHS_E_ARG;
  if (c->state != ST_READY) return status(c) == CHS_E_NOSVC ? CHS_E_NOSVC : CHS_E_PENDING;
  return CHS_OK;
}

static int too_big(struct chs *c, int32_t asked)
{
  c->limit.what = CHS_LIM_BYTES;
  c->limit.limit = (int32_t)(SHM_MAX - sizeof(struct chs_shm_hdr));
  c->limit.asked = asked;
  c->have_limit = 1;
  return CHS_E_TOO_BIG;
}

/* ---- drawings ------------------------------------------------------------ */

static int refuse(struct chs *c, int code, uint8_t what, int32_t limit, int32_t asked)
{
  c->limit.what = what; c->limit.limit = limit; c->limit.asked = asked;
  memset(c->limit.reserved, 0, sizeof c->limit.reserved);
  c->have_limit = 1;
  return code;
}

/* What can be said without the unit: structure, counts, and - when the area's
 * description is already cached - the kind, the polygon count and the text
 * roles. Geometry against the box is the service's: only it knows the unit's
 * own coordinates (chs_fit_check). */
static int draw_check(struct chs *c, uint8_t display, uint8_t area, const struct chs_drawing *d)
{
  uint32_t i, i2 = (uint32_t)display * CHS_AREAS + area;
  if (d->n_poly > CHS_DRAW_POLYS) return refuse(c, CHS_E_TOO_BIG, CHS_LIM_POLYS, CHS_DRAW_POLYS, d->n_poly);
  if (d->n_pt > CHS_DRAW_POINTS) return refuse(c, CHS_E_TOO_BIG, CHS_LIM_POINTS, CHS_DRAW_POINTS, d->n_pt);
  if (d->n_text > CHS_DRAW_TEXTS) return refuse(c, CHS_E_TOO_BIG, CHS_LIM_TEXT, CHS_DRAW_TEXTS, d->n_text);
  for (i = 0; i < d->n_poly; i++) {
    const struct chs_draw_poly *p = &d->poly[i];
    if (!p->n || (uint32_t)p->first + p->n > d->n_pt || p->tone > CHS_TONE_EFFECT) return CHS_E_ARG;
  }
  for (i = 0; i < d->n_text; i++)
    if (d->text[i].role > CHS_TEXT_LINE3) return CHS_E_ARG;
  if (c->area_q[i2].valid) {
    const struct chs_area_info *ai = &c->area[i2];
    if (!(ai->installed & CHS_KIND_DRAWING)) return CHS_E_UNSUPPORTED;
    if (!(ai->allowed & CHS_KIND_DRAWING)) return CHS_E_NOT_ALLOWED;
    /* splitting only adds polygons, so more than the unit takes is over the limit before fitting too */
    if (ai->poly_count && d->n_poly > ai->poly_count) return refuse(c, CHS_E_TOO_BIG, CHS_LIM_POLYS, ai->poly_count, d->n_poly);
    for (i = 0; i < d->n_text; i++)
      if (d->text[i].text[0] && !(ai->text_roles & (1u << d->text[i].role))) /* an empty line the area lacks is ignored */
        return refuse(c, CHS_E_UNSUPPORTED, CHS_LIM_TEXT, ai->text_slots, d->text[i].role);
    if (d->bar != CHS_DRAW_NO_BAR && !ai->bar) return CHS_E_UNSUPPORTED;
    if (!ai->width && !ai->height && d->n_poly) return refuse(c, CHS_E_UNSUPPORTED, CHS_LIM_POLYS, 0, d->n_poly);
  }
  return CHS_OK;
}

/* Writes the stored drawing of display/area to its shared file and says it is ready. */
static int send_draw(struct chs *c, uint8_t d, uint8_t a)
{
  struct chs_m_draw m;
  uint32_t frame = 0, bytes = 0;
  int r;
  if (c->state != ST_READY) return CHS_E_PENDING;
  r = shm_put(c, d, a, 1, (const uint8_t *)&c->draw[d][a].d, sizeof c->draw[d][a].d, 1, sizeof c->draw[d][a].d, &frame, &bytes);
  if (r) return r;
  memset(&m, 0, sizeof m);
  m.display = d; m.area = a; m.frame = frame; m.bytes = bytes;
  send_req(c, CHS_M_DRAW, &m, sizeof m, d, a);
  c->draw[d][a].seq = c->seq;
  c->draw[d][a].sent = 1;
  return CHS_OK;
}

int chs_draw(chs_t *c, uint8_t display, uint8_t area, const struct chs_drawing *d)
{
  struct chs_m_draw m;
  struct draw_st *st;
  uint32_t i, i2;
  int r;
  if (!c || !where_ok(display, area)) return CHS_E_ARG;
  tick(c);
  if (c->abi_err) return CHS_E_ABI;
  i2 = (uint32_t)display * CHS_AREAS + area;
  if (q_due(&c->area_q[i2], c->now, 0)) ask_where(c, CHS_M_AREA_REQ, display, area, &c->area_q[i2]);
  st = &c->draw[display][area];
  if (!d) { /* takes the drawing down; nothing is replayed after a restart */
    st->valid = 0;
    if (c->state != ST_READY) return status(c);
    memset(&m, 0, sizeof m);
    m.display = display; m.area = area; m.remove = 1;
    send_req(c, CHS_M_DRAW, &m, sizeof m, display, area);
    return CHS_OK;
  }
  r = draw_check(c, display, area, d);
  if (r) return r;
  if (c->state == ST_READY) { /* the file first: a busy file leaves the stored drawing as it was */
    uint8_t keep_valid = st->valid;
    if (keep_valid) memcpy(&c->draw_old, &st->d, sizeof c->draw_old);
    memcpy(&st->d, d, sizeof st->d);
    for (i = 0; i < d->n_text; i++) cut_field(st->d.text[i].text, sizeof st->d.text[i].text);
    r = send_draw(c, display, area);
    if (r) { if (keep_valid) memcpy(&st->d, &c->draw_old, sizeof c->draw_old); return r; }
    st->valid = 1;
    return CHS_OK;
  }
  memcpy(&st->d, d, sizeof st->d); /* before the WELCOME: kept and sent with it */
  for (i = 0; i < d->n_text; i++) cut_field(st->d.text[i].text, sizeof st->d.text[i].text);
  st->valid = 1;
  return status(c);
}

int chs_bitmap(chs_t *c, uint8_t display, uint8_t area, const struct chs_bitmap *b)
{
  struct chs_m_bitmap m;
  uint32_t stride, row, bytes = 0, frame = 0;
  int r;
  if (!c || !b || !where_ok(display, area)) return CHS_E_ARG;
  tick(c);
  memset(&m, 0, sizeof m);
  m.display = display; m.area = area; m.format = b->format; m.flags = b->flags;
  m.x = b->x; m.y = b->y; m.w = b->w; m.h = b->h; m.slot = b->slot; m.colours = b->colours;
  if (!b->pixels) { /* removes the picture; nothing to write */
    r = shm_gate(c, display, area);
    if (r) return r;
    m.remove = 1;
    send_req(c, CHS_M_BITMAP, &m, sizeof m, display, area);
    return CHS_OK;
  }
  if (!b->w || !b->h || b->format < CHS_PIX_ARGB8888 || b->format > CHS_PIX_ABGR8888) return CHS_E_ARG;
  row = (uint32_t)b->w * 4u;
  stride = b->stride ? b->stride : row;
  if (stride < row) return CHS_E_ARG;
  if (((uint64_t)(b->h - 1u) * stride + row) > SHM_MAX - sizeof(struct chs_shm_hdr))
    return too_big(c, (int32_t)((b->h - 1u) * stride + row));
  r = shm_gate(c, display, area);
  if (r) return r;
  r = shm_put(c, display, area, 0, (const uint8_t *)b->pixels, row, b->h, stride, &frame, &bytes);
  if (r) return r;
  m.stride = stride; m.frame = frame; m.bytes = bytes;
  send_req(c, CHS_M_BITMAP, &m, sizeof m, display, area);
  return CHS_OK;
}

int chs_video(chs_t *c, uint8_t display, uint8_t area, const struct chs_video *v)
{
  struct chs_m_video m;
  uint32_t bytes = 0, frame = 0;
  int r;
  if (!c || !v || !where_ok(display, area)) return CHS_E_ARG;
  if (v->codec < CHS_CODEC_H264_ANNEXB || v->codec > CHS_CODEC_RAW_BGRA) return CHS_E_ARG;
  tick(c);
  if (v->bytes && !v->data) return CHS_E_ARG;
  if (!v->bytes && !(v->flags & CHS_VID_END)) return CHS_E_ARG;
  if (v->bytes > SHM_MAX - sizeof(struct chs_shm_hdr)) return too_big(c, (int32_t)v->bytes);
  r = shm_gate(c, display, area);
  if (r) return r;
  if (v->bytes) {
    r = shm_put(c, display, area, 0, (const uint8_t *)v->data, v->bytes, 1, v->bytes, &frame, &bytes);
    if (r) return r;
  }
  memset(&m, 0, sizeof m);
  m.display = display; m.area = area; m.codec = v->codec; m.flags = v->flags;
  m.w = v->w; m.h = v->h; m.pts_ms = v->pts_ms; m.frame = frame; m.bytes = bytes;
  send_req(c, CHS_M_VIDEO, &m, sizeof m, display, area);
  return CHS_OK;
}

/* ---- the user's switches ------------------------------------------------ */

int chs_pref_get(chs_t *c, const char *key, char *value, uint32_t size)
{
  uint32_t i, n;
  struct pref_st *p = 0;
  if (!c || !value || !size || !key_ok(key)) return CHS_E_ARG;
  tick(c);
  for (i = 0; i < PREFC; i++)
    if (c->pref[i].used && strcmp(c->pref[i].key, key) == 0) { p = &c->pref[i]; break; }
  if (!p) {
    p = &c->pref[c->pref_next];
    c->pref_next = (uint8_t)((c->pref_next + 1) % PREFC);
    memset(p, 0, sizeof *p);
    p->used = 1;
    copy_str(p->key, sizeof p->key, key);
  }
  if (c->state == ST_READY && q_due(&p->q, c->now, CAPS_MS)) ask_pref(c, p);
  if (!p->q.valid) return c->abi_err ? CHS_E_ABI : (status(c) == CHS_E_NOSVC ? CHS_E_NOSVC : CHS_E_PENDING);
  n = 0;
  while (p->value[n] && n < size - 1) { value[n] = p->value[n]; n++; }
  value[n] = 0;
  if (p->value[n]) cut_field(value, size); /* cut inside a character: back to the boundary */
  return CHS_OK;
}

int chs_pref_set(chs_t *c, const char *key, const char *value)
{
  struct chs_m_pref m;
  uint32_t i, n = 0;
  if (!c || !key_ok(key)) return CHS_E_ARG;
  tick(c);
  if (c->abi_err) return CHS_E_ABI;
  if (c->state != ST_READY) return status(c) == CHS_E_NOSVC ? CHS_E_NOSVC : CHS_E_PENDING;
  memset(&m, 0, sizeof m);
  copy_str(m.key, sizeof m.key, key);
  if (value) while (value[n] && n < sizeof m.value - 1) { m.value[n] = value[n]; n++; }
  cut_field(m.value, sizeof m.value);
  send_req(c, CHS_M_PREF_SET, &m, sizeof m, 0xFF, 0xFF);
  for (i = 0; i < PREFC; i++)
    if (c->pref[i].used && strcmp(c->pref[i].key, key) == 0) {
      memcpy(c->pref[i].value, m.value, sizeof m.value);
      c->pref[i].q.valid = 1; c->pref[i].q.asking = 0;
    }
  return CHS_OK;
}
