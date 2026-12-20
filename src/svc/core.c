/* core: the loop of docs/ARCHITECTURE.md "Service core loop". Single thread.
 *
 * Every step: datagrams (ipc.c), leases (sessions.c), the
 * back ends' capabilities, the arbiter, then the difference between what the
 * arbiter says now and what was drawn last time goes to the back ends.
 */
#include "svc.h"
#include "navwatch.h"
#include "../render/render.h"
#include "compose.h"

/* What is on screen in one display/area, as far as the core knows. */
struct area_st {
  uint32_t sess;            /* owner told OWNED/RESUMED, 0 none */
  uint8_t  kinds;           /* kinds the owner has been allowed to show */
  uint8_t  drawn;           /* bit set of back ends that were called to draw here */
  uint8_t  valid;           /* 0: draw everything again on the next pass */
  uint8_t  resume;          /* factory output covered this owner: tell RESUMED when it ends */
  uint8_t  vstarted, vbe;   /* a video stream is open on back end vbe */
  uint8_t  vdeg;            /* the stream is shown as paced bitmaps (on back end vbe) instead of passed to a sink */
  uint8_t  vrefused;        /* the stream was refused (no decoder): every unit answers CHS_E_UNSUPPORTED until CHS_VID_END or a new CLAIM */
  uint8_t  nom;             /* the owner's bitmap is held to the nominal box (arb_owner.nominal_only) */
  uint8_t  alone;           /* overlays shown here by themselves (rule 10, CHS_CLAIM_ALONE): the core is the owner, sess is 0 */
  uint32_t g_rev, d_rev, b_rev; /* b_rev: of the picture drawn, or of the composite (base and overlays) */
  uint32_t o_rev;           /* overlays drawn over the video shown as paced bitmaps (0 none) */
};

struct probe_wait {
  uint8_t used, d, a;
  struct chs_addr to;
  uint32_t session, seq, deadline;
};

static struct {
  int      up;
  uint16_t port;
  char     shm[CHS_SHM_DIR_MAX];
  char     pidfile[CHS_SHM_PATH_MAX]; /* <shm>/clusterhud-pid while this service runs, "" otherwise */
  unsigned nbe;
  const struct chs_backend *be[SVC_MAX_BACKENDS];
  void    *ctx[SVC_MAX_BACKENDS];
  struct chs_caps bcaps[SVC_MAX_BACKENDS];
  uint8_t  marker[SVC_MAX_BACKENDS];
  struct chs_env env;
  uint8_t  bmp_free_due; /* a picture went out of the back end: the owners of bitmap areas are told once the queue is empty */
  struct chs_caps caps, base;
  uint32_t info_fp;     /* the area descriptions the caps of `base` went with (info_fingerprint) */
  uint8_t  caps_init;
  uint8_t  factory[CHS_DISPLAYS], fprev[CHS_DISPLAYS];
  struct area_st st[CHS_DISPLAYS][CHS_AREAS];
  struct arb_env aenv;
  struct arb_claim claims[ARB_MAX_CLAIMS];
  struct arb_result res;
  unsigned nclaims;
  /* rule 10 (overlay.c): per claim the flags the arbiter has no room for, the switches, the decision of the last pass */
  struct ovl_flags oflags[ARB_MAX_CLAIMS];
  struct ovl_env oenv;
  struct ovl_result ovl;
  struct prefs_flags pf;
  int      prefs_dirty;
  uint32_t prefs_at;
  uint32_t last_tick, idle_since;
  uint32_t dirty;
  uint8_t  touched;
  int      in_pass;
  int      sync_on;
  uint32_t sync_sid;
  uint8_t  sync_kinds;
  int      sync_rc;
  struct chs_limit sync_lim;
  struct probe_wait probe[SVC_MAX_PROBES];
} C;

static uint32_t (*g_clock)(void);
/* Video shown as paced bitmaps: one picture the size of the nominal box, and the one H.264 decoder (NULL: no decoder module).
 * Both are made in chs_core_init and not again (BUILD_RULES rule 7). */
static uint32_t *g_vbox;
static struct chs_h264 *g_h264;
static int g_h264_user = -1; /* d * CHS_AREAS + a of the stream the decoder is working for, -1 none */
/* The last frame scaled into g_vbox (for overlays drawn over video without a new frame), and the composite of a base and its
 * overlays (rule 10): SVC_VID_BOX_PIX words, made in chs_core_init (NULL: no overlays, CHS_FEAT_OVERLAY not offered). The back ends
 * copy a picture during show_bitmap(), so one buffer serves every area. */
static int g_vbox_area = -1;
static struct chs_picture g_vbox_pic;
static uint32_t *g_comp;

void chs_core_set_clock(uint32_t (*now_ms)(void)) { g_clock = now_ms; }
uint32_t svc_now(void) { return g_clock ? g_clock() : chs_mono_ms(); }
uint16_t chs_core_port(void) { return C.port; }
const struct chs_caps *core_caps(void) { return &C.caps; }

/* ---- the environment given to back ends -------------------------------- */

static uint32_t env_now(void) { return svc_now(); }
static int env_pref(const char *key, char *value, uint32_t n) { return prefs_get(key, value, n) == 0 ? 0 : -1; }
static void env_changed(void *core, uint32_t what)
{
  (void)core;
  C.dirty |= what;
}

/* ---- messages another process saw (CHS_M_SEEN) ------------------------- */

static struct { uint32_t dgrams, recs, dropped, log_at; } g_seen;

void core_seen(const struct chs_m_seen *m)
{
  unsigned k, i, n = m->count > CHS_SEEN_MAX ? CHS_SEEN_MAX : m->count;
  uint32_t now = svc_now();
  uint8_t t = 0;
  g_seen.dgrams++;
  g_seen.recs += n;
  g_seen.dropped += m->dropped;
  if (g_seen.dgrams == 1) {
    g_seen.log_at = now;
    chs_log(1, "core: MOST messages from another process (SEEN): the first %u, %u left out by the sender", n, (unsigned)m->dropped);
  } else if (chs_since(now, g_seen.log_at) >= 60000) { /* a line a minute at most: what came, for the car log */
    g_seen.log_at = now;
    chs_log(1, "core: SEEN so far: %u datagrams, %u records, %u left out by the sender", (unsigned)g_seen.dgrams,
            (unsigned)g_seen.recs, (unsigned)g_seen.dropped);
  }
  for (k = 0; k < n; k++) {
    const struct chs_seen_rec *r = &m->rec[k];
    struct chs_seen s;
    s.src = r->src;
    s.dst = r->dst;
    s.fb = r->fb;
    s.inst = r->inst;
    s.op = r->op;
    s.reserved = 0;
    s.fkt = r->fkt;
    s.n = r->n > CHS_SEEN_DATA ? CHS_SEEN_DATA : r->n;
    s.full = r->full < s.n ? s.n : r->full;
    s.hash = r->hash;
    s.d = r->d;
    chs_log(2, "core: seen %04x>%04x %02x/%02x fkt %03x op %x len %u (%u ms old)", s.src, s.dst, s.fb, s.inst, s.fkt, s.op,
            (unsigned)s.full, r->age_ms);
    for (i = 0; i < C.nbe; i++)
      if (C.be[i]->seen) {
        C.be[i]->seen(C.ctx[i], &s);
        t |= (uint8_t)(1u << i);
      }
  }
  for (i = 0; i < C.nbe; i++) /* "tick() follows": the factory flag it changes is taken by the next pass */
    if (t & (1u << i)) C.be[i]->tick(C.ctx[i]);
}

/* ---- routing ------------------------------------------------------------ */

/* The back end that serves display/area for these kinds: the first whose caps
 * list them as installed, else the first that serves the display at all. */
static int be_route(uint8_t d, uint8_t a, uint8_t kinds)
{
  unsigned i;
  for (i = 0; i < C.nbe; i++)
    if (C.bcaps[i].display[d].area[a].installed & kinds) return (int)i;
  for (i = 0; i < C.nbe; i++)
    if (C.bcaps[i].display[d].installed) return (int)i;
  return -1;
}

static int serves(unsigned i, uint8_t d) { return C.bcaps[i].display[d].installed != 0; }

static void note_draw(uint8_t d, uint8_t a, int i)
{
  C.st[d][a].drawn |= (uint8_t)(1u << i);
  C.touched |= (uint8_t)(1u << i);
  if (!C.marker[i] && C.be[i]->leave_marker) { /* so a helper can clear the displays if we die */
    C.be[i]->leave_marker(C.ctx[i]);
    C.marker[i] = 1;
  }
}

/* A draw call failed. If the content call that caused it is still waiting for
 * its ACK the code goes there, otherwise the sender gets REFUSED. */
