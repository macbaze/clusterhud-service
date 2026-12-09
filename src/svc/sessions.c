/* sessions: who is connected, and the latest state of each. The session only
 * stores; who is shown is decided in core.c. */
#include "svc.h"

struct svc_session g_sess[SVC_MAX_SESSIONS];

static uint8_t *g_pool[SVC_PIC_SLOTS];
static uint8_t g_pool_used[SVC_PIC_SLOTS];
static uint8_t *g_stage;
static char g_shm[CHS_SHM_DIR_MAX] = CHS_SHM_DEFAULT;
static uint32_t g_next_id;
static uint32_t g_pid_check;

void sess_shm_dir(const char *dir) { chs_scopy(g_shm, dir, sizeof g_shm); }

int sess_init(void)
{
  unsigned i;
  memset(g_sess, 0, sizeof g_sess);
  memset(g_pool_used, 0, sizeof g_pool_used);
  for (i = 0; i < SVC_PIC_SLOTS; i++) {
    g_pool[i] = (uint8_t *)malloc(SVC_PIC_MAX);
    if (!g_pool[i]) return -1;
  }
  g_stage = (uint8_t *)malloc(SVC_PIC_MAX);
  if (!g_stage) return -1;
  g_next_id = svc_epoch & 0xFFFFu;
  g_pid_check = svc_now();
  return 0;
}

void sess_shutdown(void)
{
  unsigned i;
  for (i = 0; i < SVC_MAX_SESSIONS; i++)
    if (g_sess[i].used) sess_drop(&g_sess[i]);
  for (i = 0; i < SVC_PIC_SLOTS; i++) {
    free(g_pool[i]);
    g_pool[i] = 0;
  }
  free(g_stage);
  g_stage = 0;
}

const uint8_t *sess_stage(void) { return g_stage; }

const uint8_t *sess_pic_data(const struct svc_area *ar)
{
  return ar->pic_slot >= 0 ? g_pool[ar->pic_slot] : 0;
}

struct svc_session *sess_by_id(uint32_t id)
{
  unsigned i;
  if (!id) return 0;
  for (i = 0; i < SVC_MAX_SESSIONS; i++)
    if (g_sess[i].used && g_sess[i].id == id) return &g_sess[i];
  return 0;
}

struct svc_session *sess_lookup(uint32_t id, const struct chs_addr *from)
{
  struct svc_session *s = sess_by_id(id);
  if (s && (s->addr.ip != from->ip || s->addr.port != from->port)) return 0;
  return s;
}

unsigned sess_count(void)
{
  unsigned i, n = 0;
  for (i = 0; i < SVC_MAX_SESSIONS; i++) n += g_sess[i].used;
  return n;
}

static void shm_path(char *out, unsigned n, uint32_t id, unsigned d, unsigned a, int drawing)
{
  char h[9], t[3];
  chs_scopy(out, g_shm, n);
  chs_scat(out, "/clusterhud-", n);
  chs_hex8(h, id);
  chs_scat(out, h, n);
  t[0] = '-';
  t[1] = (char)('0' + d);
  t[2] = 0;
  chs_scat(out, t, n);
  t[0] = (char)('0' + a);
  t[1] = drawing ? 'd' : 0; /* the drawing has a file of its own: an area can hold a drawing and a bitmap at once */
  t[2] = 0;
  chs_scat(out, t, n);
}

static void pic_free(struct svc_area *ar)
{
  if (ar->pic_slot >= 0) g_pool_used[ar->pic_slot] = 0;
  ar->pic_slot = -1;
}

