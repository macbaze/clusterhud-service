/* pip_send - shows a test pattern in the map area of a G-series High cluster (emulated or real) through the
 * someip-pip back end, for N seconds. Host tool.
 *
 *   pip_send [-f family] [-a ip:port] [-s ip:port] [-d ip:port] [-o ip:port] [-t seconds] [-r fps] [-m metres] [-q]
 *     -f   family profile (default g30-high); -f '' sets no `family` pref, as a unit without one: the back ends then
 *          measure the family (the display sink's size) or fall back to generic-someip
 *     -a   B006 guidance service (CHS_RIC_ADDR; an HMIEmu run: its announced `tcp` port for 30502)
 *     -s   B009 display sink (CHS_PIP_SINK; HMIEmu: the `tcp` port for 30503)
 *     -d   SOME/IP-SD (CHS_PIP_SD; HMIEmu: its `sd_port`)
 *     -o   video output (CHS_PIP_VIDEO; HMIEmu: the `video` port)
 *     -t   run this long (default 30 s), then stop the video and end the guidance
 *     -r   frames per second (default 5)
 *     -m   distance of the guidance shown with it (default 300 m, a left turn onto "Main Street")
 *     -q   quiet: no back-end log
 *
 * It runs the two back ends exactly as the service does (someip-ric + someip-pip sharing one B006 session):
 * guidance first (the cluster shows the sink only inside its guidance view), then raw BGRA video units of 640x360:
 * eight colour bars, a frame counter as eight black/white blocks in the bottom quarter (bit 0 left), a white
 * border. The back end scales them into the sink's size (letterboxed) and sends 800x480 frames. Prints the sink
 * selection, frames sent and what is missing when the area is not available. Writes nothing but standard output.
 *
 * HMIEmu: start it after the emulated cluster has offered its services (about 20-40 s after `run`). The emulator's
 * gate accepts TCP connections at once, and a connection made before the cluster is up stays silent for good
 * (ric_create is repeated on it without an answer; seen in run p1's first try, docs/PIP_MODELS.md section 8).
 */
#include "../src/port/chs_port.h"
#include "someip_ric/ric_wire.c"
#include "someip_ric/ric_sock.c"
#include "someip_ric/ric_map.c"
#include "someip_ric/ric_codec_fw.c"
#include "someip_ric/ric_factory.c"
#include "someip_ric/ric.c"
#include "someip_pip/pip_frame.c"
#include "someip_pip/pip_out.c"
#include "someip_pip/pip.c"
#include "../src/profile/profiles.c"
#include "../src/profile/profile_area.c"
#include "../src/profile/generic.c"
#include "../src/profile/g30_high.c"
#include "../src/profile/g30_mid.c"
#include "../src/profile/supra_mid.c"
#include "../src/profile/rr_bo.c"
#include "../src/profile/mini_f5x_hud.c"
#include "../src/profile/mini_digital.c"
#include "../src/profile/bmw_6wa.c"
#include "../src/profile/bmw_6wb.c"
#include "../src/profile/bmw_l6bo.c"
#include "../src/render/scale.c"

#define PW 640
#define PH 360

static int g_quiet;
static char g_family[32] = "g30-high";
static struct timeval g_t0;

static uint32_t t_now(void)
{
  struct timeval tv;
  gettimeofday(&tv, 0);
  return (uint32_t)((tv.tv_sec - g_t0.tv_sec) * 1000 + (tv.tv_usec - g_t0.tv_usec) / 1000);
}
static void t_log(int level, const char *fmt, ...)
{
  va_list ap;
  (void)level;
  if (g_quiet) return;
  va_start(ap, fmt);
  printf("%7.2f  ", t_now() / 1000.0);
  vprintf(fmt, ap);
  printf("\n");
  va_end(ap);
  fflush(stdout);
}
static int t_pref(const char *k, char *v, unsigned n)
{
  if (!strcmp(k, "family") && g_family[0]) { snprintf(v, n, "%s", g_family); return 0; }
  return -1;
}
static void t_changed(void *core, uint32_t what) { (void)core; (void)what; }

static void pattern(uint32_t *px, uint32_t frame)
{
  static const uint32_t bar[8] = { 0xFFFFFFFFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFF00FF00u,
                                   0xFFFF00FFu, 0xFFFF0000u, 0xFF0000FFu, 0xFF282828u };
  unsigned x, y;
  for (y = 0; y < PH; y++)
    for (x = 0; x < PW; x++) {
      uint32_t c = bar[(x * 8) / PW];
      if (y >= PH * 3 / 4) { /* the counter: block k shows bit k */
        unsigned k = (x * 8) / PW, x0 = k * PW / 8;
        if (x - x0 < PW / 10) c = (frame >> k) & 1u ? 0xFFFFFFFFu : 0xFF000000u;
      }
      if (x < 4 || y < 4 || x >= PW - 4 || y >= PH - 4) c = 0xFFFFFFFFu;
      px[y * PW + x] = c;
    }
}

static void set_env(const char *var, const char *val) { if (val) setenv(var, val, 1); }

