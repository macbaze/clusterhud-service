/* pip_out.c - the frame outputs of the picture-in-picture back end (see pip_out.h).
 *
 * udp: CHS_PIP_VIDEO=a.b.c.d:port, an emulator's video port. Taken whenever the variable is set, on both builds.
 *
 * screen (head unit; docs/PIP_MODELS.md section 6): the head unit's graphics configuration
 * (/lib/graphics/omap5430_ES2_0/graphics-*.conf, started by /bin/start_screen.sh) gives QNX Screen two displays:
 * display 1 the central display (800x480 ... 1920x720 by coding) and display 2, always 800 x 480 @ 60 on the head
 * unit (hostname hu-omap), framebuffer class "framebuffer2" on pipeline 2. 800x480 is the frame the cluster's capture
 * takes, so the second entry of the context's display list is the video link. We put an application window of our
 * own on it, made the way the head unit's own navigation makes its video window (a car's capture, reference only):
 *   screen_create_context(APPLICATION) -> DISPLAY_COUNT, DISPLAYS -> the second entry, checked to be 800x480 (SIZE)
 *   -> screen_create_window -> DISPLAY, VISIBLE 0, ID_STRING, FORMAT RGBA8888, USAGE READ|WRITE, BUFFER_SIZE, SIZE,
 *   SOURCE_SIZE, POSITION, TRANSPARENCY (the window's own, 0), GLOBAL_ALPHA 255 -> screen_create_window_buffers(2)
 *   -> RENDER_BUFFERS, then POINTER and STRIDE of the back buffer.
 * Every number is in src/port/chs_port.h with the unit binary and address that pass it. Why these choices:
 *   - the second display list entry: the list follows the configuration's display ids (display_test takes entry 0
 *     for the central display); the entry must also be 800x480, else nothing opens. CHS_PIP_SCREEN_DISPLAY=<index>
 *     takes another entry (for a car where the order differs).
 *   - the ID_STRING is a number: the unit's window manager (LayerManagerService, a window-manager context that sees
 *     every new window) decodes a title into the display (high nibble) and the surface number, places the window at
 *     z-order 10000 - surface (LayerManagerService 0x1293ec) and logs any other title as "custom title not decoded"
 *     (its string at 0x14de88; what it does then is not known). Ours is the title of display index 1, surface 9000
 *     (the number 268444456), so the manager puts the window at z-order 1000; we set the same value ourselves.
 *     9000 is the private surface number the reference deployment used; the head unit's own video window is 1056.
 *   - RGBA8888, the window's own transparency and GLOBAL_ALPHA 255: the manager reads and sets SOURCE_SIZE and
 *     GLOBAL_ALPHA of the windows it manages; the header row only arrives intact when the window keeps size, format and
 *     blend as made (reference). The frame's own alpha is 255 where there is a picture and 0 elsewhere.
 *   - two buffers: we write the back buffer while the display scans out the posted one.
 *   - invisible until the first frame and again after pip_out_hide(): the window must not cover the navigation's own
 *     picture-in-picture map while we show nothing (pip.c hides it when playing stops or BMW's navigation takes over).
 * Not verified by us on a car (docs/PIP_MODELS.md section 10): that this window is what the video link shows; what the
 * manager does with it; how the header row's bytes arrive over an RGB link.
 * A frame goes out whole from pip_out_begin(): one copy into the back buffer (row by row when the stride is not 3200)
 * and one screen_post_window. pip_out_pump() has nothing to do for the screen; pip_out_busy() stays 0.
 *
 * Tests: built on the computer with CHS_PIP_SCREEN_TEST, the screen output runs against a fake libscreen named by
 * CHS_TEST_SCREEN_LIB (tests/pip/test_pip_screen.c). The ordinary host build keeps "no video output".
 */
#include "../../port/chs_port.h"
#include "../someip_ric/ric_sock.h"
#include "pip.h"
#include "pip_out.h"

#if !defined(CHS_HOST) || defined(CHS_PIP_SCREEN_TEST)
#define PIP_SCREEN 1                   /* dlopen / dlsym: chs_port.h (the host part includes <dlfcn.h>) */
#endif

#ifdef PIP_SCREEN
/* What LayerManagerService gives the surface of our title (10000 - 9000, see the header comment). */
#define PIP_SCREEN_ZORDER       1000
#define PIP_SCREEN_SURFACE      9000u
#define PIP_SCREEN_BUFFERS      2
#define PIP_SCREEN_MAX_DISPLAYS 8
#define PIP_SCREEN_DISPLAY      1      /* the display list entry taken by default: the second */