static void draw_failed(struct svc_session *s, uint8_t d, uint8_t a, uint8_t kind, int rc, const struct chs_limit *lim)
{
  if (C.sync_on && s->id == C.sync_sid && (kind & C.sync_kinds)) {
    if (!C.sync_rc) {
      C.sync_rc = rc;
      if (lim) C.sync_lim = *lim;
    }
    return;
  }
  chs_log(1, "core: %s refused in %u/%u: %d", s->app, d, a, rc);
  /* the event names the refused call (include/clusterhud.h struct chs_event) */
  ipc_event(s, CHS_EV_REFUSED, d, a, (uint8_t)(-rc),
            kind == CHS_KIND_GUIDANCE ? "guidance" : kind == CHS_KIND_DRAWING ? "draw" : kind == CHS_KIND_VIDEO ? "video" : "bitmap");
}

static const struct chs_profile *profile_of(uint8_t d, uint8_t a);

static void vdeg_end(uint8_t d, uint8_t a)
{
  struct area_st *S = &C.st[d][a];
  S->vdeg = 0;
  S->vrefused = 0;
  if (g_h264_user == (int)(d * CHS_AREAS + a)) g_h264_user = -1;
}

static void area_clear(uint8_t d, uint8_t a)
{
  struct area_st *S = &C.st[d][a];
  unsigned i;
  if (S->vstarted) {
    if (C.be[S->vbe]->video_stop) C.be[S->vbe]->video_stop(C.ctx[S->vbe], d, a);
    C.touched |= (uint8_t)(1u << S->vbe);
  }
  for (i = 0; i < C.nbe; i++)
    if (S->drawn & (1u << i)) {
      C.be[i]->clear(C.ctx[i], d, a);
      C.touched |= (uint8_t)(1u << i);
    }
  S->drawn = 0;
  S->kinds = 0;
  S->valid = 0;
  S->vstarted = 0;
  vdeg_end(d, a);
}

/* A picture held to the nominal box (the owner's extended picture was refused because a higher-ranked app holds a covered area):
 * it must sit inside it, else it is not drawn. Same limits, in the same order, as the back ends name. 0 fits, else TOO_BIG with
 * lim filled. Without a profile figure the back end has to judge. */
static int nominal_fit(uint8_t d, uint8_t a, const struct chs_picture *p, struct chs_limit *lim)
{
  const struct chs_profile *pr = profile_of(d, a);
  const struct chs_box *b;
  int bx, by, bw, bh;
  if (!pr) return 0;
  b = &pr->display[d].area[a].bmp.nominal;
  if (!b->w || !b->h) return 0;
  bx = b->x;
  by = b->y;
  bw = b->w;
  bh = b->h;
  memset(lim, 0, sizeof *lim);
  if ((int)p->w > bw) { lim->what = CHS_LIM_WIDTH; lim->limit = bw; lim->asked = p->w; }
  else if ((int)p->h > bh) { lim->what = CHS_LIM_HEIGHT; lim->limit = bh; lim->asked = p->h; }
  else if (p->x < bx) { lim->what = CHS_LIM_X; lim->limit = bx; lim->asked = p->x; }
  else if (p->y < by) { lim->what = CHS_LIM_Y; lim->limit = by; lim->asked = p->y; }
  else if ((int)p->x + (int)p->w > bx + bw) { lim->what = CHS_LIM_WIDTH; lim->limit = bx + bw - p->x; lim->asked = p->w; }
  else if ((int)p->y + (int)p->h > by + bh) { lim->what = CHS_LIM_HEIGHT; lim->limit = by + bh - p->y; lim->asked = p->h; }
  else return 0;
  return CHS_E_TOO_BIG;
}


/* ---- overlays (rule 10): the composite of a base and the overlays over it ---- */

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

/* the surface group of d/a in the last decision, NULL when nothing is decided there */
static const struct ovl_group *group_at(uint8_t d, uint8_t a)
{
  unsigned g;
  for (g = 0; g < CHS_AREAS; g++)
    if ((C.ovl.group[d][g].areas >> a) & 1u) return &C.ovl.group[d][g];
  return 0;
}

/* the group whose overlays go over the picture of session sid in d/a, NULL when none do */
static const struct ovl_group *over_base(uint8_t d, uint8_t a, uint32_t sid)
{
  const struct ovl_group *g = g_comp ? group_at(d, a) : 0;
  return g && g->n && g->base == sid && g->base_area == a ? g : 0;
}

static void pic_of(const struct svc_area *ar, struct chs_picture *p)
{
  memset(p, 0, sizeof *p);
  p->x = ar->pic_x;
  p->y = ar->pic_y;
  p->w = ar->pic_w;
  p->h = ar->pic_h;
  p->stride = ar->pic_stride;
  p->argb = (const uint32_t *)sess_pic_data(ar);
  p->flags = ar->pic_flags;
  p->slot = ar->pic_slotno;
  p->colours = ar->pic_colours;
}

/* the revision of a group's overlays: who, where, and each one's picture */
static uint32_t items_rev(uint8_t d, const struct ovl_group *g, uint32_t h)
{
  unsigned k;
  for (k = 0; k < g->n; k++) {
    const struct ovl_item *it = &g->item[k];
    const struct svc_session *s = sess_by_id(it->session);
    h = mix(h, it->session);
    h = mix(h, it->area);
    h = mix(h, s ? s->area[d][it->area].b_rev : 0);
  }
  return mix(h, g->n);
}

/* the nominal box of d/a: the profile's, else the back end's figures; w 0 when neither knows */
static struct chs_box nominal_of(uint8_t d, uint8_t a)
{
  const struct chs_profile *pr = profile_of(d, a);
  struct chs_bitmap_info info;
  int i;
  if (pr && pr->display[d].area[a].bmp.nominal.w) return pr->display[d].area[a].bmp.nominal;
  memset(&info, 0, sizeof info);
  i = be_route(d, a, CHS_KIND_BITMAP);
  if (i >= 0 && C.be[i]->bitmap_probe) C.be[i]->bitmap_probe(C.ctx[i], d, a, &info);
  return info.nominal;
}

/* The box overlays are placed against and cut to: over a picture its own box, over video shown as paced bitmaps the last frame's,
 * alone (or with no base) the nominal box of area a. */
static struct chs_box canvas_of(uint8_t d, uint8_t a, uint32_t base, uint8_t base_area)
{
  const struct svc_session *s = base ? sess_by_id(base) : 0;
  struct chs_box b;
  if (s && base_area < CHS_AREAS) {
    const struct svc_area *ar = &s->area[d][base_area];
    if ((C.res.owner[d][base_area].kinds & CHS_KIND_BITMAP) && ar->pic_slot >= 0) {
      b.x = ar->pic_x;
      b.y = ar->pic_y;
      b.w = ar->pic_w;
      b.h = ar->pic_h;
      return b;
    }
    if (g_vbox_area == (int)(d * CHS_AREAS + base_area) && C.st[d][base_area].vdeg) {
      b.x = g_vbox_pic.x;
      b.y = g_vbox_pic.y;
      b.w = g_vbox_pic.w;
      b.h = g_vbox_pic.h;
      return b;
    }
    return nominal_of(d, base_area);
  }
  return nominal_of(d, a);
}

/* the overlays of g as composite sources, bottom first, placed against ref */
static unsigned ovl_sources(uint8_t d, const struct ovl_group *g, struct chs_box ref, struct chs_picture pics[OVL_MAX],
                            struct comp_src src[OVL_MAX])
{
  unsigned k, n = 0;
  for (k = 0; k < g->n && k < OVL_MAX; k++) {
    const struct svc_session *s = sess_by_id(g->item[k].session);
    const struct svc_area *ar = s ? &s->area[d][g->item[k].area] : 0;
    if (!ar || ar->pic_slot < 0) continue;
    pic_of(ar, &pics[n]);
    src[n].p = &pics[n];
    comp_place(&pics[n], ref, &src[n].x, &src[n].y);
    n++;
  }
  return n;
}

static uint32_t us_now(void)
{
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint32_t)t.tv_sec * 1000000u + (((uint32_t)t.tv_nsec >> 10) * 1049u >> 10); /* nsec / 1000 without a division */
}

/* The composite of base (NULL: alone) and g's overlays in the box canvas, overlays placed against ref, handed to back end i as the
 * picture of d/a. Returns the back end's code, or 1 when no composite could be made (canvas larger than g_comp): the caller shows the
 * base by itself. Log level 2: the time it took and its size (step 9 of docs/COMPOSITING_PLAN.md). */
static int show_composite(int i, uint8_t d, uint8_t a, const struct chs_picture *base, const struct ovl_group *g, struct chs_box canvas,
                          struct chs_box ref, struct chs_limit *lim)
{
  struct chs_picture pics[OVL_MAX], out;
  struct comp_src src[OVL_MAX];
  unsigned n = ovl_sources(d, g, ref, pics, src);
  uint32_t t0 = us_now(), t1;
  if (comp_make(base, src, n, canvas, g_comp, SVC_VID_BOX_PIX) < 0) {
    chs_log(1, "core: composite of %u/%u %ux%u is larger than the buffer: the base alone", d, a, canvas.w, canvas.h);
    return 1;
  }
  t1 = us_now();
  memset(&out, 0, sizeof out);
  out.x = canvas.x;
  out.y = canvas.y;
  out.w = canvas.w;
  out.h = canvas.h;
  out.stride = (uint32_t)canvas.w * 4u;
  out.argb = g_comp;
  out.flags = base ? (uint8_t)(base->flags & CHS_BMP_EXTENDED) : 0;
  out.slot = base ? base->slot : 0;
  out.colours = base ? base->colours : 0;
  chs_log(2, "core: composite %u/%u %ux%u at %d,%d, %u overlay(s) over %s, %u us", d, a, canvas.w, canvas.h, canvas.x, canvas.y, n,
          base ? "a base" : "nothing", (unsigned)(t1 - t0));
  return C.be[i]->show_bitmap(C.ctx[i], d, a, &out, lim);
}

