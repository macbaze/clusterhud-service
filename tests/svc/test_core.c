/* Tests of the service core with a fake back end and raw datagrams. */
#include "harness.h"
#include <signal.h>
#include <sys/wait.h>
#include "../../src/port/chs_port.h"

static void start(void) { CHECK_EQ(chs_core_init(), 0); }

static int welcome(struct client *c, const char *app, struct chs_m_welcome *w, uint32_t *seq_out, uint32_t abi)
{
  struct chs_m_hello h;
  struct msg m;
  uint32_t seq;
  memset(&h, 0, sizeof h);
  snprintf(h.app, sizeof h.app, "%s", app);
  h.abi = abi;
  h.pid = (uint32_t)getpid();
  seq = cl_send_as(c, 0, CHS_M_HELLO, &h, sizeof h);
  if (seq_out) *seq_out = seq;
  if (!cl_take(c, CHS_M_WELCOME, &m)) return 0;
  if (w) memcpy(w, m.pl, sizeof *w);
  c->session = m.h.session;
  return 1;
}

/* the owner the service reports for a display/area */
static const char *owner(struct client *c, int d, int a)
{
  static struct chs_caps caps;
  struct msg m;
  cl_clear(c);
  cl_send_as(c, 0, CHS_M_CAPS_REQ, 0, 0);
  if (!cl_take(c, CHS_M_CAPS, &m)) return "(no answer)";
  memcpy(&caps, m.pl, sizeof caps);
  return caps.display[d].area[a].owner;
}
static uint32_t generation(struct client *c)
{
  struct chs_caps caps;
  struct msg m;
  cl_send_as(c, 0, CHS_M_CAPS_REQ, 0, 0);
  if (!cl_take(c, CHS_M_CAPS, &m)) return 0;
  memcpy(&caps, m.pl, sizeof caps);
  return caps.generation;
}

static int release(struct client *c, int d, int a)
{
  struct chs_m_where w;
  memset(&w, 0, sizeof w);
  w.display = (uint8_t)d;
  w.area = (uint8_t)a;
  return cl_ack(c, CHS_M_RELEASE, &w, sizeof w);
}
static int urgent(struct client *c, int d, int a, int level, uint32_t ms)
{
  struct chs_m_where w;
  memset(&w, 0, sizeof w);
  w.display = (uint8_t)d;
  w.area = (uint8_t)a;
  w.level = (uint8_t)level;
  w.ms = ms;
  return cl_ack(c, CHS_M_URGENT, &w, sizeof w);
}

static int last_index(const char *needle)
{
  int i;
  for (i = g_nlog - 1; i >= 0; i--)
    if (strstr(g_log[i], needle)) return i;
  return -1;
}

/* ------------------------------------------------------------------------- */

static void t_hello(void)
{
  struct client a, a2, b;
  struct chs_m_welcome w;
  struct chs_m_ack ack;
  uint32_t seq, s1;
  uint8_t small[3] = {1, 2, 3};
  struct chs_hdr h;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(welcome(&a, "a", &w, &seq, CHS_ABI));
  s1 = a.session;
  CHECK(s1 != 0);
  CHECK_EQ(w.lease_ms, CHS_LEASE_MS);
  CHECK_EQ(w.abi, CHS_ABI);
  CHECK(w.epoch != 0);
  {
    /* WELCOME repeats the HELLO's seq: welcome() took the message out, so ask again */
    struct msg m;
    uint32_t sq;
    struct chs_m_hello hh;
    memset(&hh, 0, sizeof hh);
    strcpy(hh.app, "a");
    hh.abi = CHS_ABI;
    hh.pid = (uint32_t)getpid();
    sq = cl_send_as(&a, 0, CHS_M_HELLO, &hh, sizeof hh);
    CHECK(cl_take(&a, CHS_M_WELCOME, &m));
    CHECK_EQ(m.h.seq, sq);
    CHECK_EQ(m.h.session, s1); /* same address and app: same session */
  }
  /* the same app from another address is another session */
  cl_open(&b, "a");
  CHECK(welcome(&b, "a", 0, 0, CHS_ABI));
  CHECK(b.session != s1);
  /* another app on the same address too */
  cl_open(&a2, "x");
  CHECK(welcome(&a2, "x", 0, 0, CHS_ABI));
  /* ABI mismatch */
  CHECK(!welcome(&a2, "y", 0, 0, 7));
  CHECK(cl_take_ack(&a2, &ack));
  CHECK_EQ(ack.code, CHS_E_ABI);
  /* bad app id */
  CHECK(!welcome(&a2, "Bad App", 0, 0, CHS_ABI));
  CHECK(cl_take_ack(&a2, &ack));
  CHECK_EQ(ack.code, CHS_E_ARG);
  /* garbage is dropped silently */
  cl_clear(&a);
  memset(&h, 0, sizeof h);
  h.magic = 0x12345678;
  h.version = 1;
  h.type = CHS_M_BEAT;
  h.session = s1;
  cl_send_raw(&a, &h, sizeof h);
  CHECK_EQ(a.nq, 0);
  h.magic = CHS_MAGIC;
  h.version = 0;
  cl_send_raw(&a, &h, sizeof h);
  CHECK_EQ(a.nq, 0);
  cl_send_raw(&a, small, 3);
  CHECK_EQ(a.nq, 0);
  /* wrong size for its type: dropped */
  h.version = 1;
  h.type = CHS_M_CLAIM;
  {
    uint8_t dg[sizeof h + 3];
    memcpy(dg, &h, sizeof h);
    memset(dg + sizeof h, 0, 3);
    cl_send_raw(&a, dg, sizeof dg);
  }
  CHECK_EQ(a.nq, 0);
  /* a BEAT with a payload is the wrong size too */
  h.type = CHS_M_BEAT;
  {
    uint8_t dg[sizeof h + 4];
    memcpy(dg, &h, sizeof h);
    memset(dg + sizeof h, 0, 4);
    cl_send_raw(&a, dg, sizeof dg);
  }
  CHECK_EQ(a.nq, 0);
  /* unknown type: ACK UNSUPPORTED */
  h.type = 99;
  cl_send_raw(&a, &h, sizeof h);
  CHECK(cl_take_ack(&a, &ack));
  CHECK_EQ(ack.code, CHS_E_UNSUPPORTED);
  /* a newer client gets ABI */
  h.type = CHS_M_BEAT;
  h.version = 2;
  cl_send_raw(&a, &h, sizeof h);
  CHECK(cl_take_ack(&a, &ack));
  CHECK_EQ(ack.code, CHS_E_ABI);
  /* BEAT is answered with the epoch */
  CHECK_EQ(cl_ack(&a, CHS_M_BEAT, 0, 0), CHS_OK);
  cl_close(&a); cl_close(&a2); cl_close(&b);
  teardown();
}

static void t_guidance_owner(void)
{
  struct client a;
  struct chs_m_event e;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  CHECK_EQ(cl_claim(&a, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(fk_count("show_guidance"), 0); /* a claim without content shows nothing */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 350, "Main St"), CHS_OK);
  CHECK_EQ(fk_count("0:show_guidance d=1 dist=350 road=Main St"), 1);
  CHECK(cl_take_event(&a, CHS_EV_OWNED, &e));
  CHECK_EQ(e.ev.display, CHS_DISPLAY_HUD);
  CHECK_EQ(e.ev.area, CHS_AREA_GUIDANCE);
  CHECK_EQ(e.ev.detail, CHS_KIND_GUIDANCE);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  /* the same again is free, a change is drawn */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 350, "Main St"), CHS_OK);
  CHECK_EQ(fk_count("show_guidance"), 1);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 300, "Main St"), CHS_OK);
  CHECK_EQ(fk_count("show_guidance"), 2);
  /* a guidance error from the back end goes into the ACK */
  g_fk[0].rc_guidance = CHS_E_NOT_ALLOWED;
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 250, "Main St"), CHS_E_NOT_ALLOWED);
  g_fk[0].rc_guidance = 0;
  /* a claim for what the car cannot do */
  CHECK_EQ(cl_claim(&a, 0, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE), CHS_E_UNSUPPORTED); /* no cluster here */
  CHECK_EQ(cl_claim(&a, 9, 0, 1), CHS_E_ARG);
  CHECK_EQ(cl_claim(&a, 1, 0, 0), CHS_E_ARG);
  g_fk[0].caps.display[1].area[CHS_AREA_MAP].allowed = 0;
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP), CHS_E_NOT_ALLOWED);
  /* content for an area never claimed */
  {
    struct chs_drawing dr;
    dr_make(&dr, 1, 4);
    CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_E_NO_CLAIM);
    /* a claim for guidance data only does not take a drawing either */
    CHECK_EQ(cl_draw(&a, 1, CHS_AREA_GUIDANCE, &dr, 0), CHS_E_NO_CLAIM);
  }
  /* guidance inactive clears the picture */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_INACTIVE, 0, ""), CHS_OK);
  CHECK_EQ(fk_count("0:clear d=1 a=0"), 1);
  CHECK_EQ(strcmp(owner(&a, 1, 0), ""), 0);
  /* off_<app> */
  CHECK_EQ(cl_pref_set(&a, "off_a", "1"), CHS_OK);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE), CHS_E_OFF);
  cl_close(&a);
  teardown();
}

/* guidance is fresh for CHS_GUIDANCE_FRESH_MS after its last call (the same state again counts), then the area goes on */
static void t_guidance_fresh(void)
{
  struct client a, b;
  struct chs_m_event e;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  cl_open(&b, "b");
  CHECK(cl_hello(&a, "a"));
  CHECK(cl_hello(&b, "b"));
  keepalive(&a);
  keepalive(&b);
  CHECK_EQ(cl_pref_set(&a, "order_hud_guidance", "a b"), CHS_OK);
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_claim(&b, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  step_ms(8000);
  CHECK_EQ(cl_guidance(&b, CHS_NAV_ACTIVE, 400, "B"), CHS_OK); /* b waits behind a */
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  step_ms(1900); /* a's call is 9.9 s old */
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  CHECK_EQ(fk_count("road=B"), 0);
  step_ms(200); /* 10.1 s: gone, b takes the area */
  CHECK(cl_take_event(&a, CHS_EV_PREEMPTED, &e)); /* before owner(): that clears the queue */
  CHECK_EQ(strcmp(e.ev.app, "b"), 0);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "b"), 0);
  CHECK_EQ(fk_count("road=B"), 1);
  CHECK_EQ(fk_count("clear"), 0); /* b's picture replaces a's */
  /* a calls again with the same state: fresh again, first in the order */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
  CHECK(cl_has_event(&a, CHS_EV_RESUMED));
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  /* the same state repeated every 3 s keeps it, b's own time runs out meanwhile */
  {
    int i;
    for (i = 0; i < 5; i++) {
      step_ms(3000);
      CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
    }
    CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  }
  /* nobody calls any more: after 10 s the area is cleared the normal way, once */
  step_ms(9900);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  CHECK_EQ(fk_count("clear d=1 a=0"), 0);
  step_ms(200);
  CHECK_EQ(strcmp(owner(&a, 1, 0), ""), 0);
  CHECK_EQ(fk_count("clear d=1 a=0"), 1);
  step_ms(5000);
  CHECK_EQ(fk_count("clear d=1 a=0"), 1);
  /* a new call brings it back and draws it again */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  CHECK(last_index("show_guidance d=1 dist=500 road=A") > last_index("clear d=1 a=0"));
  /* INACTIVE ends it at once */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_INACTIVE, 0, ""), CHS_OK);
  CHECK_EQ(strcmp(owner(&a, 1, 0), ""), 0);
  cl_close(&a); cl_close(&b);
  teardown();
}

/* road "" shows now_road in its place, for every back end */
static void t_road_fallback(void)
{
  struct client a;
  struct chs_guidance g;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE;
  g.distance_m = 120;
  snprintf(g.now_road, sizeof g.now_road, "Elm Road");
  CHECK_EQ(cl_ack(&a, CHS_M_GUIDANCE, &g, sizeof g), CHS_OK);
  CHECK_EQ(fk_count("show_guidance d=1 dist=120 road=Elm Road"), 1);
  snprintf(g.road, sizeof g.road, "Oak Street"); /* a road after the maneuver wins */
  g.distance_m = 100;
  CHECK_EQ(cl_ack(&a, CHS_M_GUIDANCE, &g, sizeof g), CHS_OK);
  CHECK_EQ(fk_count("show_guidance d=1 dist=100 road=Oak Street"), 1);
  g.road[0] = 0;
  g.now_road[0] = 0; /* both empty: stays empty */
  g.distance_m = 90;
  CHECK_EQ(cl_ack(&a, CHS_M_GUIDANCE, &g, sizeof g), CHS_OK);
  CHECK_EQ(fk_count("show_guidance d=1 dist=90 road=\n"), 0);
  CHECK(last_index("show_guidance d=1 dist=90 road=") >= 0);
  cl_close(&a);
  teardown();
}

/* video is fresh for CHS_VIDEO_FRESH_MS after its last unit */
static void t_video_fresh(void)
{
  struct client a;
  uint8_t data[100];
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_VIDEO), CHS_OK);
  memset(data, 7, sizeof data);
  {
    struct chs_m_video v;
    memset(&v, 0, sizeof v);
    v.display = 1; v.area = CHS_AREA_MAP; v.codec = CHS_CODEC_H264_ANNEXB; v.flags = CHS_VID_KEYFRAME;
    v.w = 400; v.h = 200; v.frame = 1; v.bytes = 100;
    shm_put(&a, 1, 2, 1, data, 100);
    CHECK_EQ(cl_ack(&a, CHS_M_VIDEO, &v, sizeof v), CHS_OK);
    CHECK_EQ(fk_count("video_start"), 1);
    step_ms(1900);
    CHECK_EQ(fk_count("video_stop"), 0);
    CHECK_EQ(strcmp(owner(&a, 1, 2), "a"), 0);
    step_ms(200); /* 2.1 s without a unit */
    CHECK_EQ(fk_count("video_stop d=1 a=2"), 1);
    CHECK_EQ(strcmp(owner(&a, 1, 2), ""), 0);
    /* a new unit starts the stream again */
    v.frame = 2;
    shm_put(&a, 1, 2, 2, data, 100);
    CHECK_EQ(cl_ack(&a, CHS_M_VIDEO, &v, sizeof v), CHS_OK);
    CHECK_EQ(fk_count("video_start"), 2);
    CHECK_EQ(strcmp(owner(&a, 1, 2), "a"), 0);
    /* units every second keep it */
    {
      int i;
      for (i = 0; i < 4; i++) {
        step_ms(1000);
        v.frame = (uint32_t)(3 + i);
        v.flags = 0;
        shm_put(&a, 1, 2, v.frame, data, 100);
        CHECK_EQ(cl_ack(&a, CHS_M_VIDEO, &v, sizeof v), CHS_OK);
      }
      CHECK_EQ(fk_count("video_stop"), 1);
      CHECK_EQ(strcmp(owner(&a, 1, 2), "a"), 0);
    }
  }
  cl_close(&a);
  teardown();
}