/* libscreen.so.1 (QNX 6.5 SP1 screen.h signatures; every name is in the .dynsym of the unit's libscreen.so.1; the
 * context, display, window and buffer handles are opaque pointers) */
typedef int (*scr_create_context_fn)(void **ctx, int flags);
typedef int (*scr_destroy_context_fn)(void *ctx);
typedef int (*scr_ctx_get_iv_fn)(void *ctx, int pname, int *v);
typedef int (*scr_ctx_get_pv_fn)(void *ctx, int pname, void **v);
typedef int (*scr_disp_get_iv_fn)(void *disp, int pname, int *v);
typedef int (*scr_create_window_fn)(void **win, void *ctx);
typedef int (*scr_destroy_window_fn)(void *win);
typedef int (*scr_win_set_iv_fn)(void *win, int pname, const int *v);
typedef int (*scr_win_set_pv_fn)(void *win, int pname, void **v);
typedef int (*scr_win_set_cv_fn)(void *win, int pname, int len, const char *v);
typedef int (*scr_create_buffers_fn)(void *win, int count);
typedef int (*scr_win_get_pv_fn)(void *win, int pname, void **v);
typedef int (*scr_buf_get_pv_fn)(void *buf, int pname, void **v);
typedef int (*scr_buf_get_iv_fn)(void *buf, int pname, int *v);
typedef int (*scr_post_window_fn)(void *win, void *buf, int count, const int *rects, int flags);

static struct {
  void *lib;
  scr_create_context_fn create_context;
  scr_destroy_context_fn destroy_context;
  scr_ctx_get_iv_fn ctx_get_iv;
  scr_ctx_get_pv_fn ctx_get_pv;
  scr_disp_get_iv_fn disp_get_iv;
  scr_create_window_fn create_window;
  scr_destroy_window_fn destroy_window;
  scr_win_set_iv_fn win_set_iv;
  scr_win_set_pv_fn win_set_pv;
  scr_win_set_cv_fn win_set_cv;
  scr_create_buffers_fn create_buffers;
  scr_win_get_pv_fn win_get_pv;
  scr_buf_get_pv_fn buf_get_pv;
  scr_buf_get_iv_fn buf_get_iv;
  scr_post_window_fn post_window;
  void *ctx, *win;
  void *displays[PIP_SCREEN_MAX_DISPLAYS];
  uint8_t open, visible;
  char id[16];                         /* the title: the display index in the high nibble, the surface below */
} Q;
#endif

static struct {
  int fd;
  uint32_t ip;
  uint16_t port;
  uint8_t  open;
  const uint8_t *frame;
  uint32_t no, off;
  uint8_t  dgram[16 + PIP_OUT_PIECE];
} O = { -1, 0, 0, 0, 0, 0, 0, { 0 } };

/* what became of the frames, for the back end's log (pip_out_report) */
static struct {
  uint32_t shown, failed;        /* frames posted / sent whole; frames given up */
  int      err;                  /* errno of the last failure */
  const char *call;              /* the call that failed last, 0 none */
} R;

static void pout_failed(const char *call)
{
  R.failed++;
  R.err = errno;
  R.call = call;
}

static void pout_scopy(char *d, unsigned cap, const char *s)
{
  unsigned i = 0;
  if (!cap) return;
  while (s[i] && i + 1 < cap) { d[i] = s[i]; i++; }
  d[i] = 0;
}

static void pout_be32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

#ifdef PIP_SCREEN
static int scr_fail(char *why, unsigned cap, const char *call)
{
  snprintf(why, cap, "%s failed (errno %d)", call, errno);
  return 0;
}

static int scr_set1(int pname, int v)
{
  return Q.win_set_iv(Q.win, pname, &v);
}

static int scr_set2(int pname, int a, int b)
{
  int v[2];
  v[0] = a;
  v[1] = b;
  return Q.win_set_iv(Q.win, pname, v);
}

static void scr_close(void)
{
  if (Q.win) Q.destroy_window(Q.win);   /* takes its buffers with it */
  if (Q.ctx) Q.destroy_context(Q.ctx);
  Q.win = 0;
  Q.ctx = 0;
  Q.open = 0;
  Q.visible = 0;
  /* the library stays loaded: dlclose is not among the verified imports, and the next open takes it again */
}