struct svc_session *sess_hello(const char *app, uint32_t pid, const struct chs_addr *from)
{
  unsigned i;
  struct svc_session *s = 0;
  for (i = 0; i < SVC_MAX_SESSIONS; i++)
    if (g_sess[i].used && g_sess[i].addr.ip == from->ip && g_sess[i].addr.port == from->port &&
        chs_seq(g_sess[i].app, app)) {
      g_sess[i].pid = pid;
      return &g_sess[i];
    }
  for (i = 0; i < SVC_MAX_SESSIONS; i++)
    if (!g_sess[i].used) {
      s = &g_sess[i];
      break;
    }
  if (!s) return 0;
  memset(s, 0, sizeof *s);
  s->used = 1;
  do {
    g_next_id = (g_next_id + 1) & 0xFFFFu;
    s->id = ((svc_epoch & 0xFFFFu) << 16) | g_next_id;
  } while (s->id == 0 || sess_by_id(s->id) != s);
  chs_scopy(s->app, app, sizeof s->app);
  s->addr = *from;
  s->pid = pid;
  for (i = 0; i < CHS_DISPLAYS * CHS_AREAS; i++) s->area[i / CHS_AREAS][i % CHS_AREAS].pic_slot = -1;
  return s;
}

void sess_drop(struct svc_session *s)
{
  unsigned d, a;
  char p[CHS_SHM_PATH_MAX];
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) {
      pic_free(&s->area[d][a]);
      shm_path(p, sizeof p, s->id, d, a, 0);
      unlink(p);
      shm_path(p, sizeof p, s->id, d, a, 1);
      unlink(p);
    }
  chs_log(1, "sess: drop %s (%08x)", s->app, (unsigned)s->id);
  memset(s, 0, sizeof *s);
}

void sess_housekeeping(uint32_t now)
{
  unsigned i;
  int pid_round = 0;
  if (chs_since(now, g_pid_check) >= 1000) {
    g_pid_check = now;
    pid_round = 1;
  }
  for (i = 0; i < SVC_MAX_SESSIONS; i++) {
    struct svc_session *s = &g_sess[i];
    if (!s->used) continue;
    if (chs_since(now, s->last_seen) >= (int32_t)CHS_LEASE_MS) {
      chs_log(1, "sess: lease over for %s", s->app);
      sess_drop(s);
      continue;
    }
    if (pid_round && s->pid && kill((int)s->pid, 0) < 0 && errno == ESRCH) {
      chs_log(1, "sess: pid %u of %s is gone", (unsigned)s->pid, s->app);
      sess_drop(s);
      continue;
    }
  }
}

/* ---- claims ------------------------------------------------------------ */

int sess_claim(struct svc_session *s, const struct chs_m_where *w)
{
  struct svc_area *ar;
  if (w->display >= CHS_DISPLAYS || w->area >= CHS_AREAS) return CHS_E_ARG;
  if (w->kinds == 0 || (w->kinds & ~(uint8_t)KINDS_ALL)) return CHS_E_ARG;
  if (!chs_claim_flags_ok(w->kinds, w->flags)) return CHS_E_ARG; /* an overlay: a picture only, never extended (chs_wire.h) */
  ar = &s->area[w->display][w->area];
  if (!ar->claimed || ((ar->flags ^ w->flags) & CHS_CLAIM_OVERLAY)) { /* new, or the other role: nothing told yet in this one */
    ar->preempted = 0;
    ar->ovl_shown = 0;
    memset(&ar->ovl_canvas, 0, sizeof ar->ovl_canvas);
  }
  if (!ar->claimed) ar->was_fresh = 0;
  ar->claimed = 1;
  ar->kinds = w->kinds;
  ar->flags = w->flags;
  return CHS_OK;
}

int sess_release(struct svc_session *s, const struct chs_m_where *w)
{
  struct svc_area *ar;
  if (w->display >= CHS_DISPLAYS || w->area >= CHS_AREAS) return CHS_E_ARG;
  ar = &s->area[w->display][w->area];
  pic_free(ar);
  memset(ar, 0, sizeof *ar);
  ar->pic_slot = -1;
  return CHS_OK;
}

int sess_urgent(struct svc_session *s, const struct chs_m_where *w, uint32_t now)
{
  struct svc_area *ar;
  uint32_t ms;
  if (w->display >= CHS_DISPLAYS || w->area >= CHS_AREAS || w->level > CHS_URGENT_CRITICAL) return CHS_E_ARG;
  ar = &s->area[w->display][w->area];
  if (!ar->claimed) return CHS_E_NO_CLAIM;
  ms = w->ms > CHS_URGENT_MAX_MS ? CHS_URGENT_MAX_MS : w->ms;
  if (w->level == 0 || ms == 0) {
    ar->urg.want_level = 0;
  } else {
    ar->urg.want_level = w->level;
    ar->urg.want_until = now + ms;
  }
  return CHS_OK;
}