static void t_preempt(void)
{
  struct client a, b;
  struct chs_m_event e;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  cl_open(&b, "b");
  CHECK(cl_hello(&a, "a"));
  CHECK(cl_hello(&b, "b"));
  CHECK_EQ(cl_pref_set(&a, "order_hud_guidance", "b a"), CHS_OK);
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
  CHECK(cl_has_event(&a, CHS_EV_OWNED));
  CHECK_EQ(cl_claim(&b, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_guidance(&b, CHS_NAV_ACTIVE, 400, "B"), CHS_OK);
  CHECK(cl_take_event(&a, CHS_EV_PREEMPTED, &e));
  CHECK_EQ(strcmp(e.ev.app, "b"), 0);
  CHECK_EQ(e.ev.area, CHS_AREA_GUIDANCE);
  CHECK(cl_has_event(&b, CHS_EV_OWNED));
  CHECK(last_index("show_guidance d=1 dist=400 road=B") >= 0);
  CHECK_EQ(fk_count("clear"), 0); /* the new owner overwrites, nothing is cleared in between */
  /* a's updates are kept but not drawn */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 450, "A"), CHS_OK);
  CHECK_EQ(fk_count("road=A"), 1);
  /* b lets go: a is shown again with its latest */
  CHECK_EQ(release(&b, 1, 0), CHS_OK);
  CHECK(cl_has_event(&a, CHS_EV_RESUMED));
  CHECK(last_index("show_guidance d=1 dist=450 road=A") > last_index("road=B"));
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  /* BYE releases at once */
  {
    struct chs_m_where none;
    memset(&none, 0, sizeof none);
    cl_send(&a, CHS_M_BYE, 0, 0);
    CHECK_EQ(fk_count("clear d=1 a=0"), 1);
  }
  cl_close(&a); cl_close(&b);
  teardown();
}

static void t_lease(void)
{
  struct client a, b;
  struct chs_m_ack ack;
  int n;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
  step_ms(2900);
  CHECK_EQ(fk_count("clear"), 0);
  step_ms(200); /* 3.1 s without a datagram */
  CHECK_EQ(fk_count("0:clear d=1 a=0"), 1);
  /* every late datagram of the dead session is told NOSVC and changes nothing */
  n = g_nlog;
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 100, "late"), CHS_E_NOSVC);
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_E_NOSVC);
  CHECK_EQ(release(&a, 1, 0), CHS_E_NOSVC);
  CHECK_EQ(cl_ack(&a, CHS_M_BEAT, 0, 0), CHS_E_NOSVC);
  cl_send(&a, CHS_M_BYE, 0, 0);
  CHECK(cl_take_ack(&a, &ack));
  CHECK_EQ(ack.code, CHS_E_NOSVC);
  CHECK_EQ(g_nlog, n);
  /* a late message of the former owner never clears the new owner's picture */
  cl_open(&b, "b");
  CHECK(cl_hello(&b, "b"));
  CHECK_EQ(cl_claim(&b, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_guidance(&b, CHS_NAV_ACTIVE, 90, "B"), CHS_OK);
  n = g_nlog;
  CHECK_EQ(release(&a, 1, 0), CHS_E_NOSVC);
  CHECK_EQ(g_nlog, n);
  CHECK_EQ(strcmp(owner(&b, 1, 0), "b"), 0);
  cl_close(&a); cl_close(&b);
  teardown();
}

static void t_pid_gone(void)
{
  struct client a;
  struct chs_m_hello h;
  struct msg m;
  pid_t child = fork();
  int st;
  if (child == 0) _exit(0);
  waitpid(child, &st, 0);
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  memset(&h, 0, sizeof h);
  strcpy(h.app, "a");
  h.abi = CHS_ABI;
  h.pid = (uint32_t)child;
  cl_send_as(&a, 0, CHS_M_HELLO, &h, sizeof h);
  CHECK(cl_take(&a, CHS_M_WELCOME, &m));
  a.session = m.h.session;
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
  step_ms(1200); /* well inside the lease, but the process is gone */
  CHECK_EQ(fk_count("0:clear d=1 a=0"), 1);
  cl_close(&a);
  teardown();
}

static void t_factory(void)
{
  struct client a;
  struct chs_m_event e;
  int mark, f, s;
  setup();
  g_fk[1].present = 1;
  fk_display_all(1, CHS_DISPLAY_CLUSTER); /* back end 1 serves the cluster, back end 0 the HUD */
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_claim(&a, 0, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
  CHECK_EQ(fk_count("0:show_guidance d=1"), 1); /* routed by the caps: HUD to back end 0 ... */
  CHECK_EQ(fk_count("1:show_guidance d=0"), 1); /* ... cluster to back end 1 */
  cl_clear(&a);
  /* BMW's navigation takes the HUD */
  g_fk[0].factory[1] = 1;
  mark = g_nlog;
  step_ms(100);
  CHECK(cl_take_event(&a, CHS_EV_FACTORY, &e));
  CHECK_EQ(e.ev.display, CHS_DISPLAY_HUD);
  CHECK_EQ(e.ev.detail, 1);
  CHECK(cl_has_event(&a, CHS_EV_CAPS_CHANGED)); /* the factory flag is part of the caps */
  CHECK_EQ(strcmp(owner(&a, 1, 0), ""), 0);
  /* while it holds the display: not one call for it, however much happens */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 400, "A2"), CHS_OK);
  CHECK_EQ(cl_claim(&a, 1, 1, CHS_KIND_DRAWING), CHS_OK);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 300, "A3"), CHS_OK);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_INACTIVE, 0, ""), CHS_OK); /* even its own end of route: no clear */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 200, "A4"), CHS_OK);
  step_ms(5000);
  for (s = mark; s < g_nlog; s++) { /* only the cluster (back end 1) may be touched */
    CHECK(strstr(g_log[s], "d=1") == 0);
  }
  CHECK_EQ(fk_count_from(mark, "forget"), 0);
  CHECK(fk_count_from(mark, "1:show_guidance d=0") >= 1); /* the cluster went on */
  /* released: forget, then everything drawn again with the latest content */
  g_fk[0].factory[1] = 0;
  mark = g_nlog;
  step_ms(100);
  f = fk_find_from(mark, "0:forget d=1");
  s = fk_find_from(mark, "0:show_guidance d=1 dist=200 road=A4");
  CHECK(f >= 0);
  CHECK(s > f);
  CHECK_EQ(fk_count_from(mark, "forget d=0"), 0);
  CHECK(cl_take_event(&a, CHS_EV_FACTORY, &e));
  CHECK_EQ(e.ev.detail, 0);
  CHECK(cl_has_event(&a, CHS_EV_RESUMED));
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  cl_close(&a);
  teardown();
}

/* SEEN: MOST messages another process saw (the HMI plugin), with session 0 and never answered: each record to the back end's
 * seen(), at most CHS_SEEN_MAX, then its tick(). A wrong size is dropped, an unknown session gets NOSVC as for any request. */
static void seen_dg(uint8_t *dg, uint32_t session, uint8_t count, uint16_t dropped)
{
  struct chs_hdr h;
  struct chs_m_seen m;
  unsigned k;
  memset(&m, 0, sizeof m);
  m.count = count;
  m.dropped = dropped;
  for (k = 0; k < CHS_SEEN_MAX; k++) {
    struct chs_seen_rec *r = &m.rec[k];
    r->src = 0x2000;
    r->dst = 0x0101;
    r->fb = 0x82;
    r->inst = 0;
    r->op = 6;
    r->fkt = (uint16_t)(k & 1 ? 0x21D : 0x220);
    r->n = 4;
    r->full = 300;
    r->hash = 0x12345670u + k;
    r->d[0] = (uint8_t)(0x10 + k);
    r->age_ms = 20;
  }
  h.magic = CHS_MAGIC;
  h.version = CHS_WIRE_VERSION;
  h.type = CHS_M_SEEN;
  h.session = session;
  h.seq = 9;
  memcpy(dg, &h, sizeof h);
  memcpy(dg + sizeof h, &m, sizeof m);
}

static void t_seen(void)
{
  struct client p;
  uint8_t dg[sizeof(struct chs_hdr) + sizeof(struct chs_m_seen)];
  struct chs_m_ack ack;
  int mark, ticks;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&p, "hmi"); /* no HELLO: the HMI plugin never opens a session */
  mark = g_nlog;
  ticks = g_fk[0].ticks;
  seen_dg(dg, 0, 2, 0);
  cl_send_raw(&p, dg, sizeof dg);
  pump();
  cl_pump_wait(&p, 50);
  CHECK_EQ(p.nq, 0); /* not answered */
  CHECK_EQ(fk_count_from(mark, "0:seen 2000>0101 82/00 fkt 220 op 6 n 4 full 300 hash 12345670 d0 10"), 1);
  CHECK_EQ(fk_count_from(mark, "0:seen 2000>0101 82/00 fkt 21d op 6 n 4 full 300 hash 12345671 d0 11"), 1);
  CHECK_EQ(fk_count_from(mark, "0:seen "), 2);
  CHECK(g_fk[0].ticks > ticks);
  /* count above CHS_SEEN_MAX: the first 8 only */
  mark = g_nlog;
  seen_dg(dg, 0, 200, 3);
  cl_send_raw(&p, dg, sizeof dg);
  pump();
  CHECK_EQ(fk_count_from(mark, "0:seen "), CHS_SEEN_MAX);
  /* a datagram one byte short: dropped */
  mark = g_nlog;
  seen_dg(dg, 0, 2, 0);
  cl_send_raw(&p, dg, sizeof dg - 1);
  pump();
  CHECK_EQ(fk_count_from(mark, "0:seen "), 0);
  /* a session that does not exist: NOSVC, nothing passed on */
  mark = g_nlog;
  cl_clear(&p);
  seen_dg(dg, 0x7777, 2, 0);
  cl_send_raw(&p, dg, sizeof dg);
  pump();
  cl_pump_wait(&p, 50);
  CHECK(cl_take_ack(&p, &ack) && ack.code == CHS_E_NOSVC);
  CHECK_EQ(fk_count_from(mark, "0:seen "), 0);
  cl_close(&p);
  teardown();
}

/* steps the clock and repeats the guidance of g_ca (state g_ga) and g_cb every 2 s, like an app that is still talking */
static struct chs_guidance g_ga;
static struct client *g_ca, *g_cb;
static void step_g(int ms)
{
  while (ms > 0) {
    int dt = ms > 2000 ? 2000 : ms;
    step_ms(dt);
    ms -= dt;
    if (g_ca) cl_ack(g_ca, CHS_M_GUIDANCE, &g_ga, sizeof g_ga);
    if (g_cb) cl_guidance(g_cb, CHS_NAV_ACTIVE, 900, "B");
  }
}

static void t_urgency(void)
{
  struct client a, b;
  struct chs_m_where bad;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  cl_open(&b, "b");
  CHECK(cl_hello(&a, "a"));
  CHECK(cl_hello(&b, "b"));
  keepalive(&a);
  keepalive(&b);
  CHECK_EQ(cl_pref_set(&a, "order_hud_guidance", "b a"), CHS_OK);
  cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE);
  cl_claim(&b, 1, 0, CHS_KIND_GUIDANCE);
  cl_guidance(&a, CHS_NAV_ACTIVE, 900, "A");
  cl_guidance(&b, CHS_NAV_ACTIVE, 900, "B");
  g_ca = &a; /* both keep repeating their state: guidance counts for 10 s after the last call */
  g_cb = &b;
  memset(&g_ga, 0, sizeof g_ga);
  g_ga.state = CHS_NAV_ACTIVE;
  g_ga.maneuver = CHS_MAN_TURN;
  g_ga.direction = CHS_DIR_LEFT;
  g_ga.distance_m = 900;
  strcpy(g_ga.road, "A");
  CHECK_EQ(strcmp(owner(&a, 1, 0), "b"), 0);
  /* a lifts itself for 20 s: cut to 15 */
  CHECK_EQ(urgent(&a, 1, 0, CHS_URGENT_HIGH, 20000), CHS_OK);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  CHECK_EQ(claim_of("a", 1, 0)->urgent, CHS_URGENT_HIGH);
  step_g(14000);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  step_g(1500);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "b"), 0);
  CHECK_EQ(claim_of("a", 1, 0)->urgent, 0);
  /* cool-down of the same length: asking again does nothing */
  CHECK_EQ(urgent(&a, 1, 0, CHS_URGENT_HIGH, 2000), CHS_OK);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "b"), 0);
  step_g(10000);
  CHECK_EQ(urgent(&a, 1, 0, CHS_URGENT_HIGH, 2000), CHS_OK);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "b"), 0);
  step_g(5000); /* more than 15 s since the cut */
  CHECK_EQ(urgent(&a, 1, 0, CHS_URGENT_HIGH, 2000), CHS_OK);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "a"), 0);
  step_g(2500);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "b"), 0);
  /* the urgent field of the guidance itself, within the same limits */
  step_g(5000);
  {
    struct chs_guidance g;
    memset(&g, 0, sizeof g);
    g.state = CHS_NAV_ACTIVE;
    g.urgent = CHS_URGENT_CRITICAL;
    g.distance_m = 800;
    strcpy(g.road, "A!");
    CHECK_EQ(cl_ack(&a, CHS_M_GUIDANCE, &g, sizeof g), CHS_OK);
    g_ga = g;
  }
  CHECK_EQ(claim_of("a", 1, 0)->urgent, CHS_URGENT_CRITICAL);
  step_g(16000);
  CHECK_EQ(claim_of("a", 1, 0)->urgent, 0);
  /* urgent_off_<app> removes it */
  CHECK_EQ(cl_pref_set(&a, "urgent_off_a", "1"), CHS_OK);
  step_g(16000);
  CHECK_EQ(urgent(&a, 1, 0, CHS_URGENT_HIGH, 2000), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->urgent, 0);
  CHECK_EQ(strcmp(owner(&a, 1, 0), "b"), 0);
  /* bad arguments */
  memset(&bad, 0, sizeof bad);
  bad.display = 1;
  bad.level = 9;
  CHECK_EQ(cl_ack(&a, CHS_M_URGENT, &bad, sizeof bad), CHS_E_ARG);
  bad.level = 1;
  bad.area = CHS_AREA_MAP; /* never claimed */
  CHECK_EQ(cl_ack(&a, CHS_M_URGENT, &bad, sizeof bad), CHS_E_NO_CLAIM);
  cl_close(&a); cl_close(&b);
  teardown();
}