static void area_draw(uint8_t d, uint8_t a, struct svc_session *s, uint8_t kinds, uint8_t nominal_only)
{
  struct area_st *S = &C.st[d][a];
  struct svc_area *ar = &s->area[d][a];
  int force = !S->valid, i, rc;
  struct chs_limit lim;
  const struct ovl_group *ovg;
  uint32_t rev;
  memset(&lim, 0, sizeof lim);

  if ((kinds & CHS_KIND_GUIDANCE) && a == CHS_AREA_GUIDANCE && s->has_g && (force || S->g_rev != s->g_rev)) {
    S->g_rev = s->g_rev;
    i = be_route(d, a, CHS_KIND_GUIDANCE);
    if (i >= 0 && C.be[i]->show_guidance) {
      rc = C.be[i]->show_guidance(C.ctx[i], d, &s->g);
      note_draw(d, a, i);
      if (rc != CHS_OK) draw_failed(s, d, a, CHS_KIND_GUIDANCE, rc, 0);
    }
  }
  if ((kinds & CHS_KIND_DRAWING) && ar->has_d && (force || S->d_rev != ar->d_rev)) {
    i = be_route(d, a, CHS_KIND_DRAWING);
    if (i >= 0 && C.be[i]->show_drawing) {
      if (C.be[i]->busy && C.be[i]->busy(C.ctx[i], d, a)) {
        /* one goes out, one waits: the stored drawing is the latest, a newer one replaces it meanwhile; the next pass tries again */
        S->d_rev = ar->d_rev - 1u;
      } else {
        S->d_rev = ar->d_rev;
        rc = C.be[i]->show_drawing(C.ctx[i], d, a, &ar->d, &lim);
        note_draw(d, a, i);
        if (rc != CHS_OK) draw_failed(s, d, a, CHS_KIND_DRAWING, rc, &lim);
      }
    }
  }
  /* the picture, or with overlays over it (rule 10) the composite: rev covers the base and every overlay's picture and place */
  ovg = (kinds & CHS_KIND_BITMAP) && ar->pic_slot >= 0 ? over_base(d, a, s->id) : 0;
  rev = ovg ? items_rev(d, ovg, mix(mix(2166136261u, ar->b_rev), nominal_only)) : ar->b_rev;
  if ((kinds & CHS_KIND_BITMAP) && ar->pic_slot >= 0 && (force || S->b_rev != rev)) {
    struct chs_picture p;
    S->b_rev = rev;
    i = be_route(d, a, CHS_KIND_BITMAP);
    if (i >= 0) {
      pic_of(ar, &p);
      if (nominal_only) { /* never with the extended flag, and only if it fits the nominal box */
        p.flags &= (uint8_t)~CHS_BMP_EXTENDED;
        rc = nominal_fit(d, a, &p, &lim);
        if (rc != CHS_OK) {
          if (S->drawn) { /* what the unit shows of this owner is a picture it must not show now */
            area_clear(d, a);
            S->g_rev = s->g_rev - 1u; /* other kinds of this owner are drawn again on the next pass */
            S->d_rev = ar->d_rev - 1u;
          }
          draw_failed(s, d, a, CHS_KIND_BITMAP, rc, &lim);
          i = -1;
        }
      }
    }
    /* As with drawings, one goes out and one waits: the session's stored picture is always the newest (a newer one replaces it),
     * and it goes out on a later pass once the back end is free. "Busy" is never a refusal: the client got its picture taken,
     * and an app that read BUSY as REFUSED would give the area up for good (iDriveDeck ShiftDeck in IDEmu, MINI F54). */
    if (i >= 0 && C.be[i]->busy && C.be[i]->busy(C.ctx[i], d, a)) {
      S->b_rev = rev - 1u;
      i = -1;
    }
    if (i >= 0) {
      struct chs_box cv;
      cv.x = p.x;
      cv.y = p.y;
      cv.w = p.w;
      cv.h = p.h;
      rc = ovg ? show_composite(i, d, a, &p, ovg, cv, cv, &lim) : 1;
      if (rc == 1) rc = C.be[i]->show_bitmap(C.ctx[i], d, a, &p, &lim);
      if (rc == CHS_E_BUSY) {
        S->b_rev = rev - 1u; /* the transport is not ready (MOST terminal not available yet): try again */
      } else {
        note_draw(d, a, i);
        if (rc != CHS_OK) draw_failed(s, d, a, CHS_KIND_BITMAP, rc, &lim);
      }
    }
  }
  /* video shown as paced bitmaps with overlays over it: an overlay that changed is drawn with the last frame, without waiting for
   * the next one (video_as_bitmap() draws them with every frame) */
  if ((kinds & CHS_KIND_VIDEO) && S->vdeg && g_vbox_area == (int)(d * CHS_AREAS + a)) {
    const struct ovl_group *g = over_base(d, a, s->id);
    uint32_t orev = g ? items_rev(d, g, 1u) : 0;
    i = S->vbe;
    if (orev != S->o_rev && !(C.be[i]->busy && C.be[i]->busy(C.ctx[i], d, a))) {
      struct chs_box cv;
      cv.x = g_vbox_pic.x;
      cv.y = g_vbox_pic.y;
      cv.w = g_vbox_pic.w;
      cv.h = g_vbox_pic.h;
      rc = g ? show_composite(i, d, a, &g_vbox_pic, g, cv, cv, &lim) : 1;
      if (rc == 1) rc = C.be[i]->show_bitmap(C.ctx[i], d, a, &g_vbox_pic, &lim);
      if (rc != CHS_E_BUSY) {
        S->o_rev = orev;
        note_draw(d, a, i);
      }
    }
  }
  S->valid = 1;
}

/* ---- events -------------------------------------------------------------- */

static void to_claimants(uint8_t d, uint8_t type, uint8_t detail)
{
  unsigned i, a;
  for (i = 0; i < SVC_MAX_SESSIONS; i++) {
    struct svc_session *s = &g_sess[i];
    int has = 0;
    if (!s->used) continue;
    for (a = 0; a < CHS_AREAS; a++) has |= s->area[d][a].claimed;
    if (has) ipc_event(s, type, d, 0, detail, "bmw");
  }
}

static void factory_begin(uint8_t d)
{
  unsigned a;
  chs_log(1, "core: factory output on display %u", d);
  for (a = 0; a < CHS_AREAS; a++) { /* nothing is sent to the display; what we drew is BMW's to cover */
    struct area_st *S = &C.st[d][a];
    S->drawn = 0;
    S->kinds = 0;
    S->valid = 0;
    S->vstarted = 0;
    S->alone = 0;
    S->o_rev = 0;
    vdeg_end((uint8_t)d, (uint8_t)a);
    if (S->sess) S->resume = 1;
  }
  to_claimants(d, CHS_EV_FACTORY, 1);
}

static void factory_end(uint8_t d)
{
  unsigned i;
  chs_log(1, "core: factory output over on display %u", d);
  for (i = 0; i < C.nbe; i++)
    if (serves(i, d)) {
      C.be[i]->forget(C.ctx[i], d);
      C.touched |= (uint8_t)(1u << i);
    }
  to_claimants(d, CHS_EV_FACTORY, 0);
}