/* ---- content ----------------------------------------------------------- */

/* guidance counts while the last call is not older than CHS_GUIDANCE_FRESH_MS (arrival time on the service clock) */
static int g_fresh(const struct svc_session *s, uint32_t now)
{
  return s->has_g && s->g.state != CHS_NAV_INACTIVE && chs_since(now, s->g_arrived) <= (int32_t)CHS_GUIDANCE_FRESH_MS;
}

static void term(char *p, unsigned n) { p[n - 1] = 0; }

int sess_guidance(struct svc_session *s, const struct chs_guidance *g, uint32_t now)
{
  struct chs_guidance c;
  if (g->state > CHS_NAV_ARRIVED || g->n_angles > 8 || g->n_lanes > 8) return CHS_E_ARG;
  /* needs no claim: without one it is ranking data only (a turn that is near outranks other content) */
  c = *g;
  term(c.dist_text, sizeof c.dist_text);
  term(c.road, sizeof c.road);
  term(c.now_road, sizeof c.now_road);
  if (!c.road[0]) memcpy(c.road, c.now_road, sizeof c.road); /* clusterhud.h: "" shows now_road in its place */
  s->g_arrived = now; /* freshness runs from arrival, also for the same state again */
  if (s->has_g && memcmp(&s->g, &c, sizeof c) == 0) return CHS_OK; /* same again is free */
  s->g = c;
  s->has_g = 1;
  s->g_rev++;
  return CHS_OK;
}

/* Reads one frame of a shared file into dst: PROTOCOL.md "Shared files". Only offset 0 is ever seeked to: the header and then
 * the data are read sequentially, the header is read again to see that `frame` did not change, and `taken` is stored by
 * rewriting the whole header at offset 0 (the client writes nothing until it sees taken == frame).
 * 0 done, 1 the file already holds a newer frame, <0 CHS_E_*. */
static int shm_take(uint32_t id, uint8_t d, uint8_t a, int drawing, uint32_t frame, uint32_t bytes, uint8_t *dst)
{
  char p[CHS_SHM_PATH_MAX];
  struct chs_shm_hdr h, again;
  int fd, tries, rc = CHS_E_BUSY;
  shm_path(p, sizeof p, id, d, a, drawing);
  fd = open(p, O_RDWR, 0);
  if (fd < 0) return CHS_E_ARG;
  for (tries = 0; tries < 2; tries++) {
    uint32_t got = 0;
    if (chs_lseek(fd, 0, SEEK_SET) < 0 || read(fd, &h, sizeof h) != (long)sizeof h) {
      rc = CHS_E_ARG;
      break;
    }
    if (h.magic != CHS_MAGIC) { /* not a file of ours (PROTOCOL.md "Shared files"): nothing is shown */
      rc = CHS_E_ARG;
      break;
    }
    if (h.bytes != bytes) {
      rc = CHS_E_ARG;
      break;
    }
    if (h.frame != frame) {
      rc = 1; /* the client has moved on; its newer message follows */
      break;
    }
    while (got < bytes) {
      long r = read(fd, dst + got, bytes - got);
      if (r <= 0) break;
      got += (uint32_t)r;
    }
    if (got != bytes) {
      rc = CHS_E_ARG;
      break;
    }
    /* the writer rewrites the header last; if `frame` changed while we copied, the copy is torn */
    if (chs_lseek(fd, 0, SEEK_SET) < 0 || read(fd, &again, sizeof again) != (long)sizeof again) {
      rc = CHS_E_ARG;
      break;
    }
    if (again.frame != frame || again.magic != CHS_MAGIC) continue;
    again.taken = frame;
    if (chs_lseek(fd, 0, SEEK_SET) >= 0 && write(fd, &again, sizeof again) == (long)sizeof again) rc = CHS_OK;
    else rc = CHS_E_ARG;
    break;
  }
  close(fd);
  return rc;
}

