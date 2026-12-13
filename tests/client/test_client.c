/* Client library test with a fake service in the same process.
 * The fake is a UDP socket on a free port; the library talks to it through
 * CHS_PORT and keeps its shared files in a temporary CHS_SHM_DIR. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "clusterhud.h"
#include "chs_wire.h"
#include "../slack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static char shmdir[256];

struct fake {
  int fd;
  unsigned port;
  struct sockaddr_in peer;
  socklen_t peerlen;
  chs_t *c;
};

struct msg { struct chs_hdr h; uint8_t pl[1400]; int plen; };

static long mono_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (long)(ts.tv_sec * 1000L + ts.tv_nsec / 1000000L); }
#define WAIT (3000 * chs_test_slack())
static void nap(int ms) { struct timespec ts; ts.tv_sec = ms / 1000; ts.tv_nsec = (long)(ms % 1000) * 1000000L; nanosleep(&ts, 0); }

static void fk_start(struct fake *f)
{
  struct sockaddr_in a;
  socklen_t l = sizeof a;
  char buf[16];
  memset(f, 0, sizeof *f);
  f->fd = socket(AF_INET, SOCK_DGRAM, 0);
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(f->fd, (struct sockaddr *)&a, sizeof a) != 0) { perror("bind"); exit(2); }
  getsockname(f->fd, (struct sockaddr *)&a, &l);
  f->port = ntohs(a.sin_port);
  snprintf(buf, sizeof buf, "%u", f->port);
  setenv("CHS_PORT", buf, 1);
}

static void fk_stop(struct fake *f) { if (f->c) chs_close(f->c); close(f->fd); }

/* Next datagram, or 0 after timeout_ms. */
static int fk_recv(struct fake *f, int timeout_ms, struct msg *m)
{
  struct pollfd p;
  uint8_t buf[2048];
  ssize_t n;
  p.fd = f->fd; p.events = POLLIN;
  if (poll(&p, 1, timeout_ms) <= 0) return 0;
  f->peerlen = sizeof f->peer;
  n = recvfrom(f->fd, buf, sizeof buf, 0, (struct sockaddr *)&f->peer, &f->peerlen);
  if (n < (ssize_t)sizeof m->h) return 0;
  memcpy(&m->h, buf, sizeof m->h);
  m->plen = (int)n - (int)sizeof m->h;
  memcpy(m->pl, buf + sizeof m->h, (size_t)m->plen);
  return 1;
}

/* Next datagram of this type; others (resent HELLOs, beats) are skipped. */
static int fk_want(struct fake *f, uint16_t type, int timeout_ms, struct msg *m)
{
  int i;
  for (i = 0; i < 100; i++) {
    if (!fk_recv(f, timeout_ms, m)) return 0;
    if (m->h.type == type) return 1;
  }
  return 0;
}

static void fk_flush(struct fake *f) { struct msg m; while (fk_recv(f, 20, &m)) {} }

static void fk_send(struct fake *f, uint16_t type, uint32_t session, uint32_t seq, const void *p, uint32_t n)
{
  uint8_t buf[1500];
  struct chs_hdr h;
  h.magic = CHS_MAGIC; h.version = 1; h.type = type; h.session = session; h.seq = seq;
  memcpy(buf, &h, sizeof h);
  if (n) memcpy(buf + sizeof h, p, n);
  sendto(f->fd, buf, sizeof h + n, 0, (struct sockaddr *)&f->peer, f->peerlen);
}

static void fk_ack(struct fake *f, uint32_t session, uint32_t seq, int32_t code, uint32_t epoch, const struct chs_limit *lim)
{
  struct chs_m_ack a;
  memset(&a, 0, sizeof a);
  a.code = code; a.epoch = epoch;
  if (lim) a.limit = *lim;
  fk_send(f, CHS_M_ACK, session, seq, &a, sizeof a);
}

static void fk_event(struct fake *f, uint32_t session, uint32_t epoch, uint8_t type, uint8_t d, uint8_t a, uint8_t detail, const char *app)
{
  struct chs_m_event e;
  memset(&e, 0, sizeof e);
  e.ev.type = type; e.ev.display = d; e.ev.area = a; e.ev.detail = detail;
  if (app) strncpy(e.ev.app, app, 15);
  e.epoch = epoch;
  fk_send(f, CHS_M_EVENT, session, 0, &e, sizeof e);
}

static void pump(chs_t *c, int ms)
{
  int i;
  for (i = 0; i < ms; i += 5) { chs_poll(c, 0); nap(5); }
}

/* Opens the library and plays the service's side of HELLO/WELCOME. */
static int connect_client(struct fake *f, const char *app, uint32_t epoch, uint32_t session)
{
  struct msg m;
  struct chs_m_welcome w;
  f->c = chs_open(app, CHS_ABI);
  CHECK(f->c != NULL);
  if (!f->c) return 0;
  if (!fk_want(f, CHS_M_HELLO, 500, &m)) { CHECK(!"hello"); return 0; }
  memset(&w, 0, sizeof w);
  w.epoch = epoch; w.lease_ms = CHS_LEASE_MS; w.abi = CHS_ABI;
  fk_send(f, CHS_M_WELCOME, session, m.h.seq, &w, sizeof w);
  pump(f->c, 30);
  fk_flush(f);
  return 1;
}

static void rd_hdr(const char *path, struct chs_shm_hdr *h) { int fd = open(path, O_RDONLY); memset(h, 0, sizeof *h); if (fd >= 0) { if (read(fd, h, sizeof *h) < 0) {} close(fd); } }

static void set_taken(const char *path, uint32_t v)
{
  int fd = open(path, O_RDWR);
  if (fd < 0) return;
  /* the way the service does it: the whole header, rewritten at offset 0 */
  struct chs_shm_hdr h;
  if (read(fd, &h, sizeof h) == (ssize_t)sizeof h) {
    h.taken = v;
    if (lseek(fd, 0, SEEK_SET) == 0 && write(fd, &h, sizeof h) < 0) {}
  }
  close(fd);
}

/* A small valid drawing: one triangle, one text line (road) and a bar value. */
static void mk_drawing(struct chs_drawing *d, int bar, const char *road)
{
  memset(d, 0, sizeof *d);
  d->n_poly = 1; d->n_pt = 3; d->n_text = 1; d->bar = (uint8_t)bar;
  d->poly[0].first = 0; d->poly[0].n = 3; d->poly[0].tone = CHS_TONE_ROUTE; d->poly[0].flags = CHS_DRAW_FILLED;
  d->pt[0].x = 10; d->pt[0].y = 0; d->pt[1].x = 20; d->pt[1].y = 20; d->pt[2].x = 0; d->pt[2].y = 20;
  d->text[0].role = CHS_TEXT_ROAD;
  strncpy(d->text[0].text, road, sizeof d->text[0].text - 1);
}