static int scr_load(char *why, unsigned cap)
{
  const char *name = "libscreen.so.1";
#ifdef CHS_HOST
  name = getenv("CHS_TEST_SCREEN_LIB");
  if (!name || !*name) {
    pout_scopy(why, cap, "CHS_TEST_SCREEN_LIB not set");
    return 0;
  }
#endif
  if (!Q.lib) Q.lib = dlopen(name, RTLD_NOW);
  if (!Q.lib) {
    snprintf(why, cap, "dlopen %s failed", name);
    return 0;
  }
#define SCR_SYM(field, sym) do { *(void **)&Q.field = dlsym(Q.lib, sym); \
    if (!Q.field) { snprintf(why, cap, "no %s in %s", sym, name); return 0; } } while (0)
  SCR_SYM(create_context, "screen_create_context");
  SCR_SYM(destroy_context, "screen_destroy_context");
  SCR_SYM(ctx_get_iv, "screen_get_context_property_iv");
  SCR_SYM(ctx_get_pv, "screen_get_context_property_pv");
  SCR_SYM(disp_get_iv, "screen_get_display_property_iv");
  SCR_SYM(create_window, "screen_create_window");
  SCR_SYM(destroy_window, "screen_destroy_window");
  SCR_SYM(win_set_iv, "screen_set_window_property_iv");
  SCR_SYM(win_set_pv, "screen_set_window_property_pv");
  SCR_SYM(win_set_cv, "screen_set_window_property_cv");
  SCR_SYM(create_buffers, "screen_create_window_buffers");
  SCR_SYM(win_get_pv, "screen_get_window_property_pv");
  SCR_SYM(buf_get_pv, "screen_get_buffer_property_pv");
  SCR_SYM(buf_get_iv, "screen_get_buffer_property_iv");
  SCR_SYM(post_window, "screen_post_window");
#undef SCR_SYM
  return 1;
}

/* The back buffer to write: its handle, address and stride (bytes per row). 0, or -1 / -2 / -3 for the property
 * that failed (RENDER_BUFFERS / POINTER / STRIDE). */
static int scr_back(void **buf, uint8_t **px, int *stride)
{
  void *bufs[PIP_SCREEN_BUFFERS];
  void *p = 0;
  unsigned i;
  for (i = 0; i < PIP_SCREEN_BUFFERS; i++) bufs[i] = 0;
  *stride = 0;
  if (Q.win_get_pv(Q.win, SCREEN_PROPERTY_RENDER_BUFFERS, bufs) != 0 || !bufs[0]) return -1;
  if (Q.buf_get_pv(bufs[0], SCREEN_PROPERTY_POINTER, &p) != 0 || !p) return -2;
  if (Q.buf_get_iv(bufs[0], SCREEN_PROPERTY_STRIDE, stride) != 0 || *stride < (int)(PIP_FRAME_W * 4u)) return -3;
  *buf = bufs[0];
  *px = (uint8_t *)p;
  return 0;
}