static int too_big(struct chs_limit *lim, uint32_t limit, uint32_t asked)
{
  memset(lim, 0, sizeof *lim);
  lim->what = CHS_LIM_BYTES;
  lim->limit = (int32_t)limit;
  lim->asked = (int32_t)asked;
  return CHS_E_TOO_BIG;
}

int sess_bitmap(struct svc_session *s, const struct chs_m_bitmap *m, struct chs_limit *lim)
{
  struct svc_area *ar;
  uint32_t stride;
  uint64_t need;
  int rc, fresh_slot = 0;
  if (m->display >= CHS_DISPLAYS || m->area >= CHS_AREAS) return CHS_E_ARG;
  ar = &s->area[m->display][m->area];
  if (!ar->claimed || !(ar->kinds & CHS_KIND_BITMAP)) return CHS_E_NO_CLAIM;
  if (m->remove) {
    if (ar->pic_slot >= 0) ar->b_rev++;
    pic_free(ar);
    return CHS_OK;
  }
  if (m->format != CHS_PIX_ARGB8888 || m->w == 0 || m->h == 0) return CHS_E_ARG;
  stride = m->stride ? m->stride : (uint32_t)m->w * 4u;
  if (stride < (uint32_t)m->w * 4u || (stride & 3u)) return CHS_E_ARG;
  need = (uint64_t)stride * (uint64_t)(m->h - 1u) + (uint64_t)m->w * 4u;
  if (m->bytes < need) return CHS_E_ARG;
  if (m->bytes > SVC_SHM_MAX) return too_big(lim, SVC_SHM_MAX, m->bytes);
  if (m->bytes > SVC_PIC_MAX) return too_big(lim, SVC_PIC_MAX, m->bytes);
  if (ar->pic_slot < 0) {
    int i;
    for (i = 0; i < SVC_PIC_SLOTS; i++)
      if (!g_pool_used[i]) break;
    if (i == SVC_PIC_SLOTS) {
      memset(lim, 0, sizeof *lim);
      lim->what = CHS_LIM_SLOT;
      lim->limit = SVC_PIC_SLOTS;
      lim->asked = SVC_PIC_SLOTS + 1;
      return CHS_E_TOO_BIG;
    }
    g_pool_used[i] = 1;
    ar->pic_slot = (int8_t)i;
    fresh_slot = 1;
  }
  rc = shm_take(s->id, m->display, m->area, 0, m->frame, m->bytes, g_pool[ar->pic_slot]);
  if (rc != CHS_OK) {
    /* the old picture may be half overwritten: drop it rather than show a torn one */
    if (!fresh_slot) ar->b_rev++;
    pic_free(ar);
    return rc == 1 ? CHS_OK : rc;
  }
  ar->pic_x = m->x;
  ar->pic_y = m->y;
  ar->pic_w = m->w;
  ar->pic_h = m->h;
  ar->pic_stride = stride;
  ar->pic_flags = m->flags;
  ar->pic_slotno = m->slot;
  ar->pic_colours = m->colours;
  ar->b_rev++;
  return CHS_OK;
}

int sess_video_stage(struct svc_session *s, const struct chs_m_video *m, struct chs_limit *lim, uint32_t *len)
{
  struct svc_area *ar;
  *len = 0;
  if (m->display >= CHS_DISPLAYS || m->area >= CHS_AREAS) return CHS_E_ARG;
  ar = &s->area[m->display][m->area];
  if (!ar->claimed || !(ar->kinds & CHS_KIND_VIDEO)) return CHS_E_NO_CLAIM;
  if (m->flags & CHS_VID_END) return CHS_OK;
  if (m->bytes == 0) return CHS_E_ARG;
  if (m->bytes > SVC_SHM_MAX) return too_big(lim, SVC_SHM_MAX, m->bytes);
  if (m->bytes > SVC_PIC_MAX) return too_big(lim, SVC_PIC_MAX, m->bytes);
  {
    int rc = shm_take(s->id, m->display, m->area, 0, m->frame, m->bytes, g_stage);
    if (rc == CHS_OK) *len = m->bytes;
    return rc;
  }
}