static void area_apply(uint8_t d, uint8_t a, const struct arb_owner *o)
{
  struct area_st *S = &C.st[d][a];
  struct svc_session *ns_s = 0, *os;
  uint32_t ns = 0;
  uint8_t kinds = 0, nominal = 0;
  if (o->session && o->level == 1) {
    ns_s = sess_by_id(o->session);
    if (ns_s) {
      ns = o->session;
      kinds = o->kinds;
      nominal = o->nominal_only ? 1 : 0;
    }
  }
  os = S->sess ? sess_by_id(S->sess) : 0;
  if (ns != S->sess) {
    if (os && ns) {
      os->area[d][a].preempted = 1;
      ipc_event(os, CHS_EV_PREEMPTED, d, a, 0, ns_s->app);
    } else if (os && !ns && o->why == ARB_WHY_COVERED) { /* a picture of another app covers the area and nobody is shown in it */
      const struct svc_session *by = o->by ? sess_by_id(o->by) : 0;
      os->area[d][a].preempted = 1;
      ipc_event(os, CHS_EV_PREEMPTED, d, a, 0, by ? by->app : 0);
    }
    if (S->drawn) {
      if (!ns || (S->kinds & (uint8_t)~kinds)) area_clear(d, a);
    }
    if (S->vstarted) { /* another owner's picture replaces the stream */
      if (C.be[S->vbe]->video_stop) C.be[S->vbe]->video_stop(C.ctx[S->vbe], d, a);
      C.touched |= (uint8_t)(1u << S->vbe);
      S->vstarted = 0;
    }
    vdeg_end(d, a);
    S->sess = ns;
    S->valid = 0;
    S->resume = 0;
    if (ns) {
      struct svc_area *ar = &ns_s->area[d][a];
      ipc_event(ns_s, ar->preempted ? CHS_EV_RESUMED : CHS_EV_OWNED, d, a, kinds, ns_s->app);
      ar->preempted = 0;
    }
  } else if (ns) {
    if (S->resume) {
      ipc_event(ns_s, CHS_EV_RESUMED, d, a, kinds, ns_s->app);
      S->resume = 0;
      S->valid = 0;
    }
    if (S->drawn && (S->kinds & (uint8_t)~kinds)) area_clear(d, a); /* a kind went away: start the picture over */
    if (S->vstarted && !(kinds & CHS_KIND_VIDEO)) { /* the stream went stale while this owner shows other kinds */
      if (C.be[S->vbe]->video_stop) C.be[S->vbe]->video_stop(C.ctx[S->vbe], d, a);
      C.touched |= (uint8_t)(1u << S->vbe);
      S->vstarted = 0;
      vdeg_end(d, a);
    }
    if (S->nom != nominal) S->valid = 0; /* the box the picture is held to changed: draw it again */
  }
  S->kinds = kinds;
  S->nom = ns ? nominal : 0;
  if (ns) area_draw(d, a, ns_s, kinds, nominal);
}

/* ---- capabilities -------------------------------------------------------- */

static void merge_display(struct chs_display_caps *t, const struct chs_display_caps *s)
{
  unsigned a;
  if (!t->installed) {
    *t = *s;
    return;
  }
  t->allowed |= s->allowed;
  t->available |= s->available;
  t->factory |= s->factory;
  t->either_or |= s->either_or;
  if (!t->transport) t->transport = s->transport;
  if (!t->width) {
    t->width = s->width;
    t->height = s->height;
  }
  for (a = 0; a < CHS_AREAS; a++) {
    t->area[a].installed |= s->area[a].installed;
    t->area[a].allowed |= s->area[a].allowed;
    t->area[a].available |= s->area[a].available;
    t->area[a].shares |= s->area[a].shares;
  }
}

/* What a back end cannot show is never offered as a kind: guidance data needs show_guidance (a unit that takes drawings
 * leaves it NULL and the data only ranks apps), a drawing needs show_drawing; 0x02 and 0x04 (service-drawn widgets
 * and text) no longer exist. */
static void mask_kinds(unsigned i, struct chs_caps *c)
{
  uint8_t keep = (uint8_t)KINDS_ALL;
  unsigned d, a;
  if (!C.be[i]->show_guidance) keep &= (uint8_t)~CHS_KIND_GUIDANCE;
  if (!C.be[i]->show_drawing) keep &= (uint8_t)~CHS_KIND_DRAWING;
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) {
      c->display[d].area[a].installed &= keep;
      c->display[d].area[a].allowed &= keep;
      c->display[d].area[a].available &= keep;
    }
}

static void fill_owners(void);

/* The area descriptions (chs_area_info) do not go with the caps on the wire, and a client keeps its copy until the caps change.
 * A description that changes without them - the picture buffer and the arrow box, measured seconds after the registry named the
 * terminal; the handles learnt from the navigation; the limits of another transmission type - never reached a client that had asked
 * before: in a car (2026-12-20) a client drew for the guessed 170 x 120 on a 126 x 77 buffer, was refused twice and showed texts
 * only for the whole session. So they count for "changed": one fingerprint of the description of every area as its clients get it
 * (core_area_info), over every field but `available` (it flips with each drawing). */
static uint32_t info_fingerprint(void)
{
  const unsigned char *p;
  uint32_t h = 2166136261u;
  unsigned d, a, k;
  for (d = 0; d < CHS_DISPLAYS; d++) {
    for (a = 0; a < CHS_AREAS; a++) {
      struct chs_area_info ai;
      if (core_area_info((uint8_t)d, (uint8_t)a, &ai) < 0)
        continue;
      ai.available = 0;
      p = (const unsigned char *)&ai;
      for (k = 0; k < sizeof ai; k++)
        h = (h ^ p[k]) * 16777619u;
    }
  }
  return h;
}

static void caps_merge(void)
{
  struct chs_caps m;
  unsigned i, d, a;
  uint32_t fp = info_fingerprint(), fp_was = C.info_fp;
  int same;
  C.info_fp = fp;
  memset(&m, 0, sizeof m);
  m.size = sizeof m;
  m.night = 255;
  m.features = g_comp ? CHS_FEAT_OVERLAY : 0;
  for (i = 0; i < C.nbe; i++) {
    struct chs_caps *c = &C.bcaps[i];
    memset(c, 0, sizeof *c);
    c->size = sizeof *c;
    c->night = 255;
    C.be[i]->caps(C.ctx[i], c);
    mask_kinds(i, c);
    if (!m.family[0]) chs_scopy(m.family, c->family, sizeof m.family);
    if (!m.firmware[0]) chs_scopy(m.firmware, c->firmware, sizeof m.firmware);
    if (m.night == 255) m.night = c->night;
    for (d = 0; d < CHS_DISPLAYS; d++)
      if (c->display[d].installed) merge_display(&m.display[d], &c->display[d]);
  }
  for (d = 0; d < CHS_DISPLAYS; d++) {
    for (i = 0; i < C.nbe; i++)
      if (serves(i, (uint8_t)d) && C.be[i]->factory_active && C.be[i]->factory_active(C.ctx[i], (uint8_t)d))
        m.display[d].factory = 1;
    for (a = 0; a < CHS_AREAS; a++) m.display[d].area[a].owner_level = 255;
    C.factory[d] = m.display[d].factory ? 1 : 0;
  }
  m.generation = 0;
  same = memcmp(&m, &C.base, sizeof m) == 0;
  if (!C.caps_init) {
    m.generation = 1;
    C.caps_init = 1;
  } else if (!same || fp != fp_was) {
    m.generation = C.caps.generation + 1;
    chs_log(1, "core: capabilities changed, generation %u%s", (unsigned)m.generation,
            same ? " (an area's description, the caps as before)" : "");
    C.base = m;
    C.base.generation = 0;
    C.caps = m;
    for (i = 0; i < SVC_MAX_SESSIONS; i++)
      if (g_sess[i].used) ipc_event(&g_sess[i], CHS_EV_CAPS_CHANGED, 0, 0, (uint8_t)(m.generation & 0xFF), 0);
    return;
  } else {
    m.generation = C.caps.generation;
  }
  C.base = m;
  C.base.generation = 0;
  C.caps = m;
}

static void caps_refresh(void)
{
  caps_merge();
  fill_owners();
}

static void fill_owners(void)
{
  unsigned d, a;
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) {
      struct chs_area_caps *ac = &C.caps.display[d].area[a];
      struct svc_session *s = C.factory[d] ? 0 : sess_by_id(C.st[d][a].sess);
      memset(ac->owner, 0, sizeof ac->owner);
      if (C.factory[d]) ac->owner_level = 0;
      else if (s) {
        ac->owner_level = 1;
        chs_scopy(ac->owner, s->app, sizeof ac->owner);
      } else ac->owner_level = 255;
      ac->overlays = 0;
    }
  for (d = 0; d < CHS_DISPLAYS; d++) /* overlays drawn in each area (over its owner, or alone) */
    for (a = 0; a < CHS_AREAS; a++) {
      const struct ovl_group *g = &C.ovl.group[d][a];
      if (g->n && !C.factory[d] && g->show_area < CHS_AREAS) C.caps.display[d].area[g->show_area].overlays = g->n;
    }
}

/* ---- prefs ---------------------------------------------------------------- */

static void prefs_refresh(uint32_t now)
{
  if (!C.prefs_dirty && chs_since(now, C.prefs_at) < 1000) return;
  prefs_load(&C.aenv, g_sess, &C.pf);
  prefs_load_overlay(&C.oenv, g_sess);
  svc_log_level = C.pf.log;
  C.prefs_dirty = 0;
  C.prefs_at = now;
}

void core_prefs_changed(void)
{
  C.prefs_dirty = 1;
  core_pass();
}

void core_now_session_changed(void) { C.prefs_dirty = 1; /* new apps may have their own off_ switch */ }

/* ---- the pass ------------------------------------------------------------- */

static const struct chs_profile *profile_of(uint8_t d, uint8_t a)
{
  int i = be_route(d, a, CHS_KIND_BITMAP);
  return (i >= 0 && C.be[i]->profile) ? C.be[i]->profile(C.ctx[i]) : 0;
}