/* 1 the window is ready on the video-link display (invisible), 0 not (why says which call failed and its errno) */
static int scr_open(char *why, unsigned cap)
{
  int n = 0, idx = PIP_SCREEN_DISPLAY, wh[2] = { 0, 0 }, stride = 0, r;
  void *buf = 0;
  uint8_t *px = 0;
  const char *e = getenv("CHS_PIP_SCREEN_DISPLAY");
  if (e && e[0] >= '0' && e[0] <= '9' && !e[1]) idx = e[0] - '0';   /* one digit: the list holds at most 8 */
  else if (e && *e) {
    pout_scopy(why, cap, "CHS_PIP_SCREEN_DISPLAY is not one digit");
    return 0;
  }
  if (!scr_load(why, cap)) return 0;
  if (Q.create_context(&Q.ctx, SCREEN_APPLICATION_CONTEXT) != 0) {
    Q.ctx = 0;
    return scr_fail(why, cap, "screen_create_context");
  }
  if (Q.ctx_get_iv(Q.ctx, SCREEN_PROPERTY_DISPLAY_COUNT, &n) != 0) return scr_fail(why, cap, "get DISPLAY_COUNT");
  /* DISPLAYS writes n handles: never more than the array holds */
  if (n < 1 || n > PIP_SCREEN_MAX_DISPLAYS || idx < 0 || idx >= n) {
    snprintf(why, cap, "display list entry %d wanted, the context has %d displays", idx, n);
    return 0;
  }
  if (Q.ctx_get_pv(Q.ctx, SCREEN_PROPERTY_DISPLAYS, Q.displays) != 0) return scr_fail(why, cap, "get DISPLAYS");
  if (Q.disp_get_iv(Q.displays[idx], SCREEN_PROPERTY_SIZE, wh) != 0) return scr_fail(why, cap, "get display SIZE");
  if (wh[0] != (int)PIP_FRAME_W || wh[1] != (int)PIP_FRAME_H) {
    snprintf(why, cap, "display list entry %d of %d is %dx%d, not the 800x480 video link", idx, n, wh[0], wh[1]);
    return 0;
  }
  if (Q.create_window(&Q.win, Q.ctx) != 0) {
    Q.win = 0;
    return scr_fail(why, cap, "screen_create_window");
  }
  if (Q.win_set_pv(Q.win, SCREEN_PROPERTY_DISPLAY, &Q.displays[idx]) != 0) return scr_fail(why, cap, "set DISPLAY");
  /* the title first, as the navigation's own window has it (see the header comment) */
  snprintf(Q.id, sizeof Q.id, "%u", ((uint32_t)idx << 28) + PIP_SCREEN_SURFACE);
  if (scr_set1(SCREEN_PROPERTY_VISIBLE, 0) != 0) return scr_fail(why, cap, "set VISIBLE");
  if (Q.win_set_cv(Q.win, SCREEN_PROPERTY_ID_STRING, (int)strlen(Q.id), Q.id) != 0)
    return scr_fail(why, cap, "set ID_STRING");
  if (scr_set1(SCREEN_PROPERTY_FORMAT, SCREEN_FORMAT_RGBA8888) != 0) return scr_fail(why, cap, "set FORMAT");
  if (scr_set1(SCREEN_PROPERTY_USAGE, SCREEN_USAGE_READ | SCREEN_USAGE_WRITE) != 0) return scr_fail(why, cap, "set USAGE");
  if (scr_set2(SCREEN_PROPERTY_BUFFER_SIZE, (int)PIP_FRAME_W, (int)PIP_FRAME_H) != 0)
    return scr_fail(why, cap, "set BUFFER_SIZE");
  if (scr_set2(SCREEN_PROPERTY_SIZE, (int)PIP_FRAME_W, (int)PIP_FRAME_H) != 0) return scr_fail(why, cap, "set SIZE");
  if (scr_set2(SCREEN_PROPERTY_SOURCE_SIZE, (int)PIP_FRAME_W, (int)PIP_FRAME_H) != 0)
    return scr_fail(why, cap, "set SOURCE_SIZE");
  if (scr_set2(SCREEN_PROPERTY_POSITION, 0, 0) != 0) return scr_fail(why, cap, "set POSITION");
  if (scr_set1(SCREEN_PROPERTY_TRANSPARENCY, SCREEN_TRANSPARENCY_SOURCE) != 0) return scr_fail(why, cap, "set TRANSPARENCY");
  if (scr_set1(SCREEN_PROPERTY_GLOBAL_ALPHA, 255) != 0) return scr_fail(why, cap, "set GLOBAL_ALPHA");
  if (Q.create_buffers(Q.win, PIP_SCREEN_BUFFERS) != 0) return scr_fail(why, cap, "screen_create_window_buffers(2)");
  r = scr_back(&buf, &px, &stride);
  if (r < 0) {
    snprintf(why, cap, "%s failed (errno %d, stride %d)",
             r == -1 ? "get RENDER_BUFFERS" : r == -2 ? "get buffer POINTER" : "get buffer STRIDE", errno, stride);
    return 0;
  }
  Q.open = 1;
  return 1;
}

/* one frame into the back buffer, then posted whole; the window becomes visible with the first one */
static int scr_show(const uint8_t *frame)
{
  void *buf = 0;
  uint8_t *px = 0;
  int stride = 0, rect[4];
  uint32_t y;
  if (scr_back(&buf, &px, &stride) < 0) { pout_failed("get the back buffer"); return -1; }
  if (stride == (int)(PIP_FRAME_W * 4u)) {
    memcpy(px, frame, PIP_FRAME_BYTES);
  } else {
    for (y = 0; y < PIP_FRAME_H; y++) memcpy(px + (uint32_t)stride * y, frame + PIP_FRAME_W * 4u * y, PIP_FRAME_W * 4u);
  }
  if (!Q.visible) {
    /* the z-order again at each start: the window manager may have moved the window while it was hidden */
    (void)scr_set1(SCREEN_PROPERTY_ZORDER, PIP_SCREEN_ZORDER);
    if (scr_set1(SCREEN_PROPERTY_VISIBLE, 1) == 0) Q.visible = 1;
    else pout_failed("set VISIBLE 1");
  }
  rect[0] = 0;
  rect[1] = 0;
  rect[2] = (int)PIP_FRAME_W;
  rect[3] = (int)PIP_FRAME_H;
  if (Q.post_window(Q.win, buf, 1, rect, 0) != 0) { pout_failed("screen_post_window"); return -1; }
  R.shown++;
  return 0;
}
#endif