static void t_near(void)
{
  struct client a;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE);
  cl_guidance(&a, CHS_NAV_ACTIVE, 250, "A");
  CHECK_EQ(claim_of("a", 1, 0)->near, 0);
  CHECK_EQ(claim_of("a", 1, 0)->fresh, CHS_KIND_GUIDANCE);
  cl_guidance(&a, CHS_NAV_ACTIVE, 150, "A");
  CHECK_EQ(claim_of("a", 1, 0)->near, 1); /* profile: 20 x 10 m */
  cl_guidance(&a, CHS_NAV_INACTIVE, 150, "A");
  CHECK_EQ(claim_of("a", 1, 0)->near, 0);
  CHECK_EQ(claim_of("a", 1, 0)->fresh, 0);
  cl_close(&a);
  teardown();
}

static void t_navi_here(void)
{
  struct client a;
  setup();
  /* back end 0 answers navi_here: its answer fills the arbiter's env, whatever "available" says */
  fk_display_all(0, CHS_DISPLAY_HUD);
  g_fk[0].caps.display[CHS_DISPLAY_HUD].either_or = 1;
  g_fk[0].navi[CHS_DISPLAY_HUD] = 0;
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  step_ms(100);
  CHECK_EQ(g_aenv.display[1].either_or, 1);
  CHECK_EQ(g_aenv.display[1].navi_here, 0);
  g_fk[0].navi[CHS_DISPLAY_HUD] = 1;
  step_ms(100);
  CHECK_EQ(g_aenv.display[1].navi_here, 1);
  /* a display that is not either-or is always "here" and the back end is not asked */
  g_fk[0].caps.display[CHS_DISPLAY_HUD].either_or = 0;
  g_fk[0].navi[CHS_DISPLAY_HUD] = 0;
  step_ms(100);
  CHECK_EQ(g_aenv.display[1].navi_here, 1);
  cl_close(&a);
  teardown();

  /* a back end without navi_here (back end 1): the old reading, guidance available here = the car points it here */
  setup();
  g_fk[0].present = 0;
  g_fk[1].present = 1;
  fk_display_all(1, CHS_DISPLAY_HUD);
  g_fk[1].caps.display[CHS_DISPLAY_HUD].either_or = 1;
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  step_ms(100);
  CHECK_EQ(g_aenv.display[1].navi_here, 1);
  g_fk[1].caps.display[CHS_DISPLAY_HUD].area[CHS_AREA_GUIDANCE].available = 0;
  step_ms(100);
  CHECK_EQ(g_aenv.display[1].navi_here, 0);
  cl_close(&a);
  teardown();
}

/* ---- drawings: DRAW takes the app's picture, checks it against the area's limits, shows it to the owner only ----------------- */

static void t_drawing(void)
{
  struct client a;
  struct chs_drawing dr;
  struct chs_m_ack ack;
  struct chs_m_event e;
  int n0;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_SIDE, CHS_KIND_DRAWING), CHS_OK);
  CHECK_EQ(fk_count("show_drawing"), 0); /* a claim without content shows nothing */

  /* accepted, shown to the owner, the file is marked taken */
  dr_make(&dr, 2, 6);
  dr_text(&dr, CHS_TEXT_LINE1, "Oil 95");
  dr_text(&dr, CHS_TEXT_LINE2, "Boost 1.2");
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_OK);
  CHECK_EQ(fk_count("0:show_drawing d=1 a=1 polys=2 pts=12 bar=255 urgent=0 texts=3=Oil 95,4=Boost 1.2"), 1);
  CHECK(cl_take_event(&a, CHS_EV_OWNED, &e));
  CHECK_EQ(e.ev.area, CHS_AREA_SIDE);
  CHECK_EQ(e.ev.detail, CHS_KIND_DRAWING);
  CHECK_EQ(strcmp(owner(&a, 1, 1), "a"), 0);
  CHECK_EQ(shm_taken_draw(&a, 1, 1), 1u);
  CHECK(claim_of("a", 1, 1)->fresh & CHS_KIND_DRAWING);

  /* the same again is free, a change is drawn, nothing is cleared between */
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_OK);
  CHECK_EQ(fk_count("show_drawing"), 1);
  dr.text[0].text[0] = 'X';
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_OK);
  CHECK_EQ(fk_count("show_drawing"), 2);
  CHECK_EQ(fk_count("clear"), 0);
  CHECK_EQ(shm_taken_draw(&a, 1, 1), 3u);

  /* a drawing stays until replaced: no staleness, however long the app is quiet */
  step_ms(30000);
  CHECK_EQ(fk_count("clear"), 0);
  CHECK_EQ(strcmp(owner(&a, 1, 1), "a"), 0);

  /* refused with the limit in the ACK, and the shown drawing stays as it was */
  n0 = fk_count("show_drawing");
  dr_make(&dr, FK_POLYS + 1, 4);
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, &ack), CHS_E_TOO_BIG);
  CHECK_EQ(ack.limit.what, CHS_LIM_POLYS);
  CHECK_EQ(ack.limit.limit, FK_POLYS);
  CHECK_EQ(ack.limit.asked, FK_POLYS + 1);
  dr_make(&dr, 1, 4);
  dr.pt[2].x = 300; /* outside the 101 x 60 picture */
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, &ack), CHS_E_TOO_BIG);
  CHECK_EQ(ack.limit.what, CHS_LIM_X);
  dr_make(&dr, 1, 4);
  dr_text(&dr, CHS_TEXT_ROAD, "no such line in SIDE"); /* the area has LINE1 and LINE2 */
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, &ack), CHS_E_UNSUPPORTED);
  CHECK_EQ(ack.limit.what, CHS_LIM_TEXT);
  CHECK_EQ(ack.limit.asked, CHS_TEXT_ROAD);
  CHECK_EQ(fk_count("show_drawing"), n0);
  CHECK_EQ(fk_count("clear"), 0);
  CHECK_EQ(strcmp(owner(&a, 1, 1), "a"), 0);

  /* an empty line the area lacks is ignored, a bar value where the unit shows none is refused */
  dr_make(&dr, 1, 4);
  dr_text(&dr, CHS_TEXT_ROAD, "");
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, &ack), CHS_OK);
  CHECK_EQ(fk_count("show_drawing"), n0 + 1);
  dr_make(&dr, 1, 4);
  dr.bar = 100; /* SIDE has no bar */
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, &ack), CHS_E_UNSUPPORTED);
  CHECK_EQ(fk_count("show_drawing"), n0 + 1);
  /* an area of text lines only (0 x 0): polygons are refused with limit POLYS = 0, texts go through */
  g_fk_textonly = 1;
  dr_make(&dr, 1, 4);
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, &ack), CHS_E_UNSUPPORTED);
  CHECK_EQ(ack.limit.what, CHS_LIM_POLYS);
  CHECK_EQ(ack.limit.limit, 0);
  CHECK_EQ(ack.limit.asked, 1);
  memset(&dr, 0, sizeof dr);
  dr.bar = CHS_DRAW_NO_BAR;
  dr_text(&dr, CHS_TEXT_LINE1, "Oil 95");
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, &ack), CHS_OK);
  CHECK_EQ(fk_count("show_drawing"), n0 + 2);
  g_fk_textonly = 0;
  n0 += 2;

  /* malformed: a polygon reaching past the points, a wrong size, a torn-down session's frame */
  dr_make(&dr, 1, 4);
  dr.poly[0].n = 40;
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_E_ARG);
  dr_make(&dr, 1, 4);
  dr.n_text = 9;
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_E_ARG);
  dr_make(&dr, 1, 4);
  dr.poly[0].tone = 7;
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_E_ARG);
  {
    struct chs_m_draw m;
    dr_make(&dr, 1, 4);
    shm_put_draw(&a, 1, 1, 50, &dr);
    memset(&m, 0, sizeof m);
    m.display = 1; m.area = 1; m.frame = 50; m.bytes = sizeof dr - 4; /* not the size of a drawing */
    CHECK_EQ(cl_ack(&a, CHS_M_DRAW, &m, sizeof m), CHS_E_ARG);
    m.bytes = sizeof dr;
    m.frame = 49; /* the file holds frame 50: a newer drawing is on its way, this message is answered OK and ignored */
    CHECK_EQ(cl_ack(&a, CHS_M_DRAW, &m, sizeof m), CHS_OK);
    CHECK_EQ(fk_count("show_drawing"), n0);
    m.display = 5; /* no such display */
    CHECK_EQ(cl_ack(&a, CHS_M_DRAW, &m, sizeof m), CHS_E_ARG);
  }

  /* the back end's own refusal comes back in the ACK with its limit, and says nothing is shown */
  g_fk[0].rc_drawing = CHS_E_TOO_BIG;
  g_fk[0].lim_drawing.what = CHS_LIM_POINTS;
  g_fk[0].lim_drawing.limit = 3;
  g_fk[0].lim_drawing.asked = 4;
  dr_make(&dr, 1, 4);
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, &ack), CHS_E_TOO_BIG);
  CHECK_EQ(ack.limit.what, CHS_LIM_POINTS);
  CHECK_EQ(ack.limit.limit, 3);
  g_fk[0].rc_drawing = 0;

  /* removing takes it down at once */
  CHECK_EQ(cl_draw_remove(&a, 1, CHS_AREA_SIDE), CHS_OK);
  CHECK_EQ(fk_count("0:clear d=1 a=1"), 1);
  CHECK_EQ(strcmp(owner(&a, 1, 1), ""), 0);
  CHECK_EQ(claim_of("a", 1, 1)->fresh, 0);
  /* and a drawing sent again is shown again */
  dr_make(&dr, 1, 4);
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_OK);
  CHECK_EQ(strcmp(owner(&a, 1, 1), "a"), 0);
  /* releasing the area drops it, a later claim starts empty */
  CHECK_EQ(release(&a, 1, 1), CHS_OK);
  CHECK_EQ(fk_count("0:clear d=1 a=1"), 2);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_SIDE, CHS_KIND_DRAWING), CHS_OK);
  step_ms(100);
  CHECK_EQ(strcmp(owner(&a, 1, 1), ""), 0);
  cl_close(&a);
  teardown();
}

/* the owner's drawing is shown, the others' are kept; a new owner's stored drawing is shown at once; urgency from the drawing */
static void t_drawing_owners(void)
{
  struct client a, b;
  struct chs_drawing da, db;
  struct chs_m_event e;
  int mark;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  cl_open(&b, "b");
  CHECK(cl_hello(&a, "a"));
  CHECK(cl_hello(&b, "b"));
  keepalive(&a);
  keepalive(&b);
  CHECK_EQ(cl_pref_set(&a, "order_hud_side", "a b"), CHS_OK);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_SIDE, CHS_KIND_DRAWING), CHS_OK);
  CHECK_EQ(cl_claim(&b, 1, CHS_AREA_SIDE, CHS_KIND_DRAWING), CHS_OK);
  dr_make(&da, 1, 4);
  dr_text(&da, CHS_TEXT_LINE1, "from A");
  dr_make(&db, 2, 4);
  dr_text(&db, CHS_TEXT_LINE1, "from B");
  CHECK_EQ(cl_draw(&b, 1, CHS_AREA_SIDE, &db, 0), CHS_OK); /* b is alone: shown */
  CHECK_EQ(fk_count("texts=3=from B"), 1);
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &da, 0), CHS_OK); /* a is first in the order: takes the area */
  CHECK_EQ(fk_count("texts=3=from A"), 1);
  CHECK(cl_take_event(&b, CHS_EV_PREEMPTED, &e));
  CHECK_EQ(strcmp(e.ev.app, "a"), 0);
  CHECK_EQ(fk_count("clear"), 0); /* a's drawing replaces b's */
  /* b sends again while it is not shown: kept, not drawn */
  dr_text(&db, CHS_TEXT_LINE2, "more");
  CHECK_EQ(cl_draw(&b, 1, CHS_AREA_SIDE, &db, 0), CHS_OK);
  CHECK_EQ(fk_count("from B"), 1);
  CHECK_EQ(fk_count("more"), 0);
  /* a takes its drawing down: b's latest one is shown */
  CHECK_EQ(cl_draw_remove(&a, 1, CHS_AREA_SIDE), CHS_OK);
  CHECK_EQ(fk_count("texts=3=from B,4=more"), 1);
  CHECK(cl_has_event(&b, CHS_EV_RESUMED));
  CHECK_EQ(strcmp(owner(&b, 1, 1), "b"), 0);
  /* a's drawing with urgent HIGH lifts it over the order, as the guidance field would; the drawing's own file says so */
  da.urgent = CHS_URGENT_HIGH;
  dr_make(&db, 1, 4);
  dr_text(&db, CHS_TEXT_LINE1, "from B");
  CHECK_EQ(cl_draw(&b, 1, CHS_AREA_SIDE, &db, 0), CHS_OK);
  db.urgent = CHS_URGENT_HIGH;
  CHECK_EQ(cl_draw(&b, 1, CHS_AREA_SIDE, &db, 0), CHS_OK);
  CHECK_EQ(claim_of("b", 1, 1)->urgent, CHS_URGENT_HIGH);
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &da, 0), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 1)->urgent, CHS_URGENT_HIGH);
  CHECK_EQ(strcmp(owner(&a, 1, 1), "a"), 0); /* both lifted: the order decides */
  db.urgent = 0;
  mark = g_nlog;
  CHECK_EQ(cl_draw(&b, 1, CHS_AREA_SIDE, &db, 0), CHS_OK);
  CHECK_EQ(claim_of("b", 1, 1)->urgent, 0);
  CHECK(fk_count_from(mark, "from A") == 0); /* the owner's picture was not redrawn */
  /* the lease: when b's session is lost its drawing goes with it */
  step_ms(1000);
  cl_close(&a);
  step_ms(4000); /* a is silent for 3 s: dropped, its area goes to b */
  CHECK_EQ(strcmp(owner(&b, 1, 1), "b"), 0);
  CHECK(fk_count_from(mark, "texts=3=from B") >= 1);
  cl_close(&b);
  teardown();
}

/* one goes out, one waits: while the back end is busy a new drawing waits, the newest replaces it, then it goes out */
static void t_drawing_busy(void)
{
  struct client a;
  struct chs_drawing dr;
  int n0;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_SIDE, CHS_KIND_DRAWING), CHS_OK);
  dr_make(&dr, 1, 4);
  dr_text(&dr, CHS_TEXT_LINE1, "one");
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_OK);
  CHECK_EQ(fk_count("texts=3=one"), 1);
  g_fk[0].busy = 1; /* "one" is still going out */
  n0 = fk_count("show_drawing");
  strcpy(dr.text[0].text, "two");
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_OK); /* accepted: it waits */
  strcpy(dr.text[0].text, "three");
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_SIDE, &dr, 0), CHS_OK); /* replaces the waiting one */
  step_ms(200);
  CHECK_EQ(fk_count("show_drawing"), n0);
  g_fk[0].busy = 0;
  step_ms(100);
  CHECK_EQ(fk_count("texts=3=two"), 0);
  CHECK_EQ(fk_count("texts=3=three"), 1);
  CHECK_EQ(fk_count("show_drawing"), n0 + 1);
  step_ms(500); /* and it is not sent again */
  CHECK_EQ(fk_count("show_drawing"), n0 + 1);
  cl_close(&a);
  teardown();
}