static void build_env(uint32_t near_m[CHS_DISPLAYS])
{
  unsigned d, a;
  for (d = 0; d < CHS_DISPLAYS; d++) {
    struct arb_display *ad = &C.aenv.display[d];
    const struct chs_display_caps *dc = &C.caps.display[d];
    const struct chs_profile *p = profile_of((uint8_t)d, CHS_AREA_GUIDANCE);
    uint8_t off = ad->off;
    memset(ad, 0, sizeof *ad);
    ad->off = off;
    for (a = 0; a < CHS_AREAS; a++) {
      const struct chs_profile *pa = profile_of((uint8_t)d, (uint8_t)a);
      ad->usable[a] = dc->area[a].available;
      ad->shares[a] = dc->area[a].shares;
      ad->extended_covers[a] = pa ? pa->display[d].area[a].bmp.extended_covers : 0;
    }
    ad->factory = C.factory[d];
    ad->either_or = dc->either_or;
    /* either-or display: the back end knows where the car points guidance (HUD-navigation setting); without that answer
     * the car is taken to point it here when guidance can be drawn here */
    ad->navi_here = 1;
    if (dc->either_or) {
      int bi = be_route((uint8_t)d, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE);
      if (bi >= 0 && C.be[bi]->navi_here) ad->navi_here = C.be[bi]->navi_here(C.ctx[bi], (uint8_t)d) ? 1 : 0;
      else ad->navi_here = (dc->area[CHS_AREA_GUIDANCE].available & CHS_KIND_GUIDANCE) ? 1 : 0;
    }
    near_m[d] = p ? (uint32_t)p->display[d].near_m_div10 * 10u : 0;
  }
}

/* ---- overlays (rule 10): decision, pictures alone, events ---- */

/* the flags and switches overlay.c needs that the arbiter has no room for, then the decision */
static void ovl_prepare(void)
{
  unsigned i, d, a;
  for (i = 0; i < C.nclaims; i++) {
    const struct arb_claim *c = &C.claims[i];
    const struct svc_session *s = sess_by_id(c->session);
    uint32_t f = s ? s->area[c->display][c->area].flags : 0;
    C.oflags[i].z = CHS_CLAIM_Z_OF(f);
    C.oflags[i].alone = (uint8_t)((f & CHS_CLAIM_ALONE) ? 1 : 0);
    C.oflags[i].no_overlay = (uint8_t)((f & CHS_CLAIM_NO_OVERLAY) ? 1 : 0);
    C.oflags[i].reserved = 0;
  }
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) { /* video into a sink of its own cannot be drawn over; video shown as pictures can */
      const struct area_st *S = &C.st[d][a];
      int i2 = be_route((uint8_t)d, (uint8_t)a, CHS_KIND_VIDEO);
      C.oenv.video_sink[d][a] = (uint8_t)(S->vstarted ? 1 : S->vdeg ? 0 : (i2 >= 0 && C.be[i2]->video_start) ? 1 : 0);
    }
  /* without the composite buffer nothing is ever drawn over anything: every overlay claim stays as if not shown */
  ovl_decide(C.claims, C.oflags, g_comp ? C.nclaims : 0, &C.aenv, &C.oenv, &C.res, &C.ovl);
}

static int alone_here(uint8_t d, uint8_t a)
{
  const struct ovl_group *g = group_at(d, a);
  return g && g->n && !g->base && g->show_area == a;
}

/* before anything is drawn on the display: areas whose overlays were shown alone and are not now (a base came, they went) */
static void alone_end(uint8_t d)
{
  unsigned a;
  for (a = 0; a < CHS_AREAS; a++) {
    struct area_st *S = &C.st[d][a];
    if (!S->alone || alone_here(d, (uint8_t)a)) continue;
    if (S->drawn) area_clear(d, (uint8_t)a);
    S->alone = 0;
    S->valid = 0;
  }
}

/* overlays shown by themselves in d/a: placed against the nominal box and cut to it (an alone picture never takes the extended box:
 * it would cover areas the arbiter gave to others), drawn in the smallest box round them */
static void alone_draw(uint8_t d, uint8_t a)
{
  struct area_st *S = &C.st[d][a];
  const struct ovl_group *g = group_at(d, a);
  struct chs_picture pics[OVL_MAX];
  struct comp_src src[OVL_MAX];
  struct chs_box ref = nominal_of(d, a), cv;
  struct chs_limit lim;
  uint32_t rev;
  unsigned n;
  int i, rc;
  if (!g || !ref.w || !ref.h) return;
  rev = items_rev(d, g, 0x414C4F4Eu);
  if (!S->alone) {
    S->alone = 1;
    S->valid = 0;
  }
  if (S->valid && S->b_rev == rev) return;
  n = ovl_sources(d, g, ref, pics, src);
  cv = comp_bounds(src, n, ref);
  if (!cv.w || !cv.h) { /* nothing of them inside the box */
    if (S->drawn) area_clear(d, a);
    S->alone = 1;
    S->b_rev = rev;
    S->valid = 1;
    return;
  }
  i = be_route(d, a, CHS_KIND_BITMAP);
  if (i < 0) return;
  if (C.be[i]->busy && C.be[i]->busy(C.ctx[i], d, a)) { /* the next pass, with the pictures newest then */
    S->b_rev = rev - 1u;
    S->valid = 1;
    return;
  }
  memset(&lim, 0, sizeof lim);
  rc = show_composite(i, d, a, 0, g, cv, ref, &lim);
  S->b_rev = rev;
  S->valid = 1;
  if (rc == CHS_E_BUSY || rc == 1) {
    S->b_rev = rev - 1u;
    return;
  }
  note_draw(d, a, i);
  S->kinds = CHS_KIND_BITMAP;
  if (rc != CHS_OK) { /* told to the overlay on top */
    struct svc_session *top = sess_by_id(g->item[g->n - 1].session);
    if (top) draw_failed(top, d, g->item[g->n - 1].area, CHS_KIND_BITMAP, rc, &lim);
  }
}

static const char *app_of(uint32_t sid)
{
  const struct svc_session *s = sid ? sess_by_id(sid) : 0;
  return s ? s->app : "";
}

/* the box an overlay claim is placed against now (chs_overlay_info.canvas) */
static struct chs_box ovl_canvas(const struct arb_claim *c, const struct ovl_state *st)
{
  return canvas_of(c->display, c->area, st->base, st->base_area);
}

/* What each overlay claim is told (docs/ARCHITECTURE.md "Overlays", COMPOSITING_PLAN.md section 9): OWNED / RESUMED when shown,
 * PREEMPTED with the reason when hidden by someone (not when its own picture went, not for factory output: that is
 * CHS_EV_FACTORY), CAPS_CHANGED when the box it is placed against changed or it went from over a base to alone or back. Detail:
 * CHS_EVD_OVERLAY + how it is shown or why it is hidden. */
static void ovl_events(void)
{
  unsigned i;
  for (i = 0; i < C.nclaims; i++) {
    const struct arb_claim *c = &C.claims[i];
    const struct ovl_state *st = &C.ovl.claim[i];
    struct svc_session *s;
    struct svc_area *ar;
    struct chs_box cv;
    if (!c->overlay) continue;
    s = sess_by_id(c->session);
    if (!s) continue;
    ar = &s->area[c->display][c->area];
    if (!ar->claimed || !(ar->flags & CHS_CLAIM_OVERLAY)) continue;
    cv = ovl_canvas(c, st);
    if (st->shown && !ar->ovl_shown) {
      ipc_event(s, ar->preempted ? CHS_EV_RESUMED : CHS_EV_OWNED, c->display, c->area, (uint8_t)(CHS_EVD_OVERLAY | st->shown),
                app_of(st->base));
      ar->preempted = 0;
    } else if (!st->shown && ar->ovl_shown) {
      if (st->why != CHS_OVL_WHY_NONE) {
        const char *by = app_of(st->base);
        if (st->why == CHS_OVL_WHY_TOO_MANY) {
          const struct ovl_group *g = group_at(c->display, c->area);
          if (g && g->n) by = app_of(g->item[0].session); /* the lowest shown: it stayed, this one did not */
        }
        if (st->why != CHS_OVL_WHY_FACTORY)
          ipc_event(s, CHS_EV_PREEMPTED, c->display, c->area, (uint8_t)(CHS_EVD_OVERLAY | st->why), by);
        ar->preempted = 1;
      }
    } else if (st->shown && (st->shown != ar->ovl_shown || memcmp(&cv, &ar->ovl_canvas, sizeof cv))) {
      ipc_event(s, CHS_EV_CAPS_CHANGED, c->display, c->area, CHS_EVD_OVERLAY, app_of(st->base));
    }
    ar->ovl_shown = st->shown;
    ar->ovl_canvas = cv;
  }
}