static void sizes(void)
{
  CHECK(sizeof(struct chs_hdr) == 16);
  CHECK(sizeof(struct chs_event) == 20);
  CHECK(sizeof(struct chs_guidance) == 304);
  CHECK(sizeof(struct chs_drawing) == 5216);
  CHECK(sizeof(struct chs_caps) == 232);
  CHECK(sizeof(struct chs_area_info) == 136);
  CHECK(sizeof(struct chs_bitmap_info) == 56);
  CHECK(sizeof(struct chs_limit) == 12);
  CHECK(sizeof(struct chs_m_where) == 12);
  CHECK(sizeof(struct chs_m_draw) == 12);
  CHECK(sizeof(struct chs_m_bitmap) == 28);
  CHECK(sizeof(struct chs_m_video) == 20);
  CHECK(sizeof(struct chs_m_pref) == 192);
  CHECK(sizeof(struct chs_shm_hdr) == 16);
}

static void t_hello_heartbeat(void)
{
  struct fake f;
  struct msg m;
  struct chs_m_hello h;
  struct chs_m_welcome w;
  int i, beats = 0;
  fk_start(&f);
  f.c = chs_open("test-app", CHS_ABI);
  CHECK(f.c != NULL);
  CHECK(chs_open("", CHS_ABI) == NULL);
  CHECK(chs_open("this-name-is-way-too-long", CHS_ABI) == NULL);
  {
    /* a CHS_SHM_DIR longer than the one buffer client and service share (CHS_SHM_DIR_MAX): chs_open says no */
    char longdir[200], *was = getenv("CHS_SHM_DIR"), keep[256];
    snprintf(keep, sizeof keep, "%s", was ? was : "");
    memset(longdir, 'x', sizeof longdir);
    memcpy(longdir, "/tmp/", 5);
    longdir[112] = 0; /* CHS_SHM_DIR_MAX (src/port/chs_port.h): one too many */
    setenv("CHS_SHM_DIR", longdir, 1);
    CHECK(chs_open("long-dir", CHS_ABI) == NULL);
    longdir[111] = 0;
    setenv("CHS_SHM_DIR", longdir, 1);
    {
      chs_t *ok = chs_open("fits", CHS_ABI);
      CHECK(ok != NULL);
      if (ok) chs_close(ok);
    }
    if (was) setenv("CHS_SHM_DIR", keep, 1); else unsetenv("CHS_SHM_DIR");
  }
  CHECK(chs_fd(f.c) >= 0);
  CHECK(fk_want(&f, CHS_M_HELLO, WAIT, &m));
  CHECK(m.h.session == 0 && m.plen == (int)sizeof h);
  memcpy(&h, m.pl, sizeof h);
  CHECK(strcmp(h.app, "test-app") == 0 && h.abi == CHS_ABI && h.pid == (uint32_t)getpid());
  memset(&w, 0, sizeof w);
  w.epoch = 777; w.lease_ms = 3000; w.abi = CHS_ABI;
  fk_send(&f, CHS_M_WELCOME, 0xABCD1234u, m.h.seq, &w, sizeof w);
  pump(f.c, 20);
  fk_flush(&f);
  /* nothing for 500 ms, then a beat only after CHS_BEAT_MS since the last send */
  for (i = 0; i < 95; i++) { chs_poll(f.c, 0); nap(5); }
  CHECK(!fk_recv(&f, 10, &m));
  for (i = 0; i < 160; i++) {
    chs_poll(f.c, 0);
    if (fk_recv(&f, 5, &m) && m.h.type == CHS_M_BEAT) { beats++; CHECK(m.h.session == 0xABCD1234u); CHECK(m.plen == 0); break; }
  }
  CHECK(beats == 1);
  fk_stop(&f);
}

static void t_questions(void)
{
  struct fake f;
  struct msg m;
  struct chs_caps caps, got;
  struct chs_m_area ma;
  struct chs_m_probe mp;
  struct chs_m_pref pr;
  struct chs_area_info ai;
  struct chs_bitmap_info bi;
  char val[32];
  struct chs_m_where wh;
  fk_start(&f);
  CHECK(connect_client(&f, "q", 5, 0x11));

  /* caps */
  CHECK(chs_caps(f.c, &got) == CHS_E_PENDING);
  CHECK(fk_want(&f, CHS_M_CAPS_REQ, WAIT, &m));
  memset(&caps, 0, sizeof caps);
  caps.size = sizeof caps; caps.generation = 3;
  strcpy(caps.family, "test-family");
  caps.display[CHS_DISPLAY_HUD].installed = 1;
  caps.display[CHS_DISPLAY_HUD].area[CHS_AREA_SIDE].installed = CHS_KIND_DRAWING | CHS_KIND_VIDEO;
  caps.display[CHS_DISPLAY_HUD].area[CHS_AREA_SIDE].allowed = CHS_KIND_DRAWING;
  caps.display[CHS_DISPLAY_HUD].area[CHS_AREA_GUIDANCE].installed = CHS_KIND_GUIDANCE;
  caps.display[CHS_DISPLAY_HUD].area[CHS_AREA_GUIDANCE].allowed = CHS_KIND_GUIDANCE;
  fk_send(&f, CHS_M_CAPS, 0, m.h.seq, &caps, sizeof caps);
  pump(f.c, 30);
  CHECK(chs_caps(f.c, &got) == CHS_OK);
  CHECK(strcmp(got.family, "test-family") == 0 && got.generation == 3);
  /* the cached caps make a claim that can never show fail at once */
  CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_BITMAP, 0) == CHS_E_UNSUPPORTED);
  CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_VIDEO, 0) == CHS_E_NOT_ALLOWED);
  CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_DRAWING, 0) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_CLAIM, WAIT, &m));
  /* CAPS_CHANGED: event for the app and a new question */
  fk_event(&f, 0x11, 5, CHS_EV_CAPS_CHANGED, 0, 0, 4, 0);
  pump(f.c, 30);
  {
    struct chs_event ev;
    CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_CAPS_CHANGED && ev.detail == 4);
  }
  CHECK(fk_want(&f, CHS_M_CAPS_REQ, WAIT, &m));

  /* area info */
  CHECK(chs_area_info(f.c, 1, 2, &ai) == CHS_E_PENDING);
  CHECK(chs_area_info(f.c, 5, 0, &ai) == CHS_E_ARG);
  CHECK(fk_want(&f, CHS_M_AREA_REQ, WAIT, &m));
  memcpy(&wh, m.pl, sizeof wh);
  CHECK(wh.display == 1 && wh.area == 2);
  memset(&ma, 0, sizeof ma);
  ma.display = 1; ma.area = 2; ma.info.width = 320; ma.info.height = 240; ma.info.source = CHS_SRC_PROFILE;
  fk_send(&f, CHS_M_AREA, 0, m.h.seq, &ma, sizeof ma);
  pump(f.c, 30);
  CHECK(chs_area_info(f.c, 1, 2, &ai) == CHS_OK && ai.width == 320 && ai.height == 240);

  /* probe: profile figures first, measured ones replace them */
  CHECK(chs_bitmap_probe(f.c, 1, 2, &bi) == CHS_E_PENDING);
  CHECK(fk_want(&f, CHS_M_PROBE_REQ, WAIT, &m));
  memset(&mp, 0, sizeof mp);
  mp.display = 1; mp.area = 2; mp.final = 0; mp.info.supported = 1; mp.info.nominal.w = 100; mp.info.source = CHS_SRC_PROFILE;
  fk_send(&f, CHS_M_PROBE, 0, m.h.seq, &mp, sizeof mp);
  pump(f.c, 30);
  CHECK(chs_bitmap_probe(f.c, 1, 2, &bi) == CHS_OK && bi.nominal.w == 100 && bi.source == CHS_SRC_PROFILE);
  mp.final = 1; mp.info.nominal.w = 90; mp.info.source = CHS_SRC_MEASURED;
  fk_send(&f, CHS_M_PROBE, 0, m.h.seq, &mp, sizeof mp);
  pump(f.c, 30);
  CHECK(chs_bitmap_probe(f.c, 1, 2, &bi) == CHS_OK && bi.nominal.w == 90 && bi.source == CHS_SRC_MEASURED);
  mp.final = 0; mp.info.nominal.w = 100; mp.info.source = CHS_SRC_PROFILE; /* a late profile answer must not win */
  fk_send(&f, CHS_M_PROBE, 0, m.h.seq, &mp, sizeof mp);
  pump(f.c, 30);
  CHECK(chs_bitmap_probe(f.c, 1, 2, &bi) == CHS_OK && bi.nominal.w == 90);

  /* preferences */
  CHECK(chs_pref_get(f.c, "Bad Key", val, sizeof val) == CHS_E_ARG);
  CHECK(chs_pref_get(f.c, "order_hud_guidance", val, sizeof val) == CHS_E_PENDING);
  CHECK(fk_want(&f, CHS_M_PREF_GET, WAIT, &m));
  memcpy(&pr, m.pl, sizeof pr);
  CHECK(strcmp(pr.key, "order_hud_guidance") == 0);
  strcpy(pr.value, "carplay nbt-aad");
  fk_send(&f, CHS_M_PREF, 0x11, m.h.seq, &pr, sizeof pr);
  pump(f.c, 30);
  CHECK(chs_pref_get(f.c, "order_hud_guidance", val, sizeof val) == CHS_OK && strcmp(val, "carplay nbt-aad") == 0);
  CHECK(chs_pref_get(f.c, "order_hud_guidance", val, 5) == CHS_OK && strcmp(val, "carp") == 0);
  CHECK(chs_pref_set(f.c, "off_x", "1") == CHS_OK);
  CHECK(fk_want(&f, CHS_M_PREF_SET, WAIT, &m));
  memcpy(&pr, m.pl, sizeof pr);
  CHECK(strcmp(pr.key, "off_x") == 0 && strcmp(pr.value, "1") == 0);
  fk_stop(&f);
}