/* guidance data needs no claim and only ranks; a near turn lifts the session's GUIDANCE claim whatever kind it shows there */
static void t_guidance_data_only(void)
{
  struct client a, b;
  struct chs_drawing dr;
  struct chs_m_event e;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  cl_open(&b, "b");
  CHECK(cl_hello(&a, "a"));
  CHECK(cl_hello(&b, "b"));
  keepalive(&a);
  keepalive(&b);
  /* no claim at all: accepted, nothing shown, nothing owned */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 150, "A"), CHS_OK);
  CHECK_EQ(fk_count("show_guidance"), 0);
  CHECK_EQ(strcmp(owner(&a, 1, 0), ""), 0);
  /* a claim for a drawing: the near turn (profile: 200 m) counts for it, though the drawing is what is shown */
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_GUIDANCE, CHS_KIND_DRAWING), CHS_OK);
  CHECK_EQ(cl_claim(&b, 1, CHS_AREA_GUIDANCE, CHS_KIND_DRAWING), CHS_OK);
  CHECK_EQ(cl_pref_set(&a, "order_hud_guidance", "b a"), CHS_OK);
  dr_make(&dr, 1, 4);
  dr_text(&dr, CHS_TEXT_ROAD, "A road");
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_GUIDANCE, &dr, 0), CHS_OK);
  dr_text(&dr, CHS_TEXT_DISTANCE, "x");
  strcpy(dr.text[0].text, "B road");
  CHECK_EQ(cl_draw(&b, 1, CHS_AREA_GUIDANCE, &dr, 0), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->fresh, CHS_KIND_DRAWING);
  CHECK_EQ(claim_of("a", 1, 0)->near, 1);
  CHECK_EQ(claim_of("b", 1, 0)->near, 0);
  CHECK_EQ(fk_count("show_guidance"), 0); /* never drawn on a unit that takes drawings */
  /* the data ages out after CHS_GUIDANCE_FRESH_MS: no longer near, the drawing itself stays */
  step_ms(CHS_GUIDANCE_FRESH_MS + 500);
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_GUIDANCE, &dr, 0), CHS_OK); /* an update refreshes the claims list */
  CHECK_EQ(claim_of("a", 1, 0)->near, 0);
  CHECK_EQ(claim_of("a", 1, 0)->fresh, CHS_KIND_DRAWING);
  /* inactive guidance data ends the near state at once too */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 100, "A"), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->near, 1);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_INACTIVE, 100, "A"), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->near, 0);
  /* the drawing's own urgent field lifts like the guidance one */
  dr.urgent = CHS_URGENT_CRITICAL;
  CHECK_EQ(cl_draw(&a, 1, CHS_AREA_GUIDANCE, &dr, 0), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->urgent, CHS_URGENT_CRITICAL);
  (void)e;
  cl_close(&a);
  cl_close(&b);
  teardown();
}

/* a back end that cannot show a kind is never offered it: no show_guidance -> no GUIDANCE, no show_drawing -> no DRAWING */
static void t_kinds_masked(void)
{
  struct client a;
  struct chs_drawing dr;
  setup();
  g_fk[0].present = 0;
  g_fk[2].present = 1; /* takes drawings only, whatever its caps say */
  fk_display_all(2, CHS_DISPLAY_HUD);
  g_fk[3].present = 1; /* takes guidance data only */
  fk_display_all(3, CHS_DISPLAY_CLUSTER);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE), CHS_E_UNSUPPORTED);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_GUIDANCE, CHS_KIND_DRAWING), CHS_OK);
  CHECK_EQ(cl_claim(&a, 0, CHS_AREA_GUIDANCE, CHS_KIND_DRAWING), CHS_E_UNSUPPORTED);
  CHECK_EQ(cl_claim(&a, 0, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE), CHS_OK);
  {
    struct msg m;
    struct chs_caps caps;
    cl_clear(&a);
    cl_send_as(&a, 0, CHS_M_CAPS_REQ, 0, 0);
    CHECK(cl_take(&a, CHS_M_CAPS, &m));
    memcpy(&caps, m.pl, sizeof caps);
    CHECK_EQ(caps.display[1].area[0].installed, CHS_KIND_BITMAP | CHS_KIND_VIDEO | CHS_KIND_DRAWING);
    CHECK_EQ(caps.display[1].area[0].available, CHS_KIND_BITMAP | CHS_KIND_VIDEO | CHS_KIND_DRAWING);
    CHECK_EQ(caps.display[0].area[0].installed, CHS_KIND_BITMAP | CHS_KIND_VIDEO | CHS_KIND_GUIDANCE);
  }
  /* guidance data to the unit that only takes drawings is only ranking data; a drawing to the other unit is refused */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 400, "R"), CHS_OK);
  CHECK_EQ(fk_count("show_guidance d=1"), 0);
  dr_make(&dr, 1, 4);
  CHECK_EQ(cl_draw(&a, 0, CHS_AREA_GUIDANCE, &dr, 0), CHS_E_NO_CLAIM);
  CHECK_EQ(cl_claim(&a, 0, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE | CHS_KIND_DRAWING), CHS_OK); /* GUIDANCE is installed there */
  CHECK_EQ(cl_draw(&a, 0, CHS_AREA_GUIDANCE, &dr, 0), CHS_E_UNSUPPORTED);
  CHECK_EQ(fk_count("show_drawing d=0"), 0);
  cl_close(&a);
  teardown();
}

static void t_bitmap(void)
{
  struct client a, b;
  struct chs_m_bitmap m;
  struct chs_m_ack ack;
  struct msg raw;
  uint32_t px[8] = {0xaabbccdd, 1, 2, 3, 4, 5, 6, 7};
  int n;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  cl_open(&b, "b");
  CHECK(cl_hello(&a, "a"));
  CHECK(cl_hello(&b, "b"));
  CHECK_EQ(cl_pref_set(&a, "order_hud_map", "a b"), CHS_OK);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP), CHS_OK);
  memset(&m, 0, sizeof m);
  m.display = 1;
  m.area = CHS_AREA_MAP;
  m.format = CHS_PIX_ARGB8888;
  m.x = 3;
  m.y = -5;
  m.w = 4;
  m.h = 2;
  m.frame = 1;
  m.bytes = 32;
  m.colours = 64; /* the client's colour count reaches the back end */
  shm_put(&a, 1, 2, 1, px, 32);
  CHECK_EQ(shm_taken(&a, 1, 2), 0);
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 4x2 x=3 y=-5 px=aabbccdd fl=0 col=64"), 1);
  CHECK_EQ(shm_taken(&a, 1, 2), 1); /* the handshake: the client may write the next one */
  CHECK(cl_has_event(&a, CHS_EV_OWNED));
  /* the file already holds a newer frame than this message: wait for the newer message */
  m.frame = 5;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK);
  CHECK_EQ(fk_count("show_bitmap"), 1);
  CHECK_EQ(shm_taken(&a, 1, 2), 1);
  /* next frame */
  px[0] = 0x11223344;
  shm_put(&a, 1, 2, 2, px, 32);
  m.frame = 2;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK);
  CHECK_EQ(fk_count("px=11223344"), 1);
  CHECK_EQ(shm_taken(&a, 1, 2), 2);
  /* bad geometry and byte counts */
  m.frame = 2;
  m.bytes = 16;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_E_ARG);
  m.bytes = 32;
  m.format = 9;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_E_ARG);
  m.format = CHS_PIX_ARGB8888;
  /* a shared file with another magic number is not ours: ARG, nothing shown, the file is not taken */
  n = fk_count("show_bitmap");
  px[0] = 0x66666666;
  shm_put_magic(&a, 1, 2, 4, px, 32, 0x4D485343u);
  m.w = 4;
  m.h = 2;
  m.bytes = 32;
  m.frame = 4;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_E_ARG);
  CHECK_EQ(fk_count("show_bitmap"), n);
  CHECK_EQ(shm_taken(&a, 1, 2), 0); /* the harness wrote taken = 0 and the service left it */
  px[0] = 0x11223344;
  shm_put(&a, 1, 2, 2, px, 32); /* the right magic again: the same message layout works */
  m.frame = 2;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  /* TOO_BIG from the service: the 8 MB cap, with the limit in the ACK */
  m.w = 1024;
  m.h = 2304;
  m.bytes = 1024u * 4u * 2304u;
  cl_send(&a, CHS_M_BITMAP, &m, sizeof m);
  CHECK(cl_take(&a, CHS_M_ACK, &raw));
  memcpy(&ack, raw.pl, sizeof ack);
  CHECK_EQ(ack.code, CHS_E_TOO_BIG);
  CHECK_EQ(ack.limit.what, CHS_LIM_BYTES);
  CHECK_EQ(ack.limit.limit, 8 << 20);
  CHECK_EQ(ack.limit.asked, m.bytes);
  /* TOO_BIG from the back end passes through with its limit (the owner is shown at once) */
  m.w = 4;
  m.h = 2;
  m.bytes = 32;
  px[0] = 0x55555555;
  shm_put(&a, 1, 2, 3, px, 32);
  m.frame = 3;
  g_fk[0].rc_bitmap = CHS_E_TOO_BIG;
  memset(&g_fk[0].lim_bitmap, 0, sizeof g_fk[0].lim_bitmap);
  g_fk[0].lim_bitmap.what = CHS_LIM_WIDTH;
  g_fk[0].lim_bitmap.limit = 100;
  g_fk[0].lim_bitmap.asked = 4;
  cl_send(&a, CHS_M_BITMAP, &m, sizeof m);
  CHECK(cl_take(&a, CHS_M_ACK, &raw));
  memcpy(&ack, raw.pl, sizeof ack);
  CHECK_EQ(ack.code, CHS_E_TOO_BIG);
  CHECK_EQ(ack.limit.what, CHS_LIM_WIDTH);
  CHECK_EQ(ack.limit.limit, 100);
  g_fk[0].rc_bitmap = 0;
  /* an app that is not the owner: kept, OK, nothing drawn */
  CHECK_EQ(cl_claim(&b, 1, CHS_AREA_MAP, CHS_KIND_BITMAP), CHS_OK);
  n = fk_count("show_bitmap");
  shm_put(&b, 1, 2, 1, px, 32);
  m.frame = 1;
  CHECK_EQ(cl_ack(&b, CHS_M_BITMAP, &m, sizeof m), CHS_OK);
  CHECK_EQ(fk_count("show_bitmap"), n);
  CHECK_EQ(shm_taken(&b, 1, 2), 1); /* taken all the same */
  /* a's picture goes: b's kept one is shown */
  m.remove = 1;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  CHECK(cl_has_event(&b, CHS_EV_OWNED));
  /* never claimed */
  m.remove = 0;
  m.area = CHS_AREA_SIDE;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_E_NO_CLAIM);
  /* the session's files go with it */
  {
    char p[400];
    snprintf(p, sizeof p, "%s/clusterhud-%08x-12", g_dir, b.session);
    CHECK_EQ(access(p, F_OK), 0);
    cl_send(&b, CHS_M_BYE, 0, 0);
    CHECK(access(p, F_OK) != 0);
  }
  cl_close(&a); cl_close(&b);
  teardown();
}

/* a slow back end: while it sends one picture, the newest waits (latest wins, never more than one), BUSY is never REFUSED */
static void t_bitmap_busy(void)
{
  struct client a;
  struct chs_m_bitmap m;
  uint32_t px[8] = {0x10000001, 1, 2, 3, 4, 5, 6, 7};
  int n;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP), CHS_OK);
  memset(&m, 0, sizeof m);
  m.display = 1;
  m.area = CHS_AREA_MAP;
  m.format = CHS_PIX_ARGB8888;
  m.w = 4;
  m.h = 2;
  m.bytes = 32;
  m.frame = 1;
  shm_put(&a, 1, 2, 1, px, 32);
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK);
  CHECK_EQ(fk_count("px=10000001"), 1);
  /* the first picture is still going out */
  g_fk[0].busy = 1;
  n = fk_count("show_bitmap");
  px[0] = 0x10000002;
  shm_put(&a, 1, 2, 2, px, 32);
  m.frame = 2;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK); /* taken, waits */
  CHECK_EQ(shm_taken(&a, 1, 2), 2);
  px[0] = 0x10000003;
  shm_put(&a, 1, 2, 3, px, 32);
  m.frame = 3;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK); /* replaces the waiting one */
  CHECK_EQ(shm_taken(&a, 1, 2), 3);
  step_ms(300);
  CHECK_EQ(fk_count("show_bitmap"), n);
  g_fk[0].busy = 0;
  step_ms(100);
  CHECK_EQ(fk_count("px=10000002"), 0);
  CHECK_EQ(fk_count("px=10000003"), 1);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  step_ms(300); /* sent once */
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  /* a back end that answers BUSY from show_bitmap itself (its terminal not ready): the same, and no REFUSED */
  g_fk[0].rc_bitmap = CHS_E_BUSY;
  px[0] = 0x10000004;
  shm_put(&a, 1, 2, 4, px, 32);
  m.frame = 4;
  CHECK_EQ(cl_ack(&a, CHS_M_BITMAP, &m, sizeof m), CHS_OK);
  step_ms(300);
  CHECK(fk_count("px=10000004") >= 1); /* tried, and tried again */
  g_fk[0].rc_bitmap = 0;
  n = fk_count("px=10000004");
  step_ms(100);
  CHECK_EQ(fk_count("px=10000004"), n + 1); /* now it went out */
  step_ms(300);
  CHECK_EQ(fk_count("px=10000004"), n + 1);
  CHECK(!cl_has_event(&a, CHS_EV_REFUSED));
  cl_close(&a);
  teardown();
}

static void t_video(void)
{
  struct client a;
  struct chs_m_video v;
  uint8_t data[100];
  struct chs_m_event e;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_VIDEO), CHS_OK);
  memset(data, 7, sizeof data);
  memset(&v, 0, sizeof v);
  v.display = 1;
  v.area = CHS_AREA_MAP;
  v.codec = CHS_CODEC_H264_ANNEXB;
  v.flags = CHS_VID_KEYFRAME;
  v.w = 400;
  v.h = 200;
  v.frame = 1;
  v.bytes = 100;
  shm_put(&a, 1, 2, 1, data, 100);
  CHECK_EQ(cl_ack(&a, CHS_M_VIDEO, &v, sizeof v), CHS_OK);
  CHECK(cl_take_event(&a, CHS_EV_OWNED, &e));
  CHECK_EQ(e.ev.detail, CHS_KIND_VIDEO);
  CHECK_EQ(fk_count("0:video_start d=1 a=2 codec=1 bytes=100 b0=7"), 1);
  CHECK_EQ(shm_taken(&a, 1, 2), 1);
  data[0] = 9;
  shm_put(&a, 1, 2, 2, data, 100);
  v.frame = 2;
  v.flags = 0;
  CHECK_EQ(cl_ack(&a, CHS_M_VIDEO, &v, sizeof v), CHS_OK);
  CHECK_EQ(fk_count("0:video_push d=1 a=2 bytes=100 b0=9"), 1);
  CHECK_EQ(fk_count("video_start"), 1);
  v.flags = CHS_VID_END;
  v.bytes = 0;
  CHECK_EQ(cl_ack(&a, CHS_M_VIDEO, &v, sizeof v), CHS_OK);
  CHECK_EQ(fk_count("0:video_stop d=1 a=2"), 1);
  cl_close(&a);
  teardown();
}