/* ---- drawings ---------------------------------------------------------- */

/* Structure only: what the area allows is judged by the core (core_draw_check). Texts are terminated here (the file is the
 * app's memory), a polygon needs points, and tone and role are values that exist. */
static int draw_valid(struct chs_drawing *d)
{
  unsigned i;
  if (d->n_poly > CHS_DRAW_POLYS || d->n_pt > CHS_DRAW_POINTS || d->n_text > CHS_DRAW_TEXTS) return CHS_E_ARG;
  for (i = 0; i < d->n_poly; i++) {
    const struct chs_draw_poly *p = &d->poly[i];
    if (p->n == 0 || (uint32_t)p->first + p->n > d->n_pt || p->tone > CHS_TONE_EFFECT || p->colour > 12) return CHS_E_ARG;
  }
  for (i = 0; i < d->n_text; i++) {
    if (d->text[i].role > CHS_TEXT_LINE3) return CHS_E_ARG;
    term(d->text[i].text, sizeof d->text[i].text);
  }
  if (d->urgent > CHS_URGENT_CRITICAL) d->urgent = CHS_URGENT_CRITICAL;
  return CHS_OK;
}

int sess_draw_take(struct svc_session *s, const struct chs_m_draw *m, struct chs_limit *lim, const struct chs_drawing **out)
{
  struct svc_area *ar;
  int rc;
  *out = 0;
  if (m->display >= CHS_DISPLAYS || m->area >= CHS_AREAS) return CHS_E_ARG;
  ar = &s->area[m->display][m->area];
  if (!ar->claimed || !(ar->kinds & CHS_KIND_DRAWING)) return CHS_E_NO_CLAIM;
  if (m->remove) {
    if (ar->has_d) ar->d_rev++;
    ar->has_d = 0;
    return CHS_OK;
  }
  if (m->bytes != sizeof(struct chs_drawing)) return CHS_E_ARG;
  rc = shm_take(s->id, m->display, m->area, 1, m->frame, m->bytes, g_stage);
  if (rc != CHS_OK) return rc; /* 1: a newer frame is in the file and its message follows */
  rc = draw_valid((struct chs_drawing *)g_stage);
  if (rc != CHS_OK) return rc;
  (void)lim;
  *out = (const struct chs_drawing *)g_stage;
  return CHS_OK;
}

void sess_draw_commit(struct svc_session *s, uint8_t d, uint8_t a)
{
  struct svc_area *ar = &s->area[d][a];
  if (!ar->has_d || memcmp(&ar->d, g_stage, sizeof ar->d) != 0) ar->d_rev++; /* the same again is free */
  memcpy(&ar->d, g_stage, sizeof ar->d);
  ar->has_d = 1;
}

/* ---- what the arbiter gets --------------------------------------------- */

uint8_t sess_fresh(const struct svc_session *s, uint8_t d, uint8_t a, uint32_t now)
{
  const struct svc_area *ar = &s->area[d][a];
  uint8_t f = 0;
  if (!ar->claimed) return 0;
  if ((ar->kinds & CHS_KIND_GUIDANCE) && a == CHS_AREA_GUIDANCE && g_fresh(s, now))
    f |= CHS_KIND_GUIDANCE;
  if ((ar->kinds & CHS_KIND_DRAWING) && ar->has_d) f |= CHS_KIND_DRAWING; /* until replaced, removed, released or the lease is lost */
  if ((ar->kinds & CHS_KIND_BITMAP) && ar->pic_slot >= 0) f |= CHS_KIND_BITMAP;
  if ((ar->kinds & CHS_KIND_VIDEO) && ar->video_on && chs_since(now, ar->v_arrived) <= (int32_t)CHS_VIDEO_FRESH_MS) f |= CHS_KIND_VIDEO;
  return f;
}