static void t_restart(void)
{
  struct fake f;
  struct msg m;
  struct chs_m_where wh;
  struct chs_m_draw md;
  struct chs_guidance g;
  struct chs_drawing *dr = calloc(1, sizeof *dr);
  struct chs_m_welcome wl;
  struct chs_event ev;
  int round, got_claim, got_urg, got_g, got_w;
  fk_start(&f);
  CHECK(connect_client(&f, "r", 100, 0x1001));
  CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_DRAWING, 0) == CHS_OK);
  CHECK(chs_claim(f.c, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE, CHS_CLAIM_EXTENDED) == CHS_OK);
  CHECK(chs_urgent(f.c, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, CHS_URGENT_HIGH, 20000) == CHS_OK);
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE; g.maneuver = CHS_MAN_TURN; g.distance_m = 350; strcpy(g.road, "Main Street");
  CHECK(chs_guidance(f.c, &g) == CHS_OK);
  mk_drawing(dr, 42, "Main Street");
  CHECK(chs_draw(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, dr) == CHS_OK);
  CHECK(chs_draw(f.c, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, dr) == CHS_OK);
  CHECK(chs_draw(f.c, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, NULL) == CHS_OK); /* removed again: not resent */
  CHECK(chs_draw(f.c, 5, 0, dr) == CHS_E_ARG);
  /* first the live messages: session, content and the URGENT cut to 15 s */
  CHECK(fk_want(&f, CHS_M_CLAIM, WAIT, &m) && m.h.session == 0x1001);
  CHECK(fk_want(&f, CHS_M_URGENT, WAIT, &m));
  memcpy(&wh, m.pl, sizeof wh);
  CHECK(wh.level == CHS_URGENT_HIGH && wh.ms == 15000);
  CHECK(fk_want(&f, CHS_M_DRAW, WAIT, &m));
  fk_flush(&f);

  for (round = 0; round < 2; round++) {
    /* round 0: a new epoch in an ACK. round 1: ACK NOSVC, same epoch. */
    uint32_t epoch = round ? 200 : 200;
    uint32_t session = round ? 0x3003 : 0x2002;
    if (round == 0) fk_ack(&f, 0x1001, 1, CHS_OK, 200, 0);
    else fk_ack(&f, 0x2002, 1, CHS_E_NOSVC, 200, 0);
    pump(f.c, 30);
    CHECK(fk_want(&f, CHS_M_HELLO, WAIT, &m));
    memset(&wl, 0, sizeof wl);
    wl.epoch = epoch; wl.lease_ms = 3000; wl.abi = CHS_ABI;
    fk_send(&f, CHS_M_WELCOME, session, m.h.seq, &wl, sizeof wl);
    pump(f.c, 30);
    got_claim = got_urg = got_g = got_w = 0;
    {
      int k, claims = 0;
      for (k = 0; k < 30 && fk_recv(&f, 100, &m); k++) {
        CHECK(m.h.session == session);
        if (m.h.type == CHS_M_CLAIM) {
          memcpy(&wh, m.pl, sizeof wh);
          claims++;
          if (wh.display == CHS_DISPLAY_HUD && wh.area == CHS_AREA_SIDE) CHECK(wh.kinds == CHS_KIND_DRAWING);
          if (wh.display == CHS_DISPLAY_CLUSTER && wh.area == CHS_AREA_GUIDANCE) CHECK(wh.flags == CHS_CLAIM_EXTENDED);
        }
        if (m.h.type == CHS_M_URGENT) { memcpy(&wh, m.pl, sizeof wh); got_urg = wh.level == CHS_URGENT_HIGH && wh.ms <= 15000 && wh.ms > 10000; }
        if (m.h.type == CHS_M_GUIDANCE) {
          struct chs_guidance rg;
          CHECK(m.plen == (int)sizeof rg);
          memcpy(&rg, m.pl, sizeof rg);
          got_g = rg.distance_m == 350 && strcmp(rg.road, "Main Street") == 0;
        }
        if (m.h.type == CHS_M_DRAW) {
          struct chs_shm_hdr hh;
          char dp[300];
          memcpy(&md, m.pl, sizeof md);
          CHECK(md.display == CHS_DISPLAY_HUD && md.area == CHS_AREA_SIDE && !md.remove); /* the removed one is not replayed */
          snprintf(dp, sizeof dp, "%s/clusterhud-%08x-%u%ud", shmdir, session, md.display, md.area);
          rd_hdr(dp, &hh);
          CHECK(hh.magic == CHS_MAGIC && hh.bytes == sizeof *dr && hh.frame == md.frame && md.bytes == sizeof *dr);
          got_w = 1;
        }
      }
      got_claim = claims == 2;
    }
    CHECK(got_claim && got_urg && got_g && got_w);
    CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_RESTARTED);
    CHECK(chs_poll(f.c, &ev) == 0);
  }
  free(dr);
  fk_stop(&f);
}