int pip_out_open(char *name, unsigned name_cap, char *why, unsigned why_cap)
{
  const char *a = getenv("CHS_PIP_VIDEO");
  pip_out_close();
  if (a && *a) {
    pout_scopy(name, name_cap, "udp");
    if (ric_parse_addr(a, &O.ip, &O.port) != 0) {
      pout_scopy(why, why_cap, "CHS_PIP_VIDEO is not a.b.c.d:port");
      return 0;
    }
    O.fd = ric_udp_open();
    if (O.fd < 0) {
      pout_scopy(why, why_cap, "no UDP socket");
      return 0;
    }
    O.open = 1;
    pout_scopy(why, why_cap, "");
    return 1;
  }
  pout_scopy(name, name_cap, "screen");
#ifdef PIP_SCREEN
  if (!scr_open(why, why_cap)) {
    scr_close();
    return 0;
  }
  pout_scopy(why, why_cap, "");
  return 1;
#else
  pout_scopy(why, why_cap, "no video output: set CHS_PIP_VIDEO=ip:port (an emulator's video port)");
  return 0;
#endif
}

void pip_out_close(void)
{
  if (O.fd >= 0) ric_tcp_close(O.fd); /* a plain close() */
  O.fd = -1;
  O.open = 0;
  O.frame = 0;
#ifdef PIP_SCREEN
  scr_close();
#endif
}

int pip_out_begin(const uint8_t *frame, uint32_t frame_no)
{
#ifdef PIP_SCREEN
  if (Q.open) {
    (void)frame_no;                   /* the frame number travels in the header row */
    return scr_show(frame);
  }
#endif
  if (!O.open || O.frame) return -1;
  O.frame = frame;
  O.no = frame_no;
  O.off = 0;
  pip_out_pump();
  return 0;
}

void pip_out_hide(void)
{
#ifdef PIP_SCREEN
  if (Q.open && Q.visible) {
    (void)scr_set1(SCREEN_PROPERTY_VISIBLE, 0);
    Q.visible = 0;
  }
#endif
}

void pip_out_pump(void)
{
  unsigned k;
  if (!O.open || !O.frame) return;
  for (k = 0; k < PIP_OUT_PIECES && O.off < PIP_FRAME_BYTES; k++) {
    uint32_t n = PIP_FRAME_BYTES - O.off;
    int r;
    if (n > PIP_OUT_PIECE) n = PIP_OUT_PIECE;
    pout_be32(O.dgram, PIP_FRAME_W);
    pout_be32(O.dgram + 4, PIP_FRAME_H);
    pout_be32(O.dgram + 8, O.no);
    pout_be32(O.dgram + 12, O.off);
    memcpy(O.dgram + 16, O.frame + O.off, n);
    r = ric_udp_send(O.fd, O.ip, O.port, O.dgram, 16u + n);
    if (r == 0) return;               /* the socket is full: the rest next time */
    if (r < 0) { pout_failed("send"); break; } /* nobody listens (yet): this frame is given up */
    O.off += n;
  }
  if (O.off >= PIP_FRAME_BYTES) R.shown++;
  if (k < PIP_OUT_PIECES || O.off >= PIP_FRAME_BYTES) O.frame = 0;
}

int pip_out_busy(void) { return O.frame != 0; }

void pip_out_report(char *b, unsigned cap)
{
  int vis = -1;
#ifdef PIP_SCREEN
  if (Q.open) vis = Q.visible;
#endif
  if (R.call)
    snprintf(b, cap, "%u frames out, %u failed (last: %s, errno %d)%s", (unsigned)R.shown, (unsigned)R.failed, R.call, R.err,
             vis < 0 ? "" : vis ? ", window visible" : ", window hidden");
  else
    snprintf(b, cap, "%u frames out, none failed%s", (unsigned)R.shown, vis < 0 ? "" : vis ? ", window visible" : ", window hidden");
}