static void t_caps_probe(void)
{
  struct client a, c;
  struct chs_m_event e;
  struct chs_caps caps;
  struct chs_m_where w;
  struct msg m;
  struct chs_m_probe p;
  struct chs_m_area ar;
  uint32_t gen;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  strcpy(g_fk[0].caps.family, "fake-family");
  start();
  cl_open(&a, "a");
  cl_open(&c, "c"); /* never says hello: session 0 may ask these */
  CHECK(cl_hello(&a, "a"));
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A");
  gen = generation(&c);
  CHECK(gen >= 1);
  cl_send_as(&c, 0, CHS_M_CAPS_REQ, 0, 0);
  CHECK(cl_take(&c, CHS_M_CAPS, &m));
  CHECK_EQ(m.n, (int)sizeof caps);
  memcpy(&caps, m.pl, sizeof caps);
  CHECK_EQ(caps.size, sizeof caps);
  CHECK_EQ(strcmp(caps.family, "fake-family"), 0);
  CHECK_EQ(strcmp(caps.display[1].area[0].owner, "a"), 0);
  CHECK_EQ(caps.display[1].area[0].owner_level, 1);
  CHECK_EQ(caps.display[1].area[1].owner_level, 255);
  CHECK_EQ(caps.display[0].installed, 0);
  /* a change in what the back end reports: new generation and an event for everybody */
  cl_clear(&a);
  g_fk[0].caps.display[1].area[CHS_AREA_SIDE].available = 0;
  step_ms(60);
  CHECK(cl_take_event(&a, CHS_EV_CAPS_CHANGED, &e));
  CHECK_EQ(e.ev.detail, (gen + 1) & 0xFF);
  CHECK_EQ(generation(&c), gen + 1);
  step_ms(500);
  CHECK_EQ(generation(&c), gen + 1); /* no change, no new generation */
  CHECK(g_fk[0].ticks > 3);
  /* a back end raising CHANGED is answered by asking again */
  g_fk[0].caps.night = 1;
  g_fk[0].env->changed(g_fk[0].env->core, CHS_CHG_CAPS | CHS_CHG_NIGHT);
  step_ms(60);
  CHECK_EQ(generation(&c), gen + 2);
  /* AREA_REQ */
  memset(&w, 0, sizeof w);
  w.display = 1;
  w.area = 2;
  cl_send_as(&c, 0, CHS_M_AREA_REQ, &w, sizeof w);
  CHECK(cl_take(&c, CHS_M_AREA, &m));
  memcpy(&ar, m.pl, sizeof ar);
  CHECK_EQ(ar.display, 1);
  CHECK_EQ(ar.area, 2);
  CHECK_EQ(ar.info.width, 112);
  /* PROBE_REQ: profile figures first (final 0), the measured ones when the back end has them */
  g_fk[0].probe_final = 0;
  cl_clear(&c);
  cl_send_as(&c, 0, CHS_M_PROBE_REQ, &w, sizeof w);
  CHECK(cl_take(&c, CHS_M_PROBE, &m));
  memcpy(&p, m.pl, sizeof p);
  CHECK_EQ(p.final, 0);
  CHECK_EQ(p.info.nominal.w, 100);
  CHECK(!cl_take(&c, CHS_M_PROBE, &m));
  g_fk[0].probe_measured = 1;
  g_fk[0].env->changed(g_fk[0].env->core, CHS_CHG_PROBE);
  step_ms(10);
  cl_pump(&c);
  CHECK(cl_take(&c, CHS_M_PROBE, &m));
  memcpy(&p, m.pl, sizeof p);
  CHECK_EQ(p.final, 1);
  CHECK_EQ(p.info.nominal.w, 200);
  CHECK(!cl_take(&c, CHS_M_PROBE, &m)); /* only once */
  /* a back end that knows at once: one answer, final */
  g_fk[0].probe_measured = 0;
  g_fk[0].probe_final = 1;
  cl_send_as(&c, 0, CHS_M_PROBE_REQ, &w, sizeof w);
  CHECK(cl_take(&c, CHS_M_PROBE, &m));
  memcpy(&p, m.pl, sizeof p);
  CHECK_EQ(p.final, 1);
  CHECK(!cl_take(&c, CHS_M_PROBE, &m));
  /* a probe nobody answers ends with the profile figures as the last word */
  g_fk[0].probe_final = 0;
  cl_send_as(&c, 0, CHS_M_PROBE_REQ, &w, sizeof w);
  CHECK(cl_take(&c, CHS_M_PROBE, &m));
  step_ms(10500);
  cl_pump(&c);
  CHECK(cl_take(&c, CHS_M_PROBE, &m));
  memcpy(&p, m.pl, sizeof p);
  CHECK_EQ(p.final, 1);
  cl_close(&a); cl_close(&c);
  teardown();
}

static void t_prefs_state(void)
{
  struct client c;
  struct chs_m_pref p;
  struct msg m;
  char path[400];
  FILE *f;
  struct chs_caps caps;
  char text[1024];
  size_t n;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  strcpy(g_fk[0].caps.family, "fake-family");
  start();
  cl_open(&c, "c");
  /* set, get, remove, and the key syntax */
  CHECK_EQ(cl_pref_set(&c, "order_hud_side", "b a"), CHS_OK);
  snprintf(path, sizeof path, "%s/home/prefs/order_hud_side", g_dir);
  CHECK_EQ(access(path, F_OK), 0);
  memset(&p, 0, sizeof p);
  strcpy(p.key, "order_hud_side");
  cl_send_as(&c, 0, CHS_M_PREF_GET, &p, sizeof p);
  CHECK(cl_take(&c, CHS_M_PREF, &m));
  memcpy(&p, m.pl, sizeof p);
  CHECK_EQ(strcmp(p.value, "b a"), 0);
  CHECK_EQ(strcmp(p.key, "order_hud_side"), 0);
  CHECK_EQ(cl_pref_set(&c, "order_hud_side", ""), CHS_OK);
  CHECK(access(path, F_OK) != 0);
  strcpy(p.key, "order_hud_side");
  cl_send_as(&c, 0, CHS_M_PREF_GET, &p, sizeof p);
  CHECK(cl_take(&c, CHS_M_PREF, &m));
  memcpy(&p, m.pl, sizeof p);
  CHECK_EQ(p.value[0], 0);
  CHECK_EQ(cl_pref_set(&c, "Bad", "1"), CHS_E_ARG);
  CHECK_EQ(cl_pref_set(&c, "has space", "1"), CHS_E_ARG);
  CHECK_EQ(cl_pref_set(&c, "../x", "1"), CHS_E_ARG);
  CHECK_EQ(cl_pref_set(&c, "", "1"), CHS_E_ARG);
  memset(&p, 'k', sizeof p.key); /* 32 characters: no room for the NUL */
  p.value[0] = '1';
  p.value[1] = 0;
  CHECK_EQ(cl_ack(&c, CHS_M_PREF_SET, &p, sizeof p), CHS_E_ARG);
  CHECK_EQ(cl_pref_set(&c, "k12345678901234567890123456789a", "1"), CHS_OK);     /* 31 */
  memset(&p, 0, sizeof p);
  strcpy(p.key, "No!");
  CHECK_EQ(cl_ack(&c, CHS_M_PREF_GET, &p, sizeof p), CHS_E_ARG);
  /* the order reaches the arbiter, and so do off_/urgent_off_/display switches */
  CHECK(cl_hello(&c, "c"));
  CHECK_EQ(cl_pref_set(&c, "order_hud_side", "zz c"), CHS_OK);
  CHECK_EQ(cl_pref_set(&c, "order_cluster_map", "k"), CHS_OK);
  CHECK_EQ(cl_pref_set(&c, "off_hud", "1"), CHS_OK);
  CHECK_EQ(cl_pref_set(&c, "urgent_off_c", "1"), CHS_OK);
  CHECK_EQ(cl_pref_set(&c, "off_c", "1"), CHS_OK);
  CHECK_EQ(strcmp(g_aenv.order[1][1][0], "zz"), 0);
  CHECK_EQ(strcmp(g_aenv.order[1][1][1], "c"), 0);
  CHECK_EQ(g_aenv.order[1][1][2][0], 0);
  CHECK_EQ(strcmp(g_aenv.order[0][2][0], "k"), 0);
  CHECK_EQ(g_aenv.display[1].off, 1);
  CHECK_EQ(g_aenv.display[0].off, 0);
  CHECK_EQ(strcmp(g_aenv.urgent_off[0], "c"), 0);
  CHECK_EQ(strcmp(g_aenv.off_app[0], "c"), 0);
  CHECK_EQ(g_aenv.standalone, 0);
  CHECK_EQ(cl_pref_set(&c, "standalone", "1"), CHS_OK);
  CHECK_EQ(g_aenv.standalone, 1);
  CHECK_EQ(cl_pref_set(&c, "standalone", ""), CHS_OK);
  CHECK_EQ(g_aenv.standalone, 0);
  CHECK_EQ(cl_pref_set(&c, "off_hud", ""), CHS_OK);
  CHECK_EQ(cl_pref_set(&c, "off_c", ""), CHS_OK);
  /* state file */
  CHECK_EQ(cl_claim(&c, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  cl_guidance(&c, CHS_NAV_ACTIVE, 500, "X");
  snprintf(path, sizeof path, "%s/clusterhud-state", g_dir);
  f = fopen(path, "rb");
  CHECK(f != 0);
  if (f) {
    n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    CHECK(n > sizeof caps);
    memcpy(&caps, text, sizeof caps);
    CHECK_EQ(caps.size, sizeof caps);
    CHECK_EQ(strcmp(caps.display[1].area[0].owner, "c"), 0);
    CHECK(strstr(text + sizeof caps, "epoch=") == text + sizeof caps);
    CHECK(strstr(text + sizeof caps, "\nfamily=fake-family\n") != 0);
    CHECK(strstr(text + sizeof caps, "\nhud.guidance=c level=1\n") != 0);
    CHECK(strstr(text + sizeof caps, "\nhud.side= level=255\n") != 0);
    CHECK(strstr(text + sizeof caps, "\ncluster.guidance= level=255\n") != 0);
  }
  /* written in place (PROTOCOL.md "State file", no rename on /dev/shmem): no temporary file, the same file every time, `size` set */
  {
    struct stat s1, s2;
    snprintf(path, sizeof path, "%s/clusterhud-state.tmp", g_dir);
    CHECK(access(path, F_OK) != 0);
    snprintf(path, sizeof path, "%s/clusterhud-state", g_dir);
    CHECK_EQ(stat(path, &s1), 0);
    cl_guidance(&c, CHS_NAV_ACTIVE, 400, "Y"); /* the picture changes, the state file need not; a new owner changes it */
    CHECK_EQ(cl_claim(&c, 1, 1, CHS_KIND_DRAWING), CHS_OK);
    {
      struct chs_drawing dr;
      dr_make(&dr, 0, 0);
      dr_text(&dr, CHS_TEXT_LINE1, "t");
      CHECK_EQ(cl_draw(&c, 1, 1, &dr, 0), CHS_OK);
    }
    CHECK_EQ(stat(path, &s2), 0);
    CHECK(s1.st_ino == s2.st_ino); /* the same inode: rewritten, not replaced */
    f = fopen(path, "rb");
    CHECK(f != 0);
    if (f) {
      n = fread(text, 1, sizeof text - 1, f);
      fclose(f);
      text[n] = 0;
      memcpy(&caps, text, sizeof caps);
      CHECK_EQ(caps.size, sizeof caps); /* never left at 0 */
      CHECK(strstr(text + sizeof caps, "\nhud.side=c level=1\n") != 0);
      CHECK(strstr(text + sizeof caps, "\nhud.guidance=c level=1\n") != 0);
    }
  }
  cl_close(&c);
  teardown();
}

/* ---- the owner's bitmap held to the nominal box; covered owners are told ---------------------------------------- */

static void send_bitmap(struct client *c, int d, int a, int x, int y, int w, int h, int flags, uint32_t frame, uint32_t px0, int *rc,
                        struct chs_m_ack *ack)
{
  static uint32_t pix[410 * 119];
  struct chs_m_bitmap m;
  struct msg raw;
  uint32_t seq;
  memset(pix, 0x40, sizeof pix);
  pix[0] = px0;
  memset(&m, 0, sizeof m);
  m.display = (uint8_t)d;
  m.area = (uint8_t)a;
  m.format = CHS_PIX_ARGB8888;
  m.flags = (uint8_t)flags;
  m.x = (int16_t)x;
  m.y = (int16_t)y;
  m.w = (uint16_t)w;
  m.h = (uint16_t)h;
  m.frame = frame;
  m.bytes = (uint32_t)w * (uint32_t)h * 4u;
  shm_put(c, d, a, frame, pix, m.bytes);
  seq = cl_send(c, CHS_M_BITMAP, &m, sizeof m);
  *rc = 99999;
  while (cl_take(c, CHS_M_ACK, &raw))
    if (raw.h.seq == seq) {
      memcpy(ack, raw.pl, sizeof *ack);
      *rc = ack->code;
      break;
    }
}

static void t_nominal_only(void)
{
  struct client a, b;
  struct chs_m_event e;
  struct chs_m_ack ack;
  int rc, n;
  setup();
  g_profile.display[CHS_DISPLAY_HUD].area[CHS_AREA_MAP].bmp.nominal.w = 250;
  g_profile.display[CHS_DISPLAY_HUD].area[CHS_AREA_MAP].bmp.nominal.h = 116;
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  cl_open(&b, "b");
  CHECK(cl_hello(&a, "a"));
  CHECK(cl_hello(&b, "b"));
  keepalive(&a);
  keepalive(&b);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP), CHS_OK);
  /* an extended picture goes out with its flag while nothing holds it back */
  send_bitmap(&a, 1, CHS_AREA_MAP, -158, 0, 410, 119, CHS_BMP_EXTENDED, 1, 0xff101010, &rc, &ack);
  CHECK_EQ(rc, CHS_OK);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 410x119 x=-158 y=0 px=ff101010 fl=1"), 1);
  /* the arbiter says: nominal box only. The picture does not fit it: cleared, the owner is told, nothing is drawn */
  cl_clear(&a);
  n = fk_count("show_bitmap");
  g_arb_force_on[1][CHS_AREA_MAP] = 1;
  memset(&g_arb_force[1][CHS_AREA_MAP], 0, sizeof g_arb_force[1][CHS_AREA_MAP]);
  g_arb_force[1][CHS_AREA_MAP].session = a.session;
  g_arb_force[1][CHS_AREA_MAP].kinds = CHS_KIND_BITMAP;
  g_arb_force[1][CHS_AREA_MAP].level = 1;
  g_arb_force[1][CHS_AREA_MAP].nominal_only = 1;
  step_ms(100);
  CHECK_EQ(fk_count("show_bitmap"), n); /* not drawn, with or without the flag */
  CHECK(fk_count_from(0, "0:clear d=1 a=2") >= 1);
  CHECK(cl_take_event(&a, CHS_EV_REFUSED, &e));
  CHECK_EQ(strcmp(e.ev.app, "bitmap"), 0); /* the event names the refused call */
  CHECK_EQ(e.ev.detail, -CHS_E_TOO_BIG);
  CHECK_EQ(e.ev.display, 1);
  CHECK_EQ(e.ev.area, CHS_AREA_MAP);
  step_ms(200);
  CHECK(!cl_has_event(&a, CHS_EV_REFUSED)); /* once, not on every pass */
  /* a picture sent now is judged at once: the ACK carries the limit */
  send_bitmap(&a, 1, CHS_AREA_MAP, -158, 0, 410, 119, CHS_BMP_EXTENDED, 2, 0xff202020, &rc, &ack);
  CHECK_EQ(rc, CHS_E_TOO_BIG);
  CHECK_EQ(ack.limit.what, CHS_LIM_WIDTH);
  CHECK_EQ(ack.limit.limit, 250);
  CHECK_EQ(ack.limit.asked, 410);
  CHECK_EQ(fk_count("show_bitmap"), n);
  /* a picture that fits is drawn clipped to the nominal box: without the extended flag, even if the app set it */
  send_bitmap(&a, 1, CHS_AREA_MAP, 10, 5, 200, 100, CHS_BMP_EXTENDED, 3, 0xff303030, &rc, &ack);
  CHECK_EQ(rc, CHS_OK);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 200x100 x=10 y=5 px=ff303030 fl=0"), 1);
  /* not at a place outside the box either */
  send_bitmap(&a, 1, CHS_AREA_MAP, 100, 5, 200, 100, 0, 4, 0xff404040, &rc, &ack);
  CHECK_EQ(rc, CHS_E_TOO_BIG);
  CHECK_EQ(ack.limit.what, CHS_LIM_WIDTH);
  CHECK_EQ(ack.limit.limit, 150);
  /* the hold is lifted: the same picture is drawn again as it was meant (with its flag) */
  send_bitmap(&a, 1, CHS_AREA_MAP, -158, 0, 410, 119, CHS_BMP_EXTENDED, 5, 0xff505050, &rc, &ack);
  g_arb_force_on[1][CHS_AREA_MAP] = 0;
  step_ms(100);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 410x119 x=-158 y=0 px=ff505050 fl=1"), 1);
  cl_close(&a);
  cl_close(&b);
  teardown();
}