/* chs_claim: refused at once when the caps are known, accepted and refused later (CHS_EV_REFUSED) when they are not */
static void t_claim_refusal(void)
{
  struct fake f;
  struct msg m;
  struct chs_event ev;
  fk_start(&f);
  CHECK(connect_client(&f, "cr", 5, 0x31));
  /* no caps answer yet: accepted, sent, and the service's refusal comes back as an event with the same code */
  CHECK(chs_claim(f.c, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE, 0) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_CLAIM, WAIT, &m));
  fk_ack(&f, 0x31, m.h.seq, CHS_E_UNSUPPORTED, 5, 0);
  pump(f.c, 30);
  CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_REFUSED && ev.display == CHS_DISPLAY_CLUSTER &&
        ev.area == CHS_AREA_GUIDANCE && ev.detail == (uint8_t)-CHS_E_UNSUPPORTED && strcmp(ev.app, "claim") == 0);
  CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_DRAWING, 0) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_CLAIM, WAIT, &m));
  fk_ack(&f, 0x31, m.h.seq, CHS_E_OFF, 5, 0);
  pump(f.c, 30);
  CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_REFUSED && ev.display == CHS_DISPLAY_HUD && ev.area == CHS_AREA_SIDE &&
        ev.detail == (uint8_t)-CHS_E_OFF && strcmp(ev.app, "claim") == 0);
  /* with caps known the call itself says no and nothing is sent */
  {
    struct chs_caps caps, got;
    CHECK(chs_caps(f.c, &got) == CHS_E_PENDING);
    CHECK(fk_want(&f, CHS_M_CAPS_REQ, WAIT, &m));
    memset(&caps, 0, sizeof caps);
    caps.size = sizeof caps;
    caps.display[CHS_DISPLAY_HUD].installed = 1;
    caps.display[CHS_DISPLAY_HUD].area[CHS_AREA_GUIDANCE].installed = CHS_KIND_GUIDANCE;
    caps.display[CHS_DISPLAY_HUD].area[CHS_AREA_GUIDANCE].allowed = 0;
    fk_send(&f, CHS_M_CAPS, 0, m.h.seq, &caps, sizeof caps);
    pump(f.c, 30);
    fk_flush(&f);
    CHECK(chs_claim(f.c, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE, 0) == CHS_E_UNSUPPORTED);
    CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE, 0) == CHS_E_NOT_ALLOWED);
    CHECK(!fk_want(&f, CHS_M_CLAIM, 100, &m));
  }
  fk_stop(&f);
}

/* guidance: every call goes out (so an app repeating its state keeps it fresh in the service); the library never repeats it
 * by itself, the heartbeat does not count */
static void t_guidance_repeat(void)
{
  struct fake f;
  struct msg m;
  struct chs_guidance g;
  int i, n = 0;
  fk_start(&f);
  CHECK(connect_client(&f, "gr", 5, 0x32));
  CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_GUIDANCE, CHS_KIND_GUIDANCE, 0) == CHS_OK);
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE;
  g.distance_m = 300;
  fk_flush(&f);
  for (i = 0; i < 3; i++) {
    CHECK(chs_guidance(f.c, &g) == CHS_OK);
    CHECK(fk_want(&f, CHS_M_GUIDANCE, WAIT, &m));
  }
  /* the app stops calling: beats only, for more than a beat period */
  for (i = 0; i < 1300; i += 5) {
    chs_poll(f.c, 0);
    nap(5);
  }
  while (fk_recv(&f, 20, &m)) n += m.h.type == CHS_M_GUIDANCE;
  CHECK(n == 0);
  fk_stop(&f);
}

static void t_events(void)
{
  struct fake f;
  struct chs_event ev;
  int i;
  fk_start(&f);
  CHECK(connect_client(&f, "e", 9, 0x77));
  fk_event(&f, 0x77, 9, CHS_EV_OWNED, 1, 2, 0x08, 0);
  fk_event(&f, 0x77, 9, CHS_EV_PREEMPTED, 1, 2, 0, "other-app");
  fk_event(&f, 0x77, 9, CHS_EV_FACTORY, 0, 0, 1, 0);
  fk_event(&f, 0x77, 9, CHS_EV_RESUMED, 1, 2, 0x08, 0);
  fk_event(&f, 0x77, 9, CHS_EV_REFUSED, 1, 0, 4, "guidance");
  nap(30);
  CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_OWNED && ev.display == 1 && ev.area == 2 && ev.detail == 8);
  CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_PREEMPTED && strcmp(ev.app, "other-app") == 0);
  /* the service's REFUSED names the call; passed through as it is */
  CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_FACTORY && ev.detail == 1);
  CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_RESUMED);
  CHECK(chs_poll(f.c, &ev) == 1 && ev.type == CHS_EV_REFUSED && strcmp(ev.app, "guidance") == 0 && ev.detail == 4);
  CHECK(chs_poll(f.c, &ev) == 0);
  /* the ring keeps the newest 16 */
  for (i = 0; i < 20; i++) fk_event(&f, 0x77, 9, CHS_EV_OWNED, 0, 0, (uint8_t)i, 0);
  nap(50);
  CHECK(chs_poll(f.c, &ev) == 1 && ev.detail == 4);
  fk_stop(&f);
}