uint8_t sess_urgency(struct svc_session *s, uint8_t d, uint8_t a, uint32_t now, int urgent_off)
{
  struct svc_urg *u = &s->area[d][a].urg;
  uint8_t want = 0;
  if (u->want_level && chs_since(u->want_until, now) > 0) want = u->want_level;
  else u->want_level = 0;
  if (a == CHS_AREA_GUIDANCE && g_fresh(s, now) && s->g.urgent > want)
    want = s->g.urgent > CHS_URGENT_CRITICAL ? CHS_URGENT_CRITICAL : s->g.urgent;
  { /* the drawing's own urgent field counts like the guidance one, for as long as the drawing is stored */
    const struct svc_area *ar = &s->area[d][a];
    if ((ar->kinds & CHS_KIND_DRAWING) && ar->has_d && ar->d.urgent > want) want = ar->d.urgent;
  }
  if (urgent_off) want = 0;
  if (u->cooling && chs_since(now, u->cool_until) >= 0) u->cooling = 0;
  if (!want) {
    if (u->active) { /* the lift ends: wait as long as it lasted */
      u->active = 0;
      u->cooling = 1;
      u->cool_until = now + (uint32_t)chs_since(now, u->start);
    }
    return 0;
  }
  if (u->active) {
    if (chs_since(now, u->start) >= (int32_t)CHS_URGENT_MAX_MS) { /* 15 s per lift */
      u->active = 0;
      u->cooling = 1;
      u->cool_until = now + CHS_URGENT_MAX_MS;
      return 0;
    }
    return want;
  }
  if (u->cooling) return 0;
  u->active = 1;
  u->start = now;
  return want;
}

unsigned sess_build_claims(struct arb_claim *out, unsigned max, uint32_t now,
                           const struct arb_env *env, const uint32_t near_m[CHS_DISPLAYS])
{
  unsigned n = 0, i, d, a, k;
  for (i = 0; i < SVC_MAX_SESSIONS; i++) {
    struct svc_session *s = &g_sess[i];
    if (!s->used) continue;
    for (d = 0; d < CHS_DISPLAYS; d++)
      for (a = 0; a < CHS_AREAS; a++) {
        struct svc_area *ar = &s->area[d][a];
        struct arb_claim *c;
        uint8_t fresh;
        int uoff = 0;
        if (!ar->claimed) continue;
        if (n >= max) {
          chs_log(0, "core: more claims than the arbiter takes");
          return n;
        }
        fresh = sess_fresh(s, (uint8_t)d, (uint8_t)a, now);
        if (fresh && !ar->was_fresh) ar->active_since = now;
        ar->was_fresh = fresh ? 1 : 0;
        for (k = 0; k < ARB_ORDER_MAX; k++)
          if (env->urgent_off[k][0] && chs_seq(env->urgent_off[k], s->app)) uoff = 1;
        c = &out[n++];
        memset(c, 0, sizeof *c);
        c->session = s->id;
        chs_scopy(c->app, s->app, sizeof c->app);
        c->display = (uint8_t)d;
        c->area = (uint8_t)a;
        c->kinds = ar->kinds;
        c->fresh = fresh;
        c->urgent = sess_urgency(s, (uint8_t)d, (uint8_t)a, now, uoff);
        c->overlay = (uint8_t)((ar->flags & CHS_CLAIM_OVERLAY) ? 1 : 0);
        /* an overlay covers nothing whatever box its picture is placed against: its picture is clipped to the base's (rule 10) */
        c->extended = (uint8_t)(!c->overlay && (fresh & CHS_KIND_BITMAP) && (ar->pic_flags & CHS_BMP_EXTENDED) ? 1 : 0);
        /* the near turn comes from the guidance data and applies to the session's GUIDANCE claim whatever kind shows there */
        /* only a real maneuver at a real distance: CHS_MAN_NONE (a bare text such as a track title) or CHS_DIST_NONE never */
        c->near = (uint8_t)(fresh && a == CHS_AREA_GUIDANCE && g_fresh(s, now) && s->g.state == CHS_NAV_ACTIVE &&
                            s->g.maneuver != CHS_MAN_NONE && s->g.distance_m != CHS_DIST_NONE && near_m[d] &&
                            s->g.distance_m < near_m[d]);
        c->active_since = ar->active_since;
      }
  }
  return n;
}