static void t_covered(void)
{
  struct client a, b;
  struct chs_m_event e;
  int rc, n;
  struct chs_m_ack ack;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  cl_open(&b, "b");
  CHECK(cl_hello(&a, "a"));
  CHECK(cl_hello(&b, "b"));
  keepalive(&a);
  keepalive(&b);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP), CHS_OK);
  CHECK_EQ(cl_claim(&b, 1, CHS_AREA_SIDE, CHS_KIND_BITMAP), CHS_OK);
  send_bitmap(&a, 1, CHS_AREA_MAP, 0, 0, 4, 2, 0, 1, 0xff111111, &rc, &ack);
  CHECK_EQ(rc, CHS_OK);
  CHECK(cl_take_event(&a, CHS_EV_OWNED, &e));
  CHECK_EQ(fk_count("clear d=1 a=2"), 0);
  /* b's extended picture in another area covers a's: the arbiter leaves a's area to nobody and names b */
  g_arb_force_on[1][CHS_AREA_MAP] = 1;
  memset(&g_arb_force[1][CHS_AREA_MAP], 0, sizeof g_arb_force[1][CHS_AREA_MAP]);
  g_arb_force[1][CHS_AREA_MAP].level = 255;
  g_arb_force[1][CHS_AREA_MAP].why = ARB_WHY_COVERED;
  g_arb_force[1][CHS_AREA_MAP].by = b.session;
  cl_clear(&a);
  step_ms(100);
  CHECK(cl_take_event(&a, CHS_EV_PREEMPTED, &e));
  CHECK_EQ(e.ev.display, 1);
  CHECK_EQ(e.ev.area, CHS_AREA_MAP);
  CHECK_EQ(strcmp(e.ev.app, "b"), 0);
  CHECK_EQ(fk_count("0:clear d=1 a=2"), 1);
  step_ms(300);
  CHECK(!cl_has_event(&a, CHS_EV_PREEMPTED)); /* told once */
  /* a nobody area that is empty for another reason says nothing */
  g_arb_force[1][CHS_AREA_MAP].why = ARB_WHY_OFF;
  step_ms(100);
  CHECK(!cl_has_event(&a, CHS_EV_PREEMPTED));
  /* b's picture goes: a is shown again and told RESUMED, not OWNED */
  n = fk_count("show_bitmap");
  g_arb_force_on[1][CHS_AREA_MAP] = 0;
  step_ms(100);
  CHECK(cl_take_event(&a, CHS_EV_RESUMED, &e));
  CHECK_EQ(e.ev.area, CHS_AREA_MAP);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  cl_close(&a);
  cl_close(&b);
  teardown();
}

/* ---- overlay claims (docs/COMPOSITING_PLAN.md steps 1-2): checked, recorded for the arbiter as overlays, own nothing ---------- */

static int claim_f(struct client *c, int d, int a, int kinds, uint32_t flags)
{
  struct chs_m_where w;
  memset(&w, 0, sizeof w);
  w.display = (uint8_t)d;
  w.area = (uint8_t)a;
  w.kinds = (uint8_t)kinds;
  w.flags = flags;
  return cl_ack(c, CHS_M_CLAIM, &w, sizeof w);
}

/* a picture of one colour, w x h at x, y (opaque unless the colour says otherwise); returns the ACK code */
static int send_pic(struct client *c, int d, int a, int x, int y, int w, int h, int flags, uint32_t frame, uint32_t colour)
{
  static uint32_t pix[410 * 119];
  struct chs_m_bitmap m;
  unsigned k;
  for (k = 0; k < (unsigned)(w * h); k++) pix[k] = colour;
  memset(&m, 0, sizeof m);
  m.display = (uint8_t)d;
  m.area = (uint8_t)a;
  m.format = CHS_PIX_ARGB8888;
  m.flags = (uint8_t)flags;
  m.x = (int16_t)x;
  m.y = (int16_t)y;
  m.w = (uint16_t)w;
  m.h = (uint16_t)h;
  m.frame = frame;
  m.bytes = (uint32_t)w * (uint32_t)h * 4u;
  shm_put(c, d, a, frame, pix, m.bytes);
  return cl_ack(c, CHS_M_BITMAP, &m, sizeof m);
}

/* OVERLAY_REQ: 1 and *out with an OVERLAY answer, else 0 and *rc the ACK code */
static int ovl_info(struct client *c, int d, int a, struct chs_overlay_info *out, int *rc)
{
  struct chs_m_where w;
  struct chs_m_overlay o;
  struct chs_m_ack ack;
  struct msg m;
  uint32_t seq;
  memset(&w, 0, sizeof w);
  w.display = (uint8_t)d;
  w.area = (uint8_t)a;
  seq = cl_send(c, CHS_M_OVERLAY_REQ, &w, sizeof w);
  *rc = 99999;
  while (cl_take(c, CHS_M_OVERLAY, &m))
    if (m.h.seq == seq) {
      memcpy(&o, m.pl, sizeof o);
      CHECK(o.display == d && o.area == a);
      *out = o.info;
      return 1;
    }
  while (cl_take(c, CHS_M_ACK, &m))
    if (m.h.seq == seq) {
      memcpy(&ack, m.pl, sizeof ack);
      *rc = ack.code;
    }
  return 0;
}

static struct chs_caps caps_now(struct client *c)
{
  struct chs_caps k;
  struct msg m;
  uint32_t seq = cl_send(c, CHS_M_CAPS_REQ, 0, 0);
  memset(&k, 0, sizeof k);
  while (cl_take(c, CHS_M_CAPS, &m))
    if (m.h.seq == seq) memcpy(&k, m.pl, sizeof k);
  return k;
}

static void t_overlay_claims(void)
{
  struct client a, p;
  struct chs_m_event e;
  struct chs_overlay_info oi;
  struct chs_caps k;
  const struct arb_claim *ca, *cp;
  int rc, n;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "map");
  cl_open(&p, "badge");
  CHECK(cl_hello(&a, "map"));
  CHECK(cl_hello(&p, "badge"));
  keepalive(&a);
  keepalive(&p);
  k = caps_now(&a);
  CHECK(k.features & CHS_FEAT_OVERLAY); /* the composite buffer was made */
  /* combinations the service refuses as the library does (chs_claim_flags_ok) */
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_DRAWING, CHS_CLAIM_OVERLAY), CHS_E_ARG);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP | CHS_KIND_VIDEO, CHS_CLAIM_OVERLAY), CHS_E_ARG);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY | CHS_CLAIM_EXTENDED), CHS_E_ARG);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY | CHS_CLAIM_NO_OVERLAY), CHS_E_ARG);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_ALONE), CHS_E_ARG);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_Z(1)), CHS_E_ARG);
  CHECK(claim_of("badge", 1, CHS_AREA_MAP) == 0); /* none of them was stored */
  CHECK(!ovl_info(&p, 1, CHS_AREA_MAP, &oi, &rc));
  CHECK_EQ(rc, CHS_E_NO_CLAIM);
  /* an overlay of an area the car cannot show pictures in: refused as any claim */
  CHECK_EQ(claim_f(&p, 0, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY), CHS_E_UNSUPPORTED);
  /* bits nobody defined are ignored */
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, 0x10000000u), CHS_OK);
  CHECK_EQ(send_pic(&a, 1, CHS_AREA_MAP, 0, 0, 8, 4, 0, 1, 0xFF111111u), CHS_OK);
  CHECK(cl_take_event(&a, CHS_EV_OWNED, &e));
  /* the badge as an overlay of the map: claimed, not yet a picture: nothing changes, nothing told */
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY | CHS_CLAIM_ALONE | CHS_CLAIM_Z(9)), CHS_OK);
  CHECK(ovl_info(&p, 1, CHS_AREA_MAP, &oi, &rc));
  CHECK(oi.shown == CHS_OVL_HIDDEN && oi.why == CHS_OVL_WHY_NONE);
  CHECK(oi.base_area == 0xFF && oi.canvas.w == 100 && oi.canvas.h == 60); /* not decided before its first picture: the nominal box */
  CHECK(!cl_has_event(&p, CHS_EV_OWNED));
  /* its picture: one composite in the base's box, the base's first pixel, the badge at (1, 1), the base told nothing */
  n = fk_count("show_bitmap");
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 1, 1, 2, 1, 0, 1, 0xFF222222u), CHS_OK);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 8x4 x=0 y=0 px=ff111111"), 2);
  CHECK(g_fk_pic_w == 8 && FK_PX(1, 1) == 0xFF222222u && FK_PX(2, 1) == 0xFF222222u && FK_PX(3, 1) == 0xFF111111u);
  CHECK(cl_take_event(&p, CHS_EV_OWNED, &e));
  CHECK_EQ(e.ev.detail, CHS_EVD_OVERLAY | CHS_OVL_SHOWN_OVER);
  CHECK_EQ(e.ev.area, CHS_AREA_MAP);
  CHECK_EQ(strcmp(e.ev.app, "map"), 0);
  CHECK(!cl_has_event(&a, CHS_EV_PREEMPTED));
  cp = claim_of("badge", 1, CHS_AREA_MAP);
  ca = claim_of("map", 1, CHS_AREA_MAP);
  CHECK(cp && ca && cp->overlay == 1 && cp->extended == 0 && ca->overlay == 0);
  CHECK(ovl_info(&p, 1, CHS_AREA_MAP, &oi, &rc));
  CHECK(oi.shown == CHS_OVL_SHOWN_OVER && oi.rank == 0 && oi.base_area == CHS_AREA_MAP && !strcmp(oi.base_app, "map"));
  k = caps_now(&a);
  CHECK_EQ(k.display[1].area[CHS_AREA_MAP].overlays, 1);
  CHECK_EQ(strcmp(k.display[1].area[CHS_AREA_MAP].owner, "map"), 0); /* the base still owns the area */
  /* the same pictures again: nothing new to send */
  step_ms(200);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  /* placed from the right edge: x 0 = flush right in the base's box, whatever its width */
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 0, 0, 2, 1, CHS_BMP_FROM_RIGHT, 2, 0xFF333333u), CHS_OK);
  CHECK(FK_PX(6, 0) == 0xFF333333u && FK_PX(7, 0) == 0xFF333333u && FK_PX(5, 0) == 0xFF111111u && FK_PX(1, 1) == 0xFF111111u);
  /* a half-transparent overlay pixel is blended */
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 0, 0, 1, 1, 0, 3, 0x80FFFFFFu), CHS_OK);
  CHECK_EQ(FK_PX(0, 0), 0xFF888888u);
  /* the base's box changes: the badge is told CAPS_CHANGED (detail CHS_EVD_OVERLAY) and the next pictures go in the new box */
  cl_clear(&p);
  CHECK_EQ(send_pic(&a, 1, CHS_AREA_MAP, -2, 0, 12, 4, 0, 2, 0xFF444444u), CHS_OK);
  CHECK(cl_take_event(&p, CHS_EV_CAPS_CHANGED, &e));
  CHECK(e.ev.detail == CHS_EVD_OVERLAY && e.ev.area == CHS_AREA_MAP);
  CHECK(g_fk_pic_w == 12 && FK_PX(2, 0) == 0xFFA2A2A2u); /* display coordinates: x 0 is the third pixel of a box from -2 */
  CHECK(ovl_info(&p, 1, CHS_AREA_MAP, &oi, &rc));
  CHECK(oi.canvas.x == -2 && oi.canvas.w == 12);
  /* the base refuses overlays: the badge is hidden and told why, the base drawn plain */
  cl_clear(&p);
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_NO_OVERLAY), CHS_OK);
  step_ms(100);
  CHECK(cl_take_event(&p, CHS_EV_PREEMPTED, &e));
  CHECK_EQ(e.ev.detail, CHS_EVD_OVERLAY | CHS_OVL_WHY_BASE_REFUSES);
  CHECK_EQ(strcmp(e.ev.app, "map"), 0);
  CHECK_EQ(FK_PX(2, 0), 0xFF444444u);
  CHECK_EQ(caps_now(&a).display[1].area[CHS_AREA_MAP].overlays, 0);
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, 0), CHS_OK);
  step_ms(100);
  CHECK(cl_take_event(&p, CHS_EV_RESUMED, &e));
  CHECK_EQ(e.ev.detail, CHS_EVD_OVERLAY | CHS_OVL_SHOWN_OVER);
  CHECK_EQ(FK_PX(2, 0), 0xFFA2A2A2u);
  /* the base goes: with CHS_CLAIM_ALONE the badge is shown by itself in the smallest box round it, inside the nominal box (the
   * fake's 100 x 60 at 0, 0) */
  cl_clear(&p);
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 5, 6, 3, 2, 0, 4, 0xFF555555u), CHS_OK);
  {
    struct chs_m_where w;
    memset(&w, 0, sizeof w);
    w.display = 1;
    w.area = CHS_AREA_MAP;
    n = g_nlog;
    CHECK_EQ(cl_ack(&a, CHS_M_RELEASE, &w, sizeof w), CHS_OK);
  }
  step_ms(100);
  CHECK(fk_find_from(n, "clear d=1 a=2") >= 0);
  CHECK(fk_find_from(n, "0:show_bitmap d=1 a=2 3x2 x=5 y=6 px=ff555555") > fk_find_from(n, "clear d=1 a=2"));
  CHECK(cl_take_event(&p, CHS_EV_CAPS_CHANGED, &e)); /* from over a base to alone */
  CHECK(!cl_has_event(&p, CHS_EV_PREEMPTED));
  CHECK(ovl_info(&p, 1, CHS_AREA_MAP, &oi, &rc));
  CHECK(oi.shown == CHS_OVL_SHOWN_ALONE && oi.base_area == 0xFF && oi.base_app[0] == 0);
  CHECK(oi.canvas.x == 0 && oi.canvas.y == 0 && oi.canvas.w == 100 && oi.canvas.h == 60);
  k = caps_now(&a);
  CHECK(k.display[1].area[CHS_AREA_MAP].overlays == 1 && k.display[1].area[CHS_AREA_MAP].owner_level == 255);
  /* the picture went out: every overlay drawn is told it may send the next one */
  cl_clear(&p);
  g_fk[0].env->changed(g_fk[0].env->core, CHS_CHG_PROBE);
  step_ms(60);
  CHECK(cl_take_event(&p, CHS_EV_BITMAP_FREE, &e));
  CHECK_EQ(e.ev.detail, CHS_EVD_OVERLAY);
  /* a picture partly outside the nominal box is cut to it */
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, -2, 58, 4, 4, 0, 5, 0xFF666666u), CHS_OK);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 2x2 x=0 y=58 px=ff666666"), 1);
  /* a base comes back: the alone picture is cleared first, then the composite in the base's box */
  cl_clear(&p);
  n = g_nlog;
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, 0), CHS_OK);
  CHECK_EQ(send_pic(&a, 1, CHS_AREA_MAP, 0, 50, 8, 10, 0, 3, 0xFF777777u), CHS_OK);
  CHECK(fk_find_from(n, "clear d=1 a=2") >= 0);
  CHECK(fk_find_from(n, "0:show_bitmap d=1 a=2 8x10 x=0 y=50") > fk_find_from(n, "clear d=1 a=2"));
  CHECK(FK_PX(0, 8) == 0xFF666666u && FK_PX(2, 8) == 0xFF777777u);
  CHECK(cl_take_event(&p, CHS_EV_CAPS_CHANGED, &e));
  /* the badge's claim released: the base alone again, its own picture */
  {
    struct chs_m_where w;
    memset(&w, 0, sizeof w);
    w.display = 1;
    w.area = CHS_AREA_MAP;
    CHECK_EQ(cl_ack(&p, CHS_M_RELEASE, &w, sizeof w), CHS_OK);
  }
  step_ms(100);
  CHECK(g_fk_pic_w == 8 && FK_PX(0, 8) == 0xFF777777u);
  /* a second claim of the same area replaces the first: the badge as an ordinary claim competes for the area */
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, 0), CHS_OK);
  step_ms(100);
  cp = claim_of("badge", 1, CHS_AREA_MAP);
  CHECK(cp && cp->overlay == 0);
  cl_close(&a);
  cl_close(&p);
  teardown();
}