static void t_bitmap(void)
{
  struct fake f;
  struct msg m;
  struct chs_m_bitmap mb;
  struct chs_bitmap b;
  struct chs_video v;
  struct chs_m_video mv;
  struct chs_shm_hdr h;
  struct chs_limit lim, got;
  struct chs_event ev;
  uint32_t px[20], i; /* 8 x 2 pixels, and the extra bytes a row stride of 40 reaches */
  uint8_t raw[40];
  char path[300];
  int fd;
  fk_start(&f);
  CHECK(connect_client(&f, "b", 1, 0x00ABCDEF));
  snprintf(path, sizeof path, "%s/clusterhud-00abcdef-12", shmdir);
  for (i = 0; i < 20; i++) px[i] = 0xFF000000u | i;
  memset(&b, 0, sizeof b);
  b.x = -5; b.y = 3; b.w = 8; b.h = 2; b.format = CHS_PIX_ARGB8888; b.flags = CHS_BMP_EXTENDED; b.pixels = px;
  CHECK(chs_bitmap(f.c, 1, 2, &b) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_BITMAP, WAIT, &m) && m.plen == (int)sizeof mb);
  memcpy(&mb, m.pl, sizeof mb);
  CHECK(mb.display == 1 && mb.area == 2 && mb.x == -5 && mb.y == 3 && mb.w == 8 && mb.h == 2);
  CHECK(mb.frame == 1 && mb.bytes == 64 && mb.stride == 32 && mb.remove == 0 && (mb.flags & CHS_BMP_EXTENDED));
  rd_hdr(path, &h);
  CHECK(h.magic == CHS_MAGIC && h.frame == 1 && h.bytes == 64 && h.taken == 0);
  fd = open(path, O_RDONLY);
  CHECK(fd >= 0);
  if (fd >= 0) {
    uint32_t back[16];
    CHECK(pread(fd, back, 64, 16) == 64 && memcmp(back, px, 64) == 0);
    close(fd);
  }
  { struct stat st; CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0644 && st.st_size == 16 + 64); }
  /* the service has not taken it: busy; once it has, the next goes out with frame 2 */
  CHECK(chs_bitmap(f.c, 1, 2, &b) == CHS_E_BUSY);
  set_taken(path, 1);
  px[0] = 0x11223344u;
  CHECK(chs_bitmap(f.c, 1, 2, &b) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_BITMAP, WAIT, &m));
  memcpy(&mb, m.pl, sizeof mb);
  CHECK(mb.frame == 2);
  rd_hdr(path, &h);
  CHECK(h.frame == 2 && h.taken == 1);
  /* stride larger than the row: rows land stride apart, file ends with the last row */
  set_taken(path, 2);
  b.stride = 40;
  CHECK(chs_bitmap(f.c, 1, 2, &b) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_BITMAP, WAIT, &m));
  memcpy(&mb, m.pl, sizeof mb);
  CHECK(mb.stride == 40 && mb.bytes == 40 + 32 && mb.frame == 3);
  fd = open(path, O_RDONLY);
  CHECK(fd >= 0);
  if (fd >= 0) { /* written in one run after the header, rows as they lie in the caller's buffer */
    uint32_t back[18];
    CHECK(pread(fd, back, 72, 16) == 72 && memcmp(back, px, 72) == 0);
    close(fd);
  }
  rd_hdr(path, &h);
  CHECK(h.magic == CHS_MAGIC && h.frame == 3 && h.bytes == 72);
  b.stride = 0;
  /* remove */
  b.pixels = NULL;
  CHECK(chs_bitmap(f.c, 1, 2, &b) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_BITMAP, WAIT, &m));
  memcpy(&mb, m.pl, sizeof mb);
  CHECK(mb.remove == 1);
  /* arguments */
  b.pixels = px; b.w = 0;
  CHECK(chs_bitmap(f.c, 1, 2, &b) == CHS_E_ARG);
  b.w = 8;
  CHECK(chs_bitmap(f.c, 3, 2, &b) == CHS_E_ARG);
  b.w = 4000; b.h = 4000;
  CHECK(chs_bitmap(f.c, 1, 2, &b) == CHS_E_TOO_BIG);
  CHECK(chs_last_limit(f.c, &got) == CHS_OK && got.what == CHS_LIM_BYTES && got.limit == 8 * 1024 * 1024 - 16);

  /* TOO_BIG from the service: limit and a REFUSED event */
  b.w = 8; b.h = 2;
  set_taken(path, 3);
  CHECK(chs_bitmap(f.c, 1, 2, &b) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_BITMAP, WAIT, &m));
  memset(&lim, 0, sizeof lim);
  lim.what = CHS_LIM_WIDTH; lim.limit = 6; lim.asked = 8;
  fk_ack(&f, 0x00ABCDEF, m.h.seq, CHS_E_TOO_BIG, 1, &lim);
  pump(f.c, 30);
  memset(&got, 0, sizeof got);
  CHECK(chs_last_limit(f.c, &got) == CHS_OK && got.what == CHS_LIM_WIDTH && got.limit == 6 && got.asked == 8);
  while (chs_poll(f.c, &ev) == 1 && ev.type != CHS_EV_REFUSED) {}
  CHECK(ev.type == CHS_EV_REFUSED && ev.display == 1 && ev.area == 2 && ev.detail == (uint8_t)-CHS_E_TOO_BIG && strcmp(ev.app, "bitmap") == 0);

  /* video goes through the same file */
  set_taken(path, 4);
  memset(raw, 0xAB, sizeof raw);
  memset(&v, 0, sizeof v);
  v.codec = CHS_CODEC_H264_ANNEXB; v.flags = CHS_VID_KEYFRAME; v.w = 64; v.h = 32; v.pts_ms = 1234; v.bytes = sizeof raw; v.data = raw;
  CHECK(chs_video(f.c, 1, 2, &v) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_VIDEO, WAIT, &m) && m.plen == (int)sizeof mv);
  memcpy(&mv, m.pl, sizeof mv);
  CHECK(mv.codec == CHS_CODEC_H264_ANNEXB && mv.bytes == 40 && mv.pts_ms == 1234 && mv.frame == 5 && mv.w == 64);
  CHECK(chs_video(f.c, 1, 2, &v) == CHS_E_BUSY);
  v.data = NULL; v.bytes = 0; v.flags = CHS_VID_END;
  CHECK(chs_video(f.c, 1, 2, &v) == CHS_OK);
  fk_stop(&f);
  { struct stat st; CHECK(stat(path, &st) != 0); } /* removed at close */
}