int main(int argc, char **argv)
{
  static uint32_t px[PW * PH];
  struct chs_env env;
  struct chs_guidance g;
  struct chs_video v;
  struct pip_stats ps;
  void *rc = 0, *pc = 0;
  unsigned secs = 30, fps = 5, metres = 300, i;
  uint32_t end, next_frame = 0, next_print = 0, frame = 0, refused = 0;
  int started = -1;
  for (i = 1; i < (unsigned)argc; i++) {
    const char *a = argv[i], *val = i + 1 < (unsigned)argc ? argv[i + 1] : 0;
    if (!strcmp(a, "-q")) { g_quiet = 1; continue; }
    if (!val) goto usage;
    if (!strcmp(a, "-f")) snprintf(g_family, sizeof g_family, "%s", val);
    else if (!strcmp(a, "-a")) set_env("CHS_RIC_ADDR", val);
    else if (!strcmp(a, "-s")) set_env("CHS_PIP_SINK", val);
    else if (!strcmp(a, "-d")) set_env("CHS_PIP_SD", val);
    else if (!strcmp(a, "-o")) set_env("CHS_PIP_VIDEO", val);
    else if (!strcmp(a, "-t")) secs = (unsigned)atoi(val);
    else if (!strcmp(a, "-r")) fps = (unsigned)atoi(val);
    else if (!strcmp(a, "-m")) metres = (unsigned)atoi(val);
    else goto usage;
    i++;
  }
  if (!fps) fps = 1;
  signal(SIGPIPE, SIG_IGN);
  gettimeofday(&g_t0, 0);
  memset(&env, 0, sizeof env);
  env.now_ms = t_now;
  env.log = t_log;
  env.pref = t_pref;
  env.changed = t_changed;
  if (chs_backend_ric.open(&env, &rc) < 0 || chs_backend_pip.open(&env, &pc) < 0) {
    printf("pip_send: the back ends did not open\n");
    return 1;
  }
  memset(&g, 0, sizeof g);
  g.state = CHS_NAV_ACTIVE;
  g.maneuver = CHS_MAN_TURN;
  g.direction = CHS_DIR_LEFT;
  g.distance_m = metres;
  g.raw_type = 0xFFFF;
  g.index = 1;
  snprintf(g.road, sizeof g.road, "Main Street");
  chs_backend_ric.show_guidance(rc, CHS_DISPLAY_CLUSTER, &g); /* goes out once the session is open */
  end = t_now() + secs * 1000u;
  while ((int32_t)(t_now() - end) < 0) {
    uint32_t now = t_now();
    uint8_t d;
    chs_backend_ric.tick(rc);
    chs_backend_pip.tick(pc);
    pip_get_stats(&ps);
    d = pip_display_of(ps.selection);
    if (d < CHS_DISPLAYS && (int32_t)(now - next_frame) >= 0) {
      struct chs_caps caps;
      memset(&caps, 0, sizeof caps);
      chs_backend_pip.caps(pc, &caps);
      if (caps.display[d].area[CHS_AREA_MAP].available) {
        int r;
        pattern(px, frame);
        memset(&v, 0, sizeof v);
        v.codec = CHS_CODEC_RAW_BGRA;
        v.w = PW;
        v.h = PH;
        v.bytes = sizeof px;
        v.data = px;
        v.pts_ms = now;
        r = started == d ? chs_backend_pip.video_push(pc, d, CHS_AREA_MAP, &v)
                         : chs_backend_pip.video_start(pc, d, CHS_AREA_MAP, &v);
        if (r == CHS_OK) { started = d; frame++; }
        else refused++;
        next_frame = now + 1000u / fps;
      }
    }
    if ((int32_t)(now - next_print) >= 0) {
      pip_get_stats(&ps);
      printf("%7.2f  family %s | sink %s %ux%u answered %u | session %s guiding %u | output %s%s%s | frames %u (id %u) refused %u\n",
             now / 1000.0, ric_session_profile() ? ric_session_profile()->family : "-", ps.selection == 1 ? "cluster" : ps.selection == 0 ? "HUD" : "-", (unsigned)ps.sink_w,
             (unsigned)ps.sink_h, (unsigned)ps.answered, ric_session_ready() ? "open" : "no",
             (unsigned)ric_session_guiding(), ps.out_name, ps.out_state == 1 ? "" : " NOT AVAILABLE: ",
             ps.out_state == 1 ? "" : ps.out_why, (unsigned)ps.frames, (unsigned)ps.frame_id, (unsigned)refused);
      fflush(stdout);
      next_print = now + 1000u;
    }
    usleep(20000);
  }
  if (started >= 0) chs_backend_pip.video_stop(pc, (uint8_t)started, CHS_AREA_MAP);
  chs_backend_ric.clear(rc, CHS_DISPLAY_CLUSTER, CHS_AREA_GUIDANCE);
  for (i = 0; i < 10; i++) {
    chs_backend_ric.tick(rc);
    chs_backend_pip.tick(pc);
    usleep(20000);
  }
  pip_get_stats(&ps);
  printf("pip_send: %u frames sent, %u events, %u answers, %u subscriptions\n", (unsigned)ps.frames,
         (unsigned)ps.events, (unsigned)ps.answers, (unsigned)ps.subscribes);
  chs_backend_pip.close(pc);
  chs_backend_ric.close(rc);
  return 0;
usage:
  fprintf(stderr, "usage: pip_send [-f family] [-a ip:port] [-s ip:port] [-d ip:port] [-o ip:port] [-t s] [-r fps] "
                  "[-m metres] [-q]\n");
  return 2;
}