/* the back end busy: the composite waits, and goes out once with the newest pictures */
static void t_overlay_busy(void)
{
  struct client a, p;
  int n;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "map");
  cl_open(&p, "badge");
  CHECK(cl_hello(&a, "map"));
  CHECK(cl_hello(&p, "badge"));
  keepalive(&a);
  keepalive(&p);
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, 0), CHS_OK);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY), CHS_OK);
  CHECK_EQ(send_pic(&a, 1, CHS_AREA_MAP, 0, 0, 8, 4, 0, 1, 0xFF111111u), CHS_OK);
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 0, 0, 1, 1, 0, 1, 0xFF220000u), CHS_OK);
  n = fk_count("show_bitmap");
  g_fk[0].busy = 1;
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 0, 0, 1, 1, 0, 2, 0xFF230000u), CHS_OK);
  CHECK_EQ(send_pic(&a, 1, CHS_AREA_MAP, 0, 0, 8, 4, 0, 2, 0xFF121212u), CHS_OK);
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 0, 0, 1, 1, 0, 3, 0xFF240000u), CHS_OK); /* the client's rate is not the unit's */
  step_ms(200);
  CHECK_EQ(fk_count("show_bitmap"), n);
  g_fk[0].busy = 0;
  step_ms(100);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  CHECK(FK_PX(0, 0) == 0xFF240000u && FK_PX(1, 0) == 0xFF121212u);
  step_ms(200);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  cl_close(&a);
  cl_close(&p);
  teardown();
}

/* two overlays: the higher z on top; the user's order beats z; an urgent one beats the order */
static void t_overlay_stack(void)
{
  struct client a, p, q;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "map");
  cl_open(&p, "marker");
  cl_open(&q, "badge");
  CHECK(cl_hello(&a, "map"));
  CHECK(cl_hello(&p, "marker"));
  CHECK(cl_hello(&q, "badge"));
  keepalive(&a);
  keepalive(&p);
  keepalive(&q);
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, 0), CHS_OK);
  CHECK_EQ(send_pic(&a, 1, CHS_AREA_MAP, 0, 0, 8, 4, 0, 1, 0xFF111111u), CHS_OK);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY | CHS_CLAIM_Z(5)), CHS_OK);
  CHECK_EQ(claim_f(&q, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY | CHS_CLAIM_Z(1)), CHS_OK);
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 0, 0, 2, 2, 0, 1, 0xFF0000AAu), CHS_OK);
  step_ms(20);
  CHECK_EQ(send_pic(&q, 1, CHS_AREA_MAP, 1, 1, 2, 2, 0, 1, 0xFF0000BBu), CHS_OK); /* newer, but a lower z */
  CHECK(FK_PX(1, 1) == 0xFF0000AAu && FK_PX(2, 2) == 0xFF0000BBu && FK_PX(0, 0) == 0xFF0000AAu);
  CHECK_EQ(cl_pref_set(&a, "order_hud_overlay", "badge"), CHS_OK);
  step_ms(100);
  CHECK_EQ(FK_PX(1, 1), 0xFF0000BBu);
  {
    struct chs_m_where w;
    memset(&w, 0, sizeof w);
    w.display = 1;
    w.area = CHS_AREA_MAP;
    w.level = CHS_URGENT_HIGH;
    w.ms = 5000;
    CHECK_EQ(cl_ack(&p, CHS_M_URGENT, &w, sizeof w), CHS_OK);
  }
  step_ms(100);
  CHECK_EQ(FK_PX(1, 1), 0xFF0000AAu);
  cl_close(&a);
  cl_close(&p);
  cl_close(&q);
  teardown();
}

/* factory output: overlays are told FACTORY like every claimant, not PREEMPTED, and RESUMED after it */
static void t_overlay_factory(void)
{
  struct client a, p;
  struct chs_m_event e;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "map");
  cl_open(&p, "badge");
  CHECK(cl_hello(&a, "map"));
  CHECK(cl_hello(&p, "badge"));
  keepalive(&a);
  keepalive(&p);
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, 0), CHS_OK);
  CHECK_EQ(send_pic(&a, 1, CHS_AREA_MAP, 0, 0, 8, 4, 0, 1, 0xFF111111u), CHS_OK);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY), CHS_OK);
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 0, 0, 1, 1, 0, 1, 0xFF222222u), CHS_OK);
  CHECK(cl_take_event(&p, CHS_EV_OWNED, &e));
  g_fk[0].factory[1] = 1;
  step_ms(100);
  CHECK(cl_take_event(&p, CHS_EV_FACTORY, &e));
  CHECK(!cl_has_event(&p, CHS_EV_PREEMPTED));
  g_fk[0].factory[1] = 0;
  step_ms(100);
  CHECK(cl_take_event(&p, CHS_EV_RESUMED, &e));
  CHECK_EQ(e.ev.detail, CHS_EVD_OVERLAY | CHS_OVL_SHOWN_OVER);
  CHECK_EQ(FK_PX(0, 0), 0xFF222222u);
  cl_close(&a);
  cl_close(&p);
  teardown();
}

/* the user's switches: overlay_off_<base app> and overlay_near_off */
static void t_overlay_switches(void)
{
  struct client a, p;
  struct chs_m_event e;
  struct chs_overlay_info oi;
  int rc;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "map");
  cl_open(&p, "badge");
  CHECK(cl_hello(&a, "map"));
  CHECK(cl_hello(&p, "badge"));
  keepalive(&a);
  keepalive(&p);
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, 0), CHS_OK);
  CHECK_EQ(claim_f(&a, 1, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE, 0), CHS_OK);
  CHECK_EQ(send_pic(&a, 1, CHS_AREA_MAP, 0, 0, 8, 4, 0, 1, 0xFF111111u), CHS_OK);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY), CHS_OK);
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 0, 0, 1, 1, 0, 1, 0xFF222222u), CHS_OK);
  CHECK(cl_take_event(&p, CHS_EV_OWNED, &e));
  CHECK_EQ(cl_pref_set(&a, "overlay_off_map", "1"), CHS_OK);
  step_ms(100);
  CHECK(cl_take_event(&p, CHS_EV_PREEMPTED, &e));
  CHECK_EQ(e.ev.detail, CHS_EVD_OVERLAY | CHS_OVL_WHY_USER);
  CHECK_EQ(FK_PX(0, 0), 0xFF111111u);
  CHECK(ovl_info(&p, 1, CHS_AREA_MAP, &oi, &rc));
  CHECK(oi.shown == CHS_OVL_HIDDEN && oi.why == CHS_OVL_WHY_USER && oi.base_area == CHS_AREA_MAP);
  CHECK_EQ(cl_pref_set(&a, "overlay_off_map", ""), CHS_OK);
  step_ms(100);
  CHECK(cl_take_event(&p, CHS_EV_RESUMED, &e));
  /* a near turn of the base's own guidance: nothing by default, hidden with overlay_near_off */
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 100, "Main Street"), CHS_OK);
  step_ms(100);
  CHECK(!cl_has_event(&p, CHS_EV_PREEMPTED));
  CHECK_EQ(cl_pref_set(&a, "overlay_near_off", "1"), CHS_OK);
  step_ms(100);
  CHECK(cl_take_event(&p, CHS_EV_PREEMPTED, &e));
  CHECK_EQ(e.ev.detail, CHS_EVD_OVERLAY | CHS_OVL_WHY_USER);
  cl_close(&a);
  cl_close(&p);
  teardown();
}

static int send_video(struct client *c, int d, int a, int codec, int flags, int w, int h, uint32_t frame, const void *data, uint32_t bytes);
/* video shown as paced bitmaps is a base: each frame a composite, and an overlay change drawn with the last frame */
static void t_overlay_video(void)
{
  struct client a, p;
  static uint32_t frame[100 * 60];
  int n;
  setup();
  g_fk[0].probe_video = 2;
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "video");
  cl_open(&p, "badge");
  CHECK(cl_hello(&a, "video"));
  CHECK(cl_hello(&p, "badge"));
  keepalive(&a);
  keepalive(&p);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_VIDEO), CHS_OK);
  CHECK_EQ(claim_f(&p, 1, CHS_AREA_MAP, CHS_KIND_BITMAP, CHS_CLAIM_OVERLAY), CHS_OK);
  memset(frame, 0x20, sizeof frame);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 1, frame, sizeof frame), CHS_OK);
  CHECK_EQ(FK_PX(10, 10), 0xFF202020u);
  /* the badge's picture: drawn with the last frame at once */
  n = fk_count("show_bitmap");
  CHECK_EQ(send_pic(&p, 1, CHS_AREA_MAP, 10, 10, 2, 2, 0, 1, 0xFF0000CCu), CHS_OK);
  step_ms(60);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  CHECK(FK_PX(10, 10) == 0xFF0000CCu && FK_PX(12, 10) == 0xFF202020u);
  /* a new frame: composed again */
  memset(frame, 0x30, sizeof frame);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 2, frame, sizeof frame), CHS_OK);
  CHECK(FK_PX(10, 10) == 0xFF0000CCu && FK_PX(12, 10) == 0xFF303030u);
  /* nothing new: nothing sent */
  n = fk_count("show_bitmap");
  step_ms(200);
  CHECK_EQ(fk_count("show_bitmap"), n);
  /* the overlay goes: the last frame by itself */
  {
    struct chs_m_where w;
    memset(&w, 0, sizeof w);
    w.display = 1;
    w.area = CHS_AREA_MAP;
    CHECK_EQ(cl_ack(&p, CHS_M_RELEASE, &w, sizeof w), CHS_OK);
  }
  step_ms(60);
  CHECK_EQ(fk_count("show_bitmap"), n + 1);
  CHECK_EQ(FK_PX(10, 10), 0xFF303030u);
  cl_close(&a);
  cl_close(&p);
  teardown();
}

/* ---- video where the back end has no sink: decoded and shown as paced bitmaps ----------------------------------- */

static int send_video(struct client *c, int d, int a, int codec, int flags, int w, int h, uint32_t frame, const void *data, uint32_t bytes)
{
  struct chs_m_video v;
  memset(&v, 0, sizeof v);
  v.display = (uint8_t)d;
  v.area = (uint8_t)a;
  v.codec = (uint8_t)codec;
  v.flags = (uint8_t)flags;
  v.w = (uint16_t)w;
  v.h = (uint16_t)h;
  v.frame = frame;
  v.bytes = bytes;
  if (bytes) shm_put(c, d, a, frame, data, bytes);
  return cl_ack(c, CHS_M_VIDEO, &v, sizeof v);
}