/* chs_draw: file and message, local checks, BUSY, removal, and a refusal with its limit */
static void t_draw(void)
{
  struct fake f;
  struct msg m;
  struct chs_m_draw md;
  struct chs_shm_hdr h;
  struct chs_drawing *d = calloc(1, sizeof *d), back;
  struct chs_limit lim, got;
  struct chs_caps caps, gc;
  struct chs_m_area ma;
  struct chs_event ev;
  char path[300];
  int fd;
  fk_start(&f);
  CHECK(connect_client(&f, "dr", 1, 0x00ABCDEF));
  snprintf(path, sizeof path, "%s/clusterhud-00abcdef-12d", shmdir);
  mk_drawing(d, 100, "Main St");
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_DRAW, WAIT, &m) && m.plen == (int)sizeof md);
  memcpy(&md, m.pl, sizeof md);
  CHECK(md.display == 1 && md.area == 2 && md.remove == 0 && md.frame == 1 && md.bytes == sizeof *d);
  rd_hdr(path, &h);
  CHECK(h.magic == CHS_MAGIC && h.frame == 1 && h.bytes == sizeof *d && h.taken == 0);
  fd = open(path, O_RDONLY);
  CHECK(fd >= 0);
  if (fd >= 0) {
    CHECK(pread(fd, &back, sizeof back, 16) == (ssize_t)sizeof back && memcmp(&back, d, sizeof back) == 0);
    close(fd);
  }
  /* the service has not taken it: busy; the stored drawing stays the old one */
  mk_drawing(d, 7, "Other");
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_E_BUSY);
  set_taken(path, 1);
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_DRAW, WAIT, &m));
  memcpy(&md, m.pl, sizeof md);
  CHECK(md.frame == 2);
  /* a bitmap file of the same area is a different file */
  { struct stat st; char bp[300]; snprintf(bp, sizeof bp, "%s/clusterhud-00abcdef-12", shmdir); CHECK(stat(bp, &st) != 0); }

  /* local checks, nothing is sent */
  fk_flush(&f);
  set_taken(path, 2);
  CHECK(chs_draw(f.c, 3, 2, d) == CHS_E_ARG);
  CHECK(chs_draw(f.c, 1, 3, d) == CHS_E_ARG);
  d->n_poly = CHS_DRAW_POLYS + 1;
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_E_TOO_BIG);
  CHECK(chs_last_limit(f.c, &got) == CHS_OK && got.what == CHS_LIM_POLYS && got.limit == CHS_DRAW_POLYS);
  mk_drawing(d, 7, "x");
  d->poly[0].n = 0;
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_E_ARG);
  mk_drawing(d, 7, "x");
  d->poly[0].first = 2; d->poly[0].n = 3; /* points beyond n_pt */
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_E_ARG);
  mk_drawing(d, 7, "x");
  d->poly[0].tone = 9;
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_E_ARG);
  mk_drawing(d, 7, "x");
  d->text[0].role = 9;
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_E_ARG);
  CHECK(!fk_want(&f, CHS_M_DRAW, 100, &m));

  /* with the area known the library says no itself, with the limit */
  CHECK(chs_caps(f.c, &gc) == CHS_E_PENDING);
  CHECK(fk_want(&f, CHS_M_CAPS_REQ, WAIT, &m));
  memset(&caps, 0, sizeof caps);
  caps.size = sizeof caps;
  caps.display[1].installed = 1;
  caps.display[1].area[2].installed = CHS_KIND_DRAWING;
  caps.display[1].area[2].allowed = CHS_KIND_DRAWING;
  caps.display[1].area[0].installed = CHS_KIND_GUIDANCE;
  caps.display[1].area[0].allowed = CHS_KIND_GUIDANCE;
  fk_send(&f, CHS_M_CAPS, 0, m.h.seq, &caps, sizeof caps);
  pump(f.c, 30);
  fk_flush(&f);
  {
    struct chs_area_info ai;
    memset(&ma, 0, sizeof ma);
    ma.display = 1; ma.area = 2; ma.info.width = 100; ma.info.height = 50; ma.info.installed = CHS_KIND_DRAWING; ma.info.allowed = CHS_KIND_DRAWING; ma.info.bar = 1;
    ma.info.poly_count = 2; ma.info.poly_points = 8; ma.info.text_roles = 1u << CHS_TEXT_ROAD;
    /* the library asked for the area at the first chs_draw() */
    fk_send(&f, CHS_M_AREA, 0, 0, &ma, sizeof ma);
    pump(f.c, 30);
    CHECK(chs_area_info(f.c, 1, 2, &ai) == CHS_OK && ai.poly_count == 2);
  }
  fk_flush(&f);
  mk_drawing(d, 7, "x");
  d->n_poly = 3; d->n_pt = 9;
  d->poly[0].n = 3; d->poly[1].first = 3; d->poly[1].n = 3; d->poly[2].first = 6; d->poly[2].n = 3;
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_E_TOO_BIG);
  CHECK(chs_last_limit(f.c, &got) == CHS_OK && got.what == CHS_LIM_POLYS && got.limit == 2 && got.asked == 3);
  mk_drawing(d, 7, "x");
  d->text[0].role = CHS_TEXT_LINE1; /* the area has only the road */
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_E_UNSUPPORTED);
  CHECK(chs_last_limit(f.c, &got) == CHS_OK && got.what == CHS_LIM_TEXT);
  /* an empty line the area lacks is ignored, a bar value where the unit has no bar is refused */
  d->text[0].text[0] = 0;
  set_taken(path, 2);
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_DRAW, WAIT, &m));
  set_taken(path, 3);
  fk_flush(&f);
  {
    struct chs_area_info nb;
    memset(&ma, 0, sizeof ma);
    ma.display = 1; ma.area = 1; ma.info.installed = CHS_KIND_DRAWING; ma.info.allowed = CHS_KIND_DRAWING;
    ma.info.text_roles = 1u << CHS_TEXT_LINE1; /* text lines only: 0 x 0, no bar */
    fk_send(&f, CHS_M_AREA, 0, 0, &ma, sizeof ma);
    pump(f.c, 30);
    CHECK(chs_area_info(f.c, 1, 1, &nb) == CHS_OK);
    mk_drawing(d, 7, "x");
    d->text[0].role = CHS_TEXT_LINE1;
    CHECK(chs_draw(f.c, 1, 1, d) == CHS_E_UNSUPPORTED); /* a bar value, and polygons on a text-only area */
    d->bar = CHS_DRAW_NO_BAR;
    CHECK(chs_draw(f.c, 1, 1, d) == CHS_E_UNSUPPORTED);
    CHECK(chs_last_limit(f.c, &got) == CHS_OK && got.what == CHS_LIM_POLYS && got.limit == 0 && got.asked == 1);
    d->n_poly = 0; d->n_pt = 0;
    CHECK(chs_draw(f.c, 1, 1, d) == CHS_OK); /* text only */
    CHECK(fk_want(&f, CHS_M_DRAW, WAIT, &m));
  }
  fk_flush(&f);
  set_taken(path, 3);
  CHECK(!fk_want(&f, CHS_M_DRAW, 100, &m));

  /* a refusal from the service: limit and a REFUSED event, the stored drawing is gone */
  mk_drawing(d, 7, "x");
  CHECK(chs_draw(f.c, 1, 2, d) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_DRAW, WAIT, &m));
  memset(&lim, 0, sizeof lim);
  lim.what = CHS_LIM_POINTS; lim.limit = 2; lim.asked = 3;
  fk_ack(&f, 0x00ABCDEF, m.h.seq, CHS_E_TOO_BIG, 1, &lim);
  pump(f.c, 30);
  memset(&got, 0, sizeof got);
  CHECK(chs_last_limit(f.c, &got) == CHS_OK && got.what == CHS_LIM_POINTS && got.limit == 2 && got.asked == 3);
  while (chs_poll(f.c, &ev) == 1 && ev.type != CHS_EV_REFUSED) {}
  CHECK(ev.type == CHS_EV_REFUSED && ev.display == 1 && ev.area == 2 && ev.detail == (uint8_t)-CHS_E_TOO_BIG && strcmp(ev.app, "draw") == 0);

  /* removal */
  set_taken(path, 3);
  CHECK(chs_draw(f.c, 1, 2, NULL) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_DRAW, WAIT, &m));
  memcpy(&md, m.pl, sizeof md);
  CHECK(md.remove == 1);
  free(d);
  fk_stop(&f);
  { struct stat st; CHECK(stat(path, &st) != 0); } /* removed at close */
}

/* guidance needs no claim; a drawing sent before WELCOME goes out with it */
static void t_guidance_noclaim(void)
{
  struct fake f;
  struct msg m, w2;
  struct chs_guidance g;
  struct chs_drawing *d = calloc(1, sizeof *d);
  struct chs_m_welcome w;
  int got_d = 0, k;
  fk_start(&f);
  f.c = chs_open("gn", CHS_ABI);
  CHECK(f.c != NULL);
  CHECK(fk_want(&f, CHS_M_HELLO, WAIT, &m));
  mk_drawing(d, 5, "Early");
  CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_DRAWING, 0) == CHS_OK);
  CHECK(chs_draw(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, d) == CHS_OK);
  memset(&w, 0, sizeof w);
  w.epoch = 4; w.lease_ms = CHS_LEASE_MS; w.abi = CHS_ABI;
  fk_send(&f, CHS_M_WELCOME, 0x55, m.h.seq, &w, sizeof w);
  pump(f.c, 30);
  for (k = 0; k < 20 && fk_recv(&f, 100, &w2); k++) if (w2.h.type == CHS_M_DRAW && w2.h.session == 0x55) got_d = 1;
  CHECK(got_d);
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE; g.distance_m = 100;
  CHECK(chs_guidance(f.c, &g) == CHS_OK); /* no GUIDANCE claim held */
  CHECK(fk_want(&f, CHS_M_GUIDANCE, WAIT, &m));
  free(d);
  fk_stop(&f);
}