int core_overlay_info(const struct svc_session *s, uint8_t d, uint8_t a, struct chs_overlay_info *out)
{
  unsigned i;
  const struct svc_area *ar = &s->area[d][a];
  memset(out, 0, sizeof *out);
  out->base_area = 0xFF;
  if (!ar->claimed || !(ar->flags & CHS_CLAIM_OVERLAY)) return CHS_E_NO_CLAIM;
  for (i = 0; i < C.nclaims; i++) {
    const struct arb_claim *c = &C.claims[i];
    const struct ovl_state *st = &C.ovl.claim[i];
    if (c->session != s->id || c->display != d || c->area != a || !c->overlay) continue;
    out->shown = st->shown;
    out->why = st->why;
    out->base_area = st->base_area;
    out->rank = st->rank;
    out->canvas = ovl_canvas(c, st);
    chs_scopy(out->base_app, app_of(st->base), sizeof out->base_app);
    return CHS_OK;
  }
  out->canvas = nominal_of(d, a); /* claimed since the last pass: not decided yet */
  return CHS_OK;
}

static void probe_service(int force);

void core_pass(void)
{
  uint32_t now, near_m[CHS_DISPLAYS];
  unsigned n, d, a, i;
  if (!C.up || C.in_pass) return;
  C.in_pass = 1;
  now = svc_now();
  caps_refresh();
  prefs_refresh(now);
  build_env(near_m);
  n = sess_build_claims(C.claims, ARB_MAX_CLAIMS, now, &C.aenv, near_m);
  C.nclaims = n;
  arb_decide(C.claims, n, &C.aenv, &C.res);
  ovl_prepare();
  for (d = 0; d < CHS_DISPLAYS; d++) {
    if (C.factory[d] != C.fprev[d]) {
      if (C.factory[d]) factory_begin((uint8_t)d);
      else factory_end((uint8_t)d);
      C.fprev[d] = C.factory[d];
    }
    if (C.factory[d]) continue; /* BMW's output: not a single call for this display */
    alone_end((uint8_t)d); /* first: a clear after a base's picture on the same surface would take it away */
    for (a = 0; a < CHS_AREAS; a++) area_apply((uint8_t)d, (uint8_t)a, &C.res.owner[d][a]);
    for (a = 0; a < CHS_AREAS; a++)
      if (alone_here((uint8_t)d, (uint8_t)a)) alone_draw((uint8_t)d, (uint8_t)a);
  }
  ovl_events();
  for (i = 0; i < C.nbe; i++) /* "at once after any call" */
    if (C.touched & (1u << i)) C.be[i]->tick(C.ctx[i]);
  C.touched = 0;
  fill_owners();
  state_write(&C.caps, svc_epoch);
  C.dirty &= ~(CHS_CHG_CAPS | CHS_CHG_FACTORY | CHS_CHG_NIGHT);
  C.in_pass = 0;
  probe_service(0);
}

int core_pass_sync(uint32_t session, uint8_t kinds, struct chs_limit *lim)
{
  int rc;
  C.sync_on = 1;
  C.sync_sid = session;
  C.sync_kinds = kinds;
  C.sync_rc = 0;
  memset(&C.sync_lim, 0, sizeof C.sync_lim);
  core_pass();
  C.sync_on = 0;
  rc = C.sync_rc;
  if (rc && lim) *lim = C.sync_lim;
  return rc;
}

/* ---- requests answered from here ------------------------------------------ */

int core_claim_check(const struct svc_session *s, uint8_t d, uint8_t a, uint8_t kinds)
{
  const struct chs_area_caps *ac = &C.caps.display[d].area[a];
  unsigned i;
  if (!C.in_pass) caps_refresh(); /* the claim is judged on what the car says now */
  prefs_refresh(svc_now());
  if (C.aenv.display[d].off) return CHS_E_OFF;
  for (i = 0; i < ARB_ORDER_MAX; i++)
    if (C.aenv.off_app[i][0] && chs_seq(C.aenv.off_app[i], s->app)) return CHS_E_OFF;
  if (!(ac->installed & kinds)) return CHS_E_UNSUPPORTED;
  if (!(ac->allowed & kinds)) return CHS_E_NOT_ALLOWED;
  if (C.st[d][a].sess == s->id) C.st[d][a].vrefused = 0; /* a new CLAIM lets the stream try again */
  return CHS_OK;
}

int core_area_info(uint8_t d, uint8_t a, struct chs_area_info *out)
{
  int i = be_route(d, a, KINDS_ALL);
  memset(out, 0, sizeof *out);
  if (i < 0 || !C.be[i]->area_info) return -1;
  if (C.be[i]->area_info(C.ctx[i], d, a, out) < 0) {
    memset(out, 0, sizeof *out);
    return -1;
  }
  return 0;
}

/* A drawing about to be stored, against what the unit takes in this area. The back end that shows drawings here tells the
 * limits (area_info); the checks are the text roles the area has and chs_fit_check with a chs_fit built from them:
 *   box            0,0 and width x height of the area's info: the whole picture a drawing may use, origin top left
 *   max_points     poly_points      max_polys      poly_count
 *   convex_only    no CHS_POLY_CONCAVE in poly_flags        outline_only   no CHS_POLY_FILLED
 *   straight_first the profile's CHS_QUIRK_POLY_FIRST_POINT
 * A back end with no area_info, or one that does not know the size yet (width 0), leaves the geometry to its own show_drawing. */
int core_draw_check(uint8_t d, uint8_t a, const struct chs_drawing *dr, struct chs_limit *lim)
{
  struct chs_area_info ai;
  struct chs_fit f;
  const struct chs_profile *pr;
  unsigned i;
  int bi = be_route(d, a, CHS_KIND_DRAWING);
  memset(lim, 0, sizeof *lim);
  if (bi < 0 || !C.be[bi]->show_drawing || !(C.bcaps[bi].display[d].area[a].installed & CHS_KIND_DRAWING)) return CHS_E_UNSUPPORTED;
  if (core_area_info(d, a, &ai) < 0) return CHS_OK;
  for (i = 0; i < dr->n_text; i++)
    if (dr->text[i].text[0] && !(ai.text_roles & (1u << dr->text[i].role))) { /* a role the area lacks is CHS_E_UNSUPPORTED; an empty line there is nothing to show */
      lim->what = CHS_LIM_TEXT;
      lim->limit = ai.text_slots;
      lim->asked = dr->text[i].role;
      return CHS_E_UNSUPPORTED;
    }
  if (dr->bar != CHS_DRAW_NO_BAR && !ai.bar) return CHS_E_UNSUPPORTED; /* a bar value where the unit shows none */
  if (!ai.width || !ai.height) { /* 0 x 0: the area takes text lines only */
    if (!dr->n_poly) return CHS_OK;
    lim->what = CHS_LIM_POLYS;
    lim->limit = 0;
    lim->asked = dr->n_poly;
    return CHS_E_UNSUPPORTED;
  }
  pr = C.be[bi]->profile ? C.be[bi]->profile(C.ctx[bi]) : 0;
  memset(&f, 0, sizeof f);
  f.box.w = ai.width;
  f.box.h = ai.height;
  f.max_points = ai.poly_points;
  f.max_polys = ai.poly_count;
  f.convex_only = (uint8_t)!(ai.poly_flags & CHS_POLY_CONCAVE);
  f.outline_only = (uint8_t)!(ai.poly_flags & CHS_POLY_FILLED);
  f.straight_first = (uint8_t)(pr && (pr->quirks & CHS_QUIRK_POLY_FIRST_POINT));
  return chs_fit_check(dr, &f, lim);
}

static void probe_send(const struct probe_wait *w, const struct chs_bitmap_info *info, uint8_t final)
{
  struct chs_m_probe p;
  memset(&p, 0, sizeof p);
  p.display = w->d;
  p.area = w->a;
  p.final = final;
  p.info = *info;
  ipc_send(&w->to, CHS_M_PROBE, w->session, w->seq, &p, sizeof p);
}

void core_probe_request(const struct chs_addr *to, uint32_t session, uint32_t seq, uint8_t d, uint8_t a)
{
  struct probe_wait w;
  struct chs_bitmap_info info;
  int i = be_route(d, a, CHS_KIND_BITMAP | CHS_KIND_VIDEO), r = 1;
  unsigned k;
  memset(&info, 0, sizeof info);
  memset(&w, 0, sizeof w);
  w.used = 1;
  w.d = d;
  w.a = a;
  w.to = *to;
  w.session = session;
  w.seq = seq;
  w.deadline = svc_now() + SVC_PROBE_WAIT_MS;
  if (i >= 0 && C.be[i]->bitmap_probe) r = C.be[i]->bitmap_probe(C.ctx[i], d, a, &info);
  if (r) { /* the figures are final */
    probe_send(&w, &info, 1);
    return;
  }
  for (k = 0; k < SVC_MAX_PROBES; k++)
    if (!C.probe[k].used) break;
  if (k == SVC_MAX_PROBES) { /* nobody can wait for the measurement: this is the last word */
    probe_send(&w, &info, 1);
    return;
  }
  probe_send(&w, &info, 0); /* profile figures now, the measured ones follow */
  C.probe[k] = w;
}

/* Sends the final answer to everybody who is waiting once the back end has it
 * (CHS_CHG_PROBE) or the wait ran out. */