static void t_video_bitmaps(void)
{
  struct client a;
  static uint32_t frame[100 * 60], small[8 * 4];
  uint8_t unit[40];
  int n;
  setup();
  g_fk[0].probe_video = 2; /* "as paced bitmaps" */
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_VIDEO), CHS_OK);
  memset(frame, 0x20, sizeof frame);
  frame[0] = 0x00112233; /* video has no alpha: it is shown opaque */
  /* a raw frame the size of the nominal box (100x60 in the fake): one picture, no sink call */
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 1, frame, sizeof frame), CHS_OK);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 100x60 x=0 y=0 px=ff112233 fl=0"), 1);
  CHECK_EQ(fk_count("video_start"), 0);
  CHECK_EQ(fk_count("video_push"), 0);
  CHECK(cl_has_event(&a, CHS_EV_OWNED));
  /* the back end is still sending the last one: frames in between are dropped, and acknowledged */
  g_fk[0].busy = 1;
  frame[0] = 0x00445566;
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 2, frame, sizeof frame), CHS_OK);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 3, frame, sizeof frame), CHS_OK);
  CHECK_EQ(fk_count("show_bitmap"), 1);
  g_fk[0].busy = 0;
  frame[0] = 0x00778899;
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 4, frame, sizeof frame), CHS_OK);
  CHECK_EQ(fk_count("show_bitmap"), 2);
  CHECK_EQ(fk_count("px=ff778899"), 1);
  /* another size is scaled into the box, aspect kept: 8x4 into 100x60 leaves a black band above (the first pixel) */
  small[0] = 0;
  memset(small, 0x7f, sizeof small);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 8, 4, 5, small, sizeof small), CHS_OK);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 100x60 x=0 y=0 px=ff000000"), 1);
  /* fewer bytes than the frame says */
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 6, frame, 1000), CHS_E_ARG);
  CHECK_EQ(fk_count("show_bitmap"), 3);
  /* H.264 with no decoder module (what src/render/h264_stub.c is): every unit of the stream is refused, until END or a new CLAIM */
  memset(unit, 5, sizeof unit);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_H264_ANNEXB, CHS_VID_KEYFRAME, 100, 60, 7, unit, sizeof unit), CHS_E_UNSUPPORTED);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_H264_ANNEXB, 0, 100, 60, 8, unit, sizeof unit), CHS_E_UNSUPPORTED);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_H264_ANNEXB, 0, 100, 60, 9, unit, sizeof unit), CHS_E_UNSUPPORTED);
  CHECK_EQ(fk_count("show_bitmap"), 3);
  CHECK_EQ(g_h264_units, 0);
  CHECK_EQ(fk_count("video_start"), 0);
  /* the stream ends and a new one may try again */
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_H264_ANNEXB, CHS_VID_END, 0, 0, 0, 0, 0), CHS_OK);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_H264_ANNEXB, CHS_VID_KEYFRAME, 100, 60, 9, unit, sizeof unit), CHS_E_UNSUPPORTED);
  /* a back end with a real sink is still handed the units as before (the first test of t_video covers the calls) */
  n = fk_count("show_bitmap");
  cl_close(&a);
  teardown();
  CHECK_EQ(n, 3);

  /* with a decoder: every unit goes in, a picture is shown only when the back end has room */
  setup();
  g_h264_present = 1;
  g_fk[0].probe_video = 2;
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_VIDEO), CHS_OK);
  unit[0] = 0x55;
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_H264_ANNEXB, CHS_VID_KEYFRAME, 100, 60, 1, unit, sizeof unit), CHS_OK);
  CHECK_EQ(g_h264_units, 1);
  CHECK_EQ(fk_count("0:show_bitmap d=1 a=2 100x60 x=0 y=0 px=ff550000"), 1);
  g_fk[0].busy = 1;
  unit[0] = 0x66;
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_H264_ANNEXB, 0, 100, 60, 2, unit, sizeof unit), CHS_OK);
  CHECK_EQ(g_h264_units, 2); /* decoded all the same: the next picture needs it */
  CHECK_EQ(fk_count("show_bitmap"), 1);
  g_fk[0].busy = 0;
  unit[0] = 0x77;
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_H264_AVCC, 0, 100, 60, 3, unit, sizeof unit), CHS_OK);
  CHECK_EQ(fk_count("px=ff770000"), 1);
  CHECK_EQ(fk_count("video_start"), 0);
  cl_close(&a);
  teardown();

  /* the back end has no video_start at all (fake1: no sink): the same, without being told "video 2" */
  setup();
  g_fk[1].present = 1;
  fk_display_all(1, CHS_DISPLAY_CLUSTER);
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 0, CHS_AREA_MAP, CHS_KIND_VIDEO), CHS_OK);
  frame[0] = 0x00abcdef;
  CHECK_EQ(send_video(&a, 0, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 1, frame, sizeof frame), CHS_OK);
  CHECK_EQ(fk_count("1:show_bitmap d=0 a=2 100x60 x=0 y=0 px=ffabcdef"), 1);
  /* and the HUD with the sink of fake0 keeps its video calls */
  CHECK_EQ(cl_claim(&a, 1, CHS_AREA_MAP, CHS_KIND_VIDEO), CHS_OK);
  CHECK_EQ(send_video(&a, 1, 2, CHS_CODEC_RAW_BGRA, 0, 100, 60, 1, frame, sizeof frame), CHS_OK);
  CHECK_EQ(fk_count("0:video_start d=1 a=2"), 1);
  cl_close(&a);
  teardown();
}

/* a TCP peer of a back end that resets must not kill the service with SIGPIPE */
static void t_sigpipe(void)
{
  struct sigaction sa;
  setup();
  signal(SIGPIPE, SIG_DFL);
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  memset(&sa, 0, sizeof sa);
  CHECK_EQ(sigaction(SIGPIPE, 0, &sa), 0);
  CHECK(sa.sa_handler == SIG_IGN);
  teardown();
}

static void t_standalone(void)
{
  struct client a;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE);
  cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A");
  CHECK_EQ(fk_count("show_guidance"), 1);
  CHECK_EQ(cl_pref_set(&a, "standalone", "1"), CHS_OK);
  CHECK_EQ(fk_count("0:clear d=1 a=0"), 1); /* it steps aside */
  CHECK_EQ(strcmp(owner(&a, 1, 0), ""), 0);
  cl_guidance(&a, CHS_NAV_ACTIVE, 400, "A");
  CHECK_EQ(fk_count("show_guidance"), 1);
  CHECK(g_aenv.standalone);
  CHECK_EQ(cl_pref_set(&a, "standalone", ""), CHS_OK);
  CHECK_EQ(fk_count("show_guidance"), 2);
  cl_close(&a);
  teardown();
}

static void t_exit(void)
{
  struct client a, c;
  char path[400];
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  CHECK_EQ(chs_core_done(), 0);
  step_ms(59000);
  CHECK_EQ(chs_core_done(), 0);
  step_ms(1500);
  CHECK_EQ(chs_core_done(), 1);
  /* a session now and then keeps it up; `keep` for good */
  cl_open(&c, "c");
  CHECK(cl_hello(&c, "c"));
  step_ms(1000);
  CHECK_EQ(chs_core_done(), 0);
  cl_send(&c, CHS_M_BYE, 0, 0);
  step_ms(61000);
  CHECK_EQ(chs_core_done(), 1);
  cl_close(&c);
  teardown();

  /* keep */
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&c, "c");
  CHECK_EQ(cl_pref_set(&c, "keep", "1"), CHS_OK);
  step_ms(120000);
  CHECK_EQ(chs_core_done(), 0);
  cl_close(&c);
  teardown();

  /* CHS_KEEP: a supervised service (EntryNav2 clusterhud.service) never ends idle; "0" is off */
  setenv("CHS_KEEP", "1", 1);
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  step_ms(120000);
  CHECK_EQ(chs_core_done(), 0);
  teardown();
  setenv("CHS_KEEP", "0", 1);
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  step_ms(61000);
  CHECK_EQ(chs_core_done(), 1);
  teardown();
  unsetenv("CHS_KEEP");

  /* shutdown clears what was drawn and removes the state file */
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE);
  cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A");
  snprintf(path, sizeof path, "%s/clusterhud-state", g_dir);
  CHECK_EQ(access(path, F_OK), 0);
  CHECK_EQ(fk_count("clear"), 0);
  chs_core_shutdown();
  CHECK_EQ(fk_count("0:clear d=1 a=0"), 1);
  CHECK_EQ(g_fk[0].closed, 1);
  CHECK(access(path, F_OK) != 0);
  chs_core_shutdown(); /* twice is fine */
  cl_close(&a);
  teardown();
}

static void t_second_service(void)
{
  int r;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  /* the port is the lock: a second service finds it taken */
  {
    struct sockaddr_in sa;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(g_port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    r = bind(fd, (struct sockaddr *)&sa, sizeof sa);
    CHECK(r < 0);
    close(fd);
  }
  teardown();
}

/* guidance with no maneuver, or with no distance (CHS_DIST_NONE), is never near, however close the last distance was */
static int guidance_of(struct client *c, uint16_t man, uint32_t dist)
{
  struct chs_guidance g;
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE;
  g.maneuver = man;
  g.direction = CHS_DIR_LEFT;
  g.distance_m = dist;
  snprintf(g.road, sizeof g.road, "A");
  return cl_ack(c, CHS_M_GUIDANCE, &g, sizeof g);
}
static void t_near_none(void)
{
  struct client a;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE);
  CHECK_EQ(guidance_of(&a, CHS_MAN_TURN, 50), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->near, 1);
  CHECK_EQ(guidance_of(&a, CHS_MAN_TURN, CHS_DIST_NONE), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->near, 0);
  CHECK_EQ(claim_of("a", 1, 0)->fresh, CHS_KIND_GUIDANCE); /* still guidance, just not near */
  CHECK_EQ(guidance_of(&a, CHS_MAN_NONE, 50), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->near, 0);
  CHECK_EQ(guidance_of(&a, CHS_MAN_NONE, CHS_DIST_NONE), CHS_OK);
  CHECK_EQ(claim_of("a", 1, 0)->near, 0);
  CHECK_EQ(fk_count("dist=4294967295"), 2); /* passed to the back end as it is */
  cl_close(&a);
  teardown();
}

/* REFUSED names the call: a guidance and a drawing the back end refuses when they are drawn again after BMW's navigation */
static void t_refused_names(void)
{
  struct client a;
  struct chs_m_event e;
  struct chs_drawing dr;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  keepalive(&a);
  CHECK_EQ(cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE), CHS_OK);
  CHECK_EQ(cl_claim(&a, 1, 1, CHS_KIND_DRAWING), CHS_OK);
  CHECK_EQ(cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A"), CHS_OK);
  dr_make(&dr, 1, 4);
  CHECK_EQ(cl_draw(&a, 1, 1, &dr, 0), CHS_OK);
  g_fk[0].factory[1] = 1;
  step_ms(100);
  g_fk[0].rc_guidance = CHS_E_UNSUPPORTED;
  g_fk[0].rc_drawing = CHS_E_TOO_BIG;
  cl_clear(&a);
  g_fk[0].factory[1] = 0;
  step_ms(100);
  {
    int got_g = 0, got_d = 0;
    while (cl_take_event(&a, CHS_EV_REFUSED, &e)) {
      if (e.ev.area == 0) got_g += strcmp(e.ev.app, "guidance") == 0 && e.ev.detail == -CHS_E_UNSUPPORTED;
      if (e.ev.area == 1) got_d += strcmp(e.ev.app, "draw") == 0 && e.ev.detail == -CHS_E_TOO_BIG;
    }
    CHECK_EQ(got_g, 1);
    CHECK_EQ(got_d, 1);
  }
  cl_close(&a);
  teardown();
}

/* SIGTERM: chs_core_done says done at once, shutdown clears; the pid file is there while the service runs */
static void t_sigterm_pidfile(void)
{
  struct client a;
  char path[400], buf[32];
  FILE *f;
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  start();
  snprintf(path, sizeof path, "%s/clusterhud-pid", g_dir);
  f = fopen(path, "r");
  CHECK(f != 0);
  memset(buf, 0, sizeof buf);
  if (f) {
    CHECK(fgets(buf, sizeof buf, f) != 0);
    fclose(f);
  }
  CHECK_EQ(strtol(buf, 0, 10), getpid());
  CHECK(strchr(buf, '\n') != 0);
  cl_open(&a, "a");
  CHECK(cl_hello(&a, "a"));
  cl_claim(&a, 1, 0, CHS_KIND_GUIDANCE);
  cl_guidance(&a, CHS_NAV_ACTIVE, 500, "A");
  CHECK_EQ(chs_core_done(), 0);
  raise(SIGTERM);
  CHECK_EQ(chs_core_done(), 1);
  chs_core_shutdown();
  CHECK_EQ(fk_count("0:clear d=1 a=0"), 1);
  CHECK(access(path, F_OK) != 0);
  signal(SIGTERM, SIG_DFL);
  cl_close(&a);
  teardown();
}

/* a CHS_SHM_DIR that does not fit the one buffer both sides use: the service says so and does not start */
static void t_long_shm_dir(void)
{
  char longdir[300];
  memset(longdir, 'x', sizeof longdir);
  memcpy(longdir, "/tmp/", 5);
  longdir[CHS_SHM_DIR_MAX] = 0; /* one character too many */
  setup();
  fk_display_all(0, CHS_DISPLAY_HUD);
  setenv("CHS_SHM_DIR", longdir, 1);
  CHECK(chs_core_init() < 0);
  setenv("CHS_SHM_DIR", g_dir, 1);
  teardown();
}

int main(void)
{
  t_hello();
  t_guidance_owner();
  t_preempt();
  t_guidance_fresh();
  t_road_fallback();
  t_video_fresh();
  t_lease();
  t_pid_gone();
  t_factory();
  t_seen();
  t_urgency();
  t_near();
  t_navi_here();
  t_drawing();
  t_drawing_owners();
  t_drawing_busy();
  t_bitmap_busy();
  t_guidance_data_only();
  t_kinds_masked();
  t_bitmap();
  t_video();
  t_nominal_only();
  t_covered();
  t_overlay_claims();
  t_overlay_busy();
  t_overlay_stack();
  t_overlay_factory();
  t_overlay_switches();
  t_video_bitmaps();
  t_overlay_video();
  t_caps_probe();
  t_prefs_state();
  t_sigpipe();
  t_standalone();
  t_exit();
  t_second_service();
  t_near_none();
  t_refused_names();
  t_sigterm_pidfile();
  t_long_shm_dir();
  printf("svc core: %d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