/* chs_from_androidx: the androidx.car.app Maneuver.TYPE_* numbers */
static void t_androidx(void)
{
  struct chs_guidance g;
  uint16_t t;
  int ok = 0;
  memset(&g, 0, sizeof g);
  CHECK(chs_from_androidx(&g, 7, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_TURN && g.direction == CHS_DIR_LEFT);
  CHECK(chs_from_androidx(&g, 8, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_TURN && g.direction == CHS_DIR_RIGHT);
  CHECK(chs_from_androidx(&g, 5, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_TURN && g.direction == CHS_DIR_LEFT && g.sharpness == CHS_SHARP_SLIGHT);
  CHECK(chs_from_androidx(&g, 10, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_TURN && g.direction == CHS_DIR_RIGHT && g.sharpness == CHS_SHARP_SHARP);
  CHECK(chs_from_androidx(&g, 11, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_UTURN);
  CHECK(chs_from_androidx(&g, 25, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_FORK);
  CHECK(chs_from_androidx(&g, 27, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_MERGE);
  CHECK(chs_from_androidx(&g, 33, 90, 2, 0) == 0 && g.maneuver == CHS_MAN_ROUNDABOUT && g.exit_number == 2);
  CHECK(chs_from_androidx(&g, 36, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_CONTINUE);
  CHECK(chs_from_androidx(&g, 39, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_ARRIVE);
  CHECK(chs_from_androidx(&g, 1, 0, 0, 0) == 0 && g.maneuver == CHS_MAN_DEPART);
  CHECK(chs_from_androidx(&g, 0, 0, 0, 0) == CHS_E_ARG && g.maneuver == CHS_MAN_NONE);
  CHECK(chs_from_androidx(&g, 30, 0, 0, 0) == CHS_E_ARG && g.maneuver == CHS_MAN_NONE);
  CHECK(chs_from_androidx(&g, 31, 0, 0, 0) == CHS_E_ARG);
  CHECK(chs_from_androidx(&g, 51, 0, 0, 0) == CHS_E_ARG);
  CHECK(chs_from_androidx(&g, 60000, 0, 0, 0) == CHS_E_ARG);
  CHECK(chs_from_androidx(&g, 3, 0, 0, 0) == 0);
  /* every defined number maps, the others do not */
  for (t = 0; t <= 50; t++) if (chs_from_androidx(&g, t, 0, 1, 0) == 0) ok++;
  CHECK(ok == 48);
}

static void t_strings(void)
{
  struct fake f;
  struct msg m;
  struct chs_guidance g, rg;
  struct chs_m_draw md;
  struct chs_drawing *dr = calloc(1, sizeof *dr), back;
  char s[100], dp[300];
  int fd;
  unsigned i;
  fk_start(&f);
  CHECK(connect_client(&f, "s", 1, 0x42));
  /* the two bytes of e-acute start at 94: byte 95 would be the NUL position, so the character is dropped */
  memset(&g, 0, sizeof g);
  memset(g.road, 'a', 94);
  g.road[94] = (char)0xC3; g.road[95] = (char)0xA9;
  memset(g.now_road, 'b', sizeof g.now_road); /* no NUL at all */
  strcpy(g.dist_text, "1.4");
  CHECK(chs_guidance(f.c, &g) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_GUIDANCE, WAIT, &m));
  memcpy(&rg, m.pl, sizeof rg);
  CHECK(strlen(rg.road) == 94 && rg.road[93] == 'a');
  CHECK(strlen(rg.now_road) == 95);
  CHECK(strcmp(rg.dist_text, "1.4") == 0);
  /* a 3-byte character that fits exactly stays */
  memset(&g, 0, sizeof g);
  memset(g.road, 'a', 92);
  g.road[92] = (char)0xE2; g.road[93] = (char)0x82; g.road[94] = (char)0xAC;
  CHECK(chs_guidance(f.c, &g) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_GUIDANCE, WAIT, &m));
  memcpy(&rg, m.pl, sizeof rg);
  CHECK(strlen(rg.road) == 95);
  /* a drawing text: 94 bytes + a 2-byte character reach 96 > 95 */
  CHECK(chs_claim(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_DRAWING, 0) == CHS_OK);
  fk_flush(&f);
  for (i = 0; i < 94; i++) s[i] = 'x';
  s[94] = (char)0xC3; s[95] = (char)0xA9; s[96] = 'z'; s[97] = 0;
  mk_drawing(dr, 1, s);
  dr->text[0].role = CHS_TEXT_ROAD;
  CHECK(chs_draw(f.c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, dr) == CHS_OK);
  CHECK(fk_want(&f, CHS_M_DRAW, WAIT, &m));
  memcpy(&md, m.pl, sizeof md);
  snprintf(dp, sizeof dp, "%s/clusterhud-00000042-%u%ud", shmdir, md.display, md.area);
  fd = open(dp, O_RDONLY);
  CHECK(fd >= 0);
  if (fd >= 0) {
    CHECK(pread(fd, &back, sizeof back, 16) == (ssize_t)sizeof back);
    CHECK(strlen(back.text[0].text) == 94);
    close(fd);
  }
  free(dr);
  /* long preference value cut for a small buffer */
  fk_stop(&f);
}

static void t_spawn_nosvc(void)
{
  struct fake f;
  struct msg m;
  char script[300], flag[300];
  FILE *fp;
  struct stat st;
  int i;
  long t_open;
  struct chs_caps caps;
  fk_start(&f);
  snprintf(script, sizeof script, "%s/fake-svc.sh", shmdir);
  snprintf(flag, sizeof flag, "%s/spawned", shmdir);
  fp = fopen(script, "w");
  fprintf(fp, "#!/bin/sh\necho $$ > \"%s/pid\"\n: > \"%s\"\n", shmdir, flag);
  fclose(fp);
  chmod(script, 0755);
  setenv("CHS_SVC_BIN", script, 1);
  t_open = mono_ms();
  f.c = chs_open("sp", CHS_ABI);
  CHECK(fk_want(&f, CHS_M_HELLO, WAIT, &m));
  /* silence: HELLO is repeated, the service is started once after 300 ms (the library's own monotonic clock, started at
   * chs_open). "Not yet" can only be told while the test itself is well inside that time: on a loaded machine the loop below
   * may have taken longer, and then the service may rightly be there already. */
  for (i = 0; i < 40; i++) { chs_poll(f.c, 0); nap(5); }
  if (mono_ms() - t_open < 280) CHECK(stat(flag, &st) != 0);
  /* then: it is started, whenever the machine gets to it */
  for (i = 0; i < 1000 * chs_test_slack() && stat(flag, &st) != 0; i++) { chs_poll(f.c, 0); nap(10); }
  CHECK(stat(flag, &st) == 0);
  CHECK(chs_claim(f.c, 0, 0, CHS_KIND_GUIDANCE, 0) == CHS_OK); /* kept, waiting for the service */
  CHECK(chs_caps(f.c, &caps) == CHS_E_PENDING);
  /* the service that was started has exited: chs_poll collects it, no zombie stays behind (the script wrote its process id:
   * kill(pid, 0) still succeeds on a zombie, so ESRCH means the library has collected it) */
  {
    int st2, pid = 0;
    char pp[300], buf[32];
    FILE *pf;
    snprintf(pp, sizeof pp, "%s/pid", shmdir);
    pf = fopen(pp, "r");
    if (pf) { if (fgets(buf, sizeof buf, pf)) pid = atoi(buf); fclose(pf); }
    CHECK(pid > 1);
    for (i = 0; i < 1000 * chs_test_slack() && pid > 1 && !(kill(pid, 0) != 0 && errno == ESRCH); i++) { chs_poll(f.c, 0); nap(10); }
    CHECK(pid > 1 && kill(pid, 0) != 0 && errno == ESRCH);
    errno = 0;
    CHECK(waitpid(-1, &st2, WNOHANG) == -1 && errno == ECHILD); /* nothing left to wait for: it was reaped by the library */
  }
  fk_stop(&f);
  unsetenv("CHS_SVC_BIN");

  /* nothing to start: calls say so, state is still kept and sent when the service shows up */
  fk_start(&f);
  f.c = chs_open("ns", CHS_ABI);
  nap(350);
  chs_poll(f.c, 0);
  CHECK(chs_claim(f.c, 0, 0, CHS_KIND_GUIDANCE, 0) == CHS_E_NOSVC);
  CHECK(chs_poll(f.c, 0) == CHS_E_NOSVC);
  CHECK(fk_want(&f, CHS_M_HELLO, WAIT, &m));
  {
    struct chs_m_welcome w;
    struct msg c2;
    int k, got = 0;
    memset(&w, 0, sizeof w);
    w.epoch = 3; w.lease_ms = 3000; w.abi = CHS_ABI;
    fk_flush(&f);
    for (k = 0; k < 40 * chs_test_slack() && !fk_want(&f, CHS_M_HELLO, 50, &m); k++) chs_poll(f.c, 0);
    fk_send(&f, CHS_M_WELCOME, 0x99, m.h.seq, &w, sizeof w);
    pump(f.c, 30);
    while (fk_recv(&f, 100, &c2)) if (c2.h.type == CHS_M_CLAIM && c2.h.session == 0x99) got = 1;
    CHECK(got);
    CHECK(chs_claim(f.c, 0, 1, CHS_KIND_DRAWING, 0) == CHS_OK);
  }
  fk_stop(&f);
}

/* The started service holds none of the app's descriptors: an app's sockets (a worker's lease socket, its gateway connection)
 * must not live on in the service (iDriveDeck ShiftDeck in IDEmu lost its gateway that way). */
static void t_spawn_fds(void)
{
  struct fake f;
  struct msg m;
  char script[300], res[300], fds[64], line[64] = "";
  FILE *fp;
  struct stat st;
  struct sockaddr_in a;
  int u, t, i;
  fk_start(&f);
  u = socket(AF_INET, SOCK_DGRAM, 0);   /* like the worker's lease socket: bound, not close-on-exec */
  t = socket(AF_INET, SOCK_STREAM, 0);  /* like its gateway connection */
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  CHECK(u >= 0 && t >= 0 && bind(u, (struct sockaddr *)&a, sizeof a) == 0);
  CHECK(!(fcntl(u, F_GETFD) & FD_CLOEXEC) && !(fcntl(t, F_GETFD) & FD_CLOEXEC));
  snprintf(script, sizeof script, "%s/fds-svc.sh", shmdir);
  snprintf(res, sizeof res, "%s/fds", shmdir);
  unlink(res);
  fp = fopen(script, "w");
  fprintf(fp, "#!/bin/sh\nr=none\nfor i in $CHS_TEST_FDS; do if { true <&$i; } 2>/dev/null; then r=\"held $i\"; fi; done\n"
              "echo \"$r\" > \"%s.tmp\"; mv \"%s.tmp\" \"%s\"\n", res, res, res);
  fclose(fp);
  chmod(script, 0755);
  snprintf(fds, sizeof fds, "%d %d", u, t);
  setenv("CHS_TEST_FDS", fds, 1);
  setenv("CHS_SVC_BIN", script, 1);
  f.c = chs_open("fd", CHS_ABI);
  CHECK(fk_want(&f, CHS_M_HELLO, WAIT, &m));
  for (i = 0; i < 1000 * chs_test_slack() && stat(res, &st) != 0; i++) { chs_poll(f.c, 0); nap(10); }
  fp = fopen(res, "r");
  CHECK(fp != 0);
  if (fp) { if (!fgets(line, sizeof line, fp)) line[0] = 0; fclose(fp); }
  CHECK(strncmp(line, "none", 4) == 0);
  if (strncmp(line, "none", 4) != 0) printf("  the service had: %s", line);
  for (i = 0; i < 100; i++) { chs_poll(f.c, 0); nap(5); } /* collected */
  fk_stop(&f);
  close(u);
  close(t);
  unsetenv("CHS_SVC_BIN");
  unsetenv("CHS_TEST_FDS");
}

static void t_abi(void)
{
  struct fake f;
  struct msg m;
  fk_start(&f);
  f.c = chs_open("old", 0);
  CHECK(fk_want(&f, CHS_M_HELLO, WAIT, &m));
  fk_ack(&f, 0, m.h.seq, CHS_E_ABI, 1, 0);
  pump(f.c, 30);
  CHECK(chs_claim(f.c, 0, 0, CHS_KIND_DRAWING, 0) == CHS_E_ABI);
  fk_stop(&f);
}

int main(void)
{
  char tmpl[256];
  const char *tmp = getenv("TMPDIR");
  snprintf(tmpl, sizeof tmpl, "%s/chs-shm-XXXXXX", tmp && *tmp ? tmp : "/tmp");
  if (!mkdtemp(tmpl)) { perror("mkdtemp"); return 2; }
  snprintf(shmdir, sizeof shmdir, "%s", tmpl);
  setenv("CHS_SHM_DIR", shmdir, 1);
  unsetenv("CHS_SVC_BIN");

  sizes();
  t_hello_heartbeat();
  t_questions();
  t_restart();
  t_events();
  t_claim_refusal();
  t_guidance_repeat();
  t_bitmap();
  t_draw();
  t_guidance_noclaim();
  t_androidx();
  t_strings();
  t_spawn_nosvc();
  t_spawn_fds();
  t_abi();

  { char cmd[300]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", shmdir); if (system(cmd)) {} }
  printf("%d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