static void probe_service(int force)
{
  unsigned k;
  uint32_t now = svc_now();
  for (k = 0; k < SVC_MAX_PROBES; k++) {
    struct probe_wait *w = &C.probe[k];
    struct chs_bitmap_info info;
    int i, r = 0, late;
    if (!w->used) continue;
    late = chs_since(now, w->deadline) >= 0;
    if (!force && !late) continue;
    memset(&info, 0, sizeof info);
    i = be_route(w->d, w->a, CHS_KIND_BITMAP | CHS_KIND_VIDEO);
    if (i >= 0 && C.be[i]->bitmap_probe) r = C.be[i]->bitmap_probe(C.ctx[i], w->d, w->a, &info);
    else r = 1;
    if (r || late) {
      probe_send(w, &info, 1);
      w->used = 0;
    }
  }
}

/* Video into an area whose back end has no video sink (or says "as paced bitmaps"): the frame is decoded, scaled into the nominal box
 * and shown as a bitmap whenever the back end is not busy; frames that arrive meanwhile are dropped (H.264 units are still decoded:
 * the next picture needs them). RAW_BGRA bytes b,g,r,a are the little-endian words 0xAARRGGBB of an ARGB8888 picture, so the frame is
 * its own picture; only the alpha is forced opaque, as video has none. Returns 0 (shown or dropped) or a CHS_E_* for the ACK. */
static int video_as_bitmap(struct svc_session *s, struct area_st *S, uint8_t d, uint8_t a, const struct chs_m_video *m,
                           const struct chs_video *v, struct chs_limit *lim)
{
  struct chs_picture src, out;
  struct chs_bitmap_info info;
  const struct chs_picture *show = &src;
  int i = S->vbe, r;
  uint32_t k, n;
  if (m->codec == CHS_CODEC_H264_ANNEXB || m->codec == CHS_CODEC_H264_AVCC) {
    if (!g_h264 || (g_h264_user >= 0 && g_h264_user != (int)(d * CHS_AREAS + a))) return CHS_E_UNSUPPORTED; /* no decoder, or busy */
    g_h264_user = (int)(d * CHS_AREAS + a);
  } else if (m->codec != CHS_CODEC_RAW_BGRA) {
    return CHS_E_ARG;
  }
  memset(&info, 0, sizeof info);
  memset(&src, 0, sizeof src);
  if (C.be[i]->bitmap_probe) C.be[i]->bitmap_probe(C.ctx[i], d, a, &info); /* only the figures: nominal box */
  if (!info.nominal.w || !info.nominal.h) {
    const struct chs_profile *pr = profile_of(d, a);
    if (pr) info.nominal = pr->display[d].area[a].bmp.nominal;
  }
  if (!info.nominal.w || !info.nominal.h || (uint32_t)info.nominal.w * info.nominal.h > SVC_VID_BOX_PIX) return CHS_E_UNSUPPORTED;

  if (m->codec == CHS_CODEC_RAW_BGRA) {
    if (!m->w || !m->h || (uint64_t)m->w * m->h * 4u > v->bytes) return CHS_E_ARG;
    if (C.be[i]->busy && C.be[i]->busy(C.ctx[i], d, a)) return CHS_OK; /* still going out: this frame is dropped */
    src.w = m->w;
    src.h = m->h;
    src.stride = (uint32_t)m->w * 4u;
    src.argb = (const uint32_t *)v->data;
  } else { /* H.264: every unit goes into the decoder, a picture is shown when the back end has room */
    r = chs_h264_decode(g_h264, v, (const uint8_t *)v->data, &out);
    if (r <= 0) return CHS_OK; /* not yet a picture, or a broken unit: nothing to show */
    if (C.be[i]->busy && C.be[i]->busy(C.ctx[i], d, a)) return CHS_OK;
    src = out;
  }
  chs_scale(show, g_vbox, info.nominal.w, info.nominal.h, 0xFF000000u);
  n = (uint32_t)info.nominal.w * info.nominal.h;
  for (k = 0; k < n; k++) g_vbox[k] |= 0xFF000000u;
  memset(&out, 0, sizeof out);
  out.x = info.nominal.x;
  out.y = info.nominal.y;
  out.w = info.nominal.w;
  out.h = info.nominal.h;
  out.argb = g_vbox;
  g_vbox_pic = out;
  g_vbox_area = (int)(d * CHS_AREAS + a);
  { /* overlays over the video (rule 10): every frame is a composite while one is shown */
    const struct ovl_group *g = over_base(d, a, s->id);
    struct chs_box cv;
    cv.x = out.x;
    cv.y = out.y;
    cv.w = out.w;
    cv.h = out.h;
    r = g ? show_composite(i, d, a, &out, g, cv, cv, lim) : 1;
    S->o_rev = g ? items_rev(d, g, 1u) : 0;
  }
  if (r == 1) r = C.be[i]->show_bitmap(C.ctx[i], d, a, &out, lim);
  note_draw(d, a, i);
  C.be[i]->tick(C.ctx[i]);
  return r;
}

int core_video_unit(struct svc_session *s, const struct chs_m_video *m, uint32_t len, struct chs_limit *lim)
{
  struct area_st *S = &C.st[m->display][m->area];
  struct svc_area *ar = &s->area[m->display][m->area];
  uint8_t d = m->display, a = m->area;
  struct chs_video v;
  int i, rc;
  if (m->flags & CHS_VID_END) { /* stream over: release the sink */
    if (S->vstarted && S->sess == s->id) {
      if (C.be[S->vbe]->video_stop) C.be[S->vbe]->video_stop(C.ctx[S->vbe], d, a);
      C.touched |= (uint8_t)(1u << S->vbe);
      S->vstarted = 0;
    }
    if (S->sess == s->id) vdeg_end(d, a);
    ar->video_on = 0;
    core_pass();
    return CHS_OK;
  }
  { /* a stream whose last unit is older than CHS_VIDEO_FRESH_MS had dropped out of the decision: it takes part again first */
    uint32_t now = svc_now();
    int again = !ar->video_on || chs_since(now, ar->v_arrived) > (int32_t)CHS_VIDEO_FRESH_MS;
    ar->v_arrived = now;
    if (again) {
      ar->video_on = 1;
      core_pass();
    }
  }
  if (C.factory[d] || S->sess != s->id) return CHS_OK; /* not shown now: the unit is dropped */
  if (S->vrefused) return CHS_E_UNSUPPORTED; /* the stream cannot be shown: every unit says so, not OK */
  memset(&v, 0, sizeof v);
  v.codec = m->codec;
  v.flags = m->flags;
  v.w = m->w;
  v.h = m->h;
  v.pts_ms = m->pts_ms;
  v.bytes = len;
  v.data = sess_stage();
  if (!S->vstarted && !S->vdeg) { /* the first unit of a stream: sink or paced bitmaps? */
    struct chs_bitmap_info info;
    i = be_route(d, a, CHS_KIND_VIDEO);
    if (i < 0) return CHS_E_UNSUPPORTED;
    memset(&info, 0, sizeof info);
    if (C.be[i]->bitmap_probe) C.be[i]->bitmap_probe(C.ctx[i], d, a, &info);
    if (!C.be[i]->video_start || info.video == 2) {
      int b = be_route(d, a, CHS_KIND_BITMAP);
      if (b < 0 || !g_vbox) {
        S->vrefused = 1;
        return CHS_E_UNSUPPORTED;
      }
      S->vdeg = 1;
      S->vbe = (uint8_t)b;
    }
  }
  if (S->vdeg) {
    rc = video_as_bitmap(s, S, d, a, m, &v, lim);
    if (rc == CHS_E_UNSUPPORTED) S->vrefused = 1; /* the rest of the stream is refused the same way */
    return rc;
  }
  if (!S->vstarted) {
    i = be_route(d, a, CHS_KIND_VIDEO);
    if (i < 0 || !C.be[i]->video_start) return CHS_E_UNSUPPORTED;
    rc = C.be[i]->video_start(C.ctx[i], d, a, &v);
    if (rc == CHS_OK) {
      S->vstarted = 1;
      S->vbe = (uint8_t)i;
    }
  } else {
    i = S->vbe;
    rc = C.be[i]->video_push ? C.be[i]->video_push(C.ctx[i], d, a, &v) : CHS_E_UNSUPPORTED;
  }
  if (rc == CHS_OK) note_draw(d, a, i);
  C.be[i]->tick(C.ctx[i]);
  return rc;
}

/* ---- start, step, stop ------------------------------------------------------ */

#ifdef CHS_HOST
static uint16_t parse_port(const char *s, uint16_t dflt)
{
  uint32_t v = 0;
  if (!s || !*s) return dflt;
  for (; *s; s++) {
    if (*s < '0' || *s > '9') return dflt;
    v = v * 10u + (uint32_t)(*s - '0');
    if (v > 65535u) return dflt;
  }
  return v ? (uint16_t)v : dflt;
}
#endif

/* SIGTERM (the installer's stop, docs/ARCHITECTURE.md "After replacing"): only a flag here; chs_core_done() then says the service
 * is done and chs_core_shutdown() clears what it has on screen, as at a normal end. */
static volatile int g_term;
static void on_term(int sig)
{
  (void)sig;
  g_term = 1;
}

/* <shm>/clusterhud-pid: the process id as decimal text, written in place (QNX /dev/shmem has no rename) */
static void pidfile_write(void)
{
  char num[12];
  unsigned n;
  int fd;
  chs_scopy(C.pidfile, C.shm, sizeof C.pidfile);
  chs_scat(C.pidfile, "/clusterhud-pid", sizeof C.pidfile);
  n = chs_dec(num, (uint32_t)getpid());
  num[n++] = '\n';
  fd = open(C.pidfile, O_WRONLY | O_CREAT | O_TRUNC, CHS_FILE_MODE);
  if (fd >= 0) chs_shared(C.pidfile, CHS_FILE_MODE);
  if (fd < 0 || write(fd, num, n) != (long)n) {
    chs_log(0, "core: cannot write %s", C.pidfile);
    if (fd >= 0) close(fd);
    return;
  }
  close(fd);
}

int chs_core_init(void)
{
  uint16_t port = CHS_PORT;
  char shm[CHS_SHM_DIR_MAX] = CHS_SHM_DEFAULT;
  unsigned i;
#ifdef CHS_HOST
  {
    const char *e = getenv("CHS_SHM_DIR");
    if (e && e[0]) {
      /* the library refuses the same directory (chs_open): never cut the names of the shared files */
      if (chs_slen(e) >= CHS_SHM_DIR_MAX) {
        fprintf(stderr, "clusterhud-svc: CHS_SHM_DIR is longer than %u characters, not started\n", (unsigned)CHS_SHM_DIR_MAX - 1);
        return -1;
      }
      chs_scopy(shm, e, sizeof shm);
    }
    port = parse_port(getenv("CHS_PORT"), CHS_PORT);
  }
#endif
  memset(&C, 0, sizeof C);
  g_term = 0;
  /* a send on a TCP connection the cluster reset (back ends) must not end the service */
  signal(SIGPIPE, SIG_IGN);
  /* the port is the lock: if it is taken another service runs, leave quietly */
  {
    int r = ipc_open(port);
    if (r == -1) return 1;
    if (r < 0) return -1;
  }
  C.port = port;
  chs_scopy(C.shm, shm, sizeof C.shm);
  {
    struct timespec t0;
    clock_gettime(CLOCK_REALTIME, &t0);
    svc_epoch = (uint32_t)t0.tv_sec;
  }
  svc_log_open(shm);
  signal(SIGTERM, on_term);
  pidfile_write();
  state_init(shm);
  sess_shm_dir(shm);
  prefs_init();
  if (sess_init() < 0) {
    chs_log(0, "core: no memory for the picture pool");
    if (C.pidfile[0]) unlink(C.pidfile);
    C.pidfile[0] = 0;
    sess_shutdown();
    ipc_close();
    svc_log_close();
    return -2;
  }
  C.env.now_ms = env_now;
  C.env.log = chs_log;
  C.env.pref = env_pref;
  C.env.changed = env_changed;
  C.env.wake = ipc_wake;
  C.env.core = &C;
  prefs_load(&C.aenv, g_sess, &C.pf);
  svc_log_level = C.pf.log;
  C.prefs_at = svc_now();
  navwatch_start(shm); /* BMW navigation guiding, where the unit can be asked (EntryNav2): the factory flag file */
  for (i = 0; chs_backends[i] && C.nbe < SVC_MAX_BACKENDS; i++) {
    void *ctx = 0;
    if (chs_backends[i]->open(&C.env, &ctx) == 0) {
      C.be[C.nbe] = chs_backends[i];
      C.ctx[C.nbe] = ctx;
      C.nbe++;
      chs_log(1, "core: back end %s open", chs_backends[i]->name);
    } else {
      chs_log(1, "core: back end %s: no transport here", chs_backends[i]->name);
    }
  }
  C.up = 1;
  C.idle_since = svc_now();
  C.last_tick = svc_now() - SVC_TICK_MS;
  g_vbox = (uint32_t *)malloc(SVC_VID_BOX_PIX * sizeof(uint32_t)); /* NULL: video cannot be shown as bitmaps */
  g_vbox_area = -1;
  g_comp = (uint32_t *)malloc(SVC_VID_BOX_PIX * sizeof(uint32_t)); /* NULL: no overlays (rule 10) */
  g_h264 = chs_h264_open();
  g_h264_user = -1;
  chs_log(1, "core: up, port %u, epoch %u, video as bitmaps %s, H.264 decoder %s, overlays %s", (unsigned)port, (unsigned)svc_epoch,
          g_vbox ? "yes" : "no", g_h264 ? "yes" : "no", g_comp ? "yes" : "no");
  core_pass();
  return 0;
}

/* CHS_EV_BITMAP_FREE (0.5.14): to the owner of each bitmap area whose picture stream has just ended (the back end raised CHS_CHG_PROBE).
 * Not "the terminal is idle": other calls of the same terminal (texts, the guidance) are queued all the time, and a bitmap's next picture
 * only needs the stream before it to be done (draw_bitmap answers CHS_E_BUSY for that alone). */
static void bitmap_free_events(void)
{
  unsigned d, a;
  for (d = 0; d < CHS_DISPLAYS; d++) {
    if (C.factory[d]) continue;
    for (a = 0; a < CHS_AREAS; a++) {
      struct area_st *S = &C.st[d][a];
      const struct svc_session *s;
      int i;
      if (!S->sess || !S->drawn) continue;
      i = be_route((uint8_t)d, (uint8_t)a, CHS_KIND_BITMAP);
      if (i < 0) continue;
      s = sess_by_id(S->sess);
      if (s && (s->area[d][a].kinds & CHS_KIND_BITMAP)) ipc_event(s, CHS_EV_BITMAP_FREE, (uint8_t)d, (uint8_t)a, 0, "");
    }
    for (a = 0; a < CHS_AREAS; a++) { /* every overlay drawn: the composite took its picture too */
      const struct ovl_group *g = &C.ovl.group[d][a];
      unsigned k;
      if (!g->n || g->show_area >= CHS_AREAS || !C.st[d][g->show_area].drawn) continue;
      for (k = 0; k < g->n; k++) {
        const struct svc_session *s = sess_by_id(g->item[k].session);
        if (s) ipc_event(s, CHS_EV_BITMAP_FREE, (uint8_t)d, g->item[k].area, CHS_EVD_OVERLAY, "");
      }
    }
  }
}

void chs_core_step(int timeout_ms)
{
  uint32_t now;
  unsigned i;
  if (!C.up) return;
  ipc_poll(timeout_ms);
  now = svc_now();
  sess_housekeeping(now);
  if (ipc_woken() || chs_since(now, C.last_tick) >= (int32_t)SVC_TICK_MS) {
    C.last_tick = now;
    navwatch_step(now);
    for (i = 0; i < C.nbe; i++) C.be[i]->tick(C.ctx[i]);
  }
  if (C.dirty & CHS_CHG_PROBE) {
    C.dirty &= ~CHS_CHG_PROBE;
    probe_service(1);
    C.bmp_free_due = 1;
  } else {
    probe_service(0);
  }
  core_pass();
  if (C.bmp_free_due) {
    C.bmp_free_due = 0;
    bitmap_free_events();
  }
  if (sess_count()) C.idle_since = now;
}

int chs_core_done(void)
{
  uint32_t now = svc_now();
  if (!C.up) return 1;
  if (g_term) {
    chs_log(1, "core: SIGTERM, ending");
    return 1;
  }
  if (sess_count() || C.pf.keep) return 0;
  return chs_since(now, C.idle_since) >= (int32_t)SVC_IDLE_EXIT_MS;
}

void chs_core_shutdown(void)
{
  unsigned d, a, i;
  if (!C.up) return;
  for (d = 0; d < CHS_DISPLAYS; d++) {
    if (C.factory[d]) continue; /* not ours to touch */
    for (a = 0; a < CHS_AREAS; a++)
      if (C.st[d][a].drawn || C.st[d][a].vstarted) area_clear((uint8_t)d, (uint8_t)a);
  }
  for (i = 0; i < C.nbe; i++) {
    if (C.touched & (1u << i)) C.be[i]->tick(C.ctx[i]);
    C.be[i]->close(C.ctx[i]);
  }
  navwatch_stop();
  chs_log(1, "core: down");
  if (g_h264) chs_h264_close(g_h264);
  g_h264 = 0;
  free(g_vbox);
  g_vbox = 0;
  g_vbox_area = -1;
  free(g_comp);
  g_comp = 0;
  sess_shutdown();
  state_remove();
  if (C.pidfile[0]) unlink(C.pidfile);
  C.pidfile[0] = 0;
  ipc_close();
  svc_log_close();
  C.up = 0;
}

int chs_core_run(void)
{
  int r = chs_core_init();
  if (r > 0) return 0; /* another service runs */
  if (r < 0) return 1;
  while (!chs_core_done()) chs_core_step((int)SVC_TICK_MS);
  chs_core_shutdown();
  return 0;
}
