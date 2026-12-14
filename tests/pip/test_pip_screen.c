/* test_pip_screen.c - the head-unit output of the picture-in-picture back end (pip_out.c "screen") against a fake
 * libscreen (fake_screen.c). pip_out.c is compiled with CHS_PIP_SCREEN_TEST, which turns on the target's screen path
 * in the host build; the library comes from CHS_TEST_SCREEN_LIB instead of "libscreen.so.1".
 * Checked: the call sequence and every property number and value (docs/PIP_MODELS.md section 6, chs_port.h), the
 * display choice (second display list entry, 800x480, CHS_PIP_SCREEN_DISPLAY), the row copy with a padded stride,
 * the window hidden until the first frame and again by pip_out_hide(), a precise reason for each failing call, the
 * clean-up, and that CHS_PIP_VIDEO still takes precedence. The back end's own logic above pip_out (availability needs
 * the output, tests/pip/test_pip.c) is the same for both outputs and not repeated here.
 */
#include "../../src/port/chs_port.h"
#include <dlfcn.h>
#include "../../src/backend/someip_pip/pip.h"
#include "../../src/backend/someip_pip/pip_out.h"

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void (*fs_config)(int, const int *, const int *, int, const char *);
static const char *(*fs_log)(void);
static void (*fs_clear_log)(void);
static uint8_t *(*fs_mem)(int);
static int (*fs_posts)(void), (*fs_visible)(void), (*fs_windows)(void);

static char g_name[24], g_why[96];
static uint8_t g_frame[PIP_FRAME_BYTES];

static int has(const char *s) { return strstr(fs_log(), s) != 0; }

static void setup(int ndisp, int w1, int h1, int stride, const char *fail)
{
  int w[2], h[2];
  w[0] = 1280; h[0] = 480; w[1] = w1; h[1] = h1;
  fs_config(ndisp, w, h, stride, fail);
}

/* the whole set-up, in the unit programs' order, with the numbers of chs_port.h */
static void test_open_sequence(void)
{
  const char *want =
    "create_context 0;ctx_get_iv 59;ctx_get_pv 60;disp_get_iv d1 40;create_window;win_set_pv 11 d1;"
    "win_set_iv 51 0;win_set_cv 20 268444456;win_set_iv 14 8;win_set_iv 48 6;win_set_iv 5 800 480;win_set_iv 40 800 480;"
    "win_set_iv 42 800 480;win_set_iv 35 0 0;win_set_iv 46 0;win_set_iv 16 255;create_buffers 2;"
    "win_get_pv 37;buf_get_pv b0 34;buf_get_iv b0 44;";
  setup(2, 800, 480, 3200, 0);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 1);
  CHECK(!strcmp(g_name, "screen") && g_why[0] == 0);
  CHECK(!strcmp(fs_log(), want));
  if (strcmp(fs_log(), want)) fprintf(stderr, "  got  %s\n  want %s\n", fs_log(), want);
  CHECK(!fs_visible() && fs_windows() == 1);
  CHECK(!pip_out_busy());
  pip_out_close();
  CHECK(has("destroy_window;destroy_context;") && fs_windows() == 0);
}

/* frames: copied row by row into a padded buffer, posted whole, the window shown with the first and hidden again */
static void test_frames(void)
{
  const uint32_t stride = 3200 + 64;
  uint32_t i, y;
  int rows_ok = 1, pad_ok = 1;
  uint8_t *m;
  setup(2, 800, 480, (int)stride, 0);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 1);
  for (i = 0; i < PIP_FRAME_BYTES; i++) g_frame[i] = (uint8_t)(i * 7u + (i >> 12));
  fs_clear_log();
  CHECK(pip_out_begin(g_frame, 1) == 0);
  CHECK(!pip_out_busy());
  CHECK(!strcmp(fs_log(), "win_get_pv 37;buf_get_pv b0 34;buf_get_iv b0 44;win_set_iv 54 1000;win_set_iv 51 1;"
                          "post b0 1 0,0,800,480 0;"));
  if (!has("post b0")) fprintf(stderr, "  got %s\n", fs_log());
  m = fs_mem(0);
  for (y = 0; y < PIP_FRAME_H; y++) {
    if (memcmp(m + stride * y, g_frame + 3200u * y, 3200)) rows_ok = 0;
    for (i = 3200; i < stride; i++) if (m[stride * y + i] != 0xEE) pad_ok = 0;
  }
  CHECK(rows_ok && pad_ok);
  CHECK(fs_visible() == 1 && fs_posts() == 1);
  /* the second frame goes into the other buffer; the window is not touched again */
  g_frame[0] ^= 0xFF;
  fs_clear_log();
  CHECK(pip_out_begin(g_frame, 2) == 0);
  CHECK(!strcmp(fs_log(), "win_get_pv 37;buf_get_pv b1 34;buf_get_iv b1 44;post b1 1 0,0,800,480 0;"));
  CHECK(fs_mem(1)[0] == g_frame[0] && fs_mem(0)[0] != g_frame[0]);
  pip_out_pump();                     /* nothing to do for the screen */
  fs_clear_log();
  pip_out_hide();
  CHECK(!strcmp(fs_log(), "win_set_iv 51 0;") && !fs_visible());
  pip_out_hide();                     /* hidden already: no call */
  CHECK(fs_log()[strlen("win_set_iv 51 0;")] == 0);
  CHECK(pip_out_begin(g_frame, 3) == 0 && fs_visible() == 1);
  pip_out_close();
  /* a frame after close is refused */
  CHECK(pip_out_begin(g_frame, 4) == -1);
  /* an unpadded stride: one copy, the same bytes */
  setup(2, 800, 480, 3200, 0);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 1);
  CHECK(pip_out_begin(g_frame, 5) == 0 && !memcmp(fs_mem(0), g_frame, PIP_FRAME_BYTES));
  pip_out_close();
}

/* each failing call gives a reason that names it, and nothing stays open */
static void test_failures(void)
{
  static const char *const calls[][2] = {
    { "create_context", "screen_create_context failed (errno 12)" },
    { "ctx_get_iv", "get DISPLAY_COUNT failed (errno 12)" },
    { "ctx_get_pv", "get DISPLAYS failed (errno 12)" },
    { "disp_get_iv", "get display SIZE failed (errno 12)" },
    { "create_window", "screen_create_window failed (errno 12)" },
    { "win_set_pv", "set DISPLAY failed (errno 12)" },
    { "win_set_iv", "set VISIBLE failed (errno 12)" },
    { "win_set_cv", "set ID_STRING failed (errno 12)" },
    { "create_buffers", "screen_create_window_buffers(2) failed (errno 12)" },
    { "win_get_pv", "get RENDER_BUFFERS failed (errno 12, stride 0)" },
    { "buf_get_pv", "get buffer POINTER failed (errno 12, stride 0)" },
    { "buf_get_iv", "get buffer STRIDE failed (errno 12, stride 0)" },
  };
  unsigned i;
  for (i = 0; i < sizeof calls / sizeof calls[0]; i++) {
    setup(2, 800, 480, 3200, calls[i][0]);
    CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 0);
    CHECK(!strcmp(g_name, "screen"));
    CHECK(!strcmp(g_why, calls[i][1]));
    if (strcmp(g_why, calls[i][1])) fprintf(stderr, "  %s: got \"%s\"\n", calls[i][0], g_why);
    CHECK(fs_windows() == 0);
    CHECK(pip_out_begin(g_frame, 1) == -1);
  }
  /* one display only, or the second one not 800x480 */
  setup(1, 0, 0, 3200, 0);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 0);
  CHECK(!strcmp(g_why, "display list entry 1 wanted, the context has 1 displays"));
  setup(2, 1280, 720, 3200, 0);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 0);
  CHECK(!strcmp(g_why, "display list entry 1 of 2 is 1280x720, not the 800x480 video link"));
  CHECK(has("destroy_window") == 0 && has("destroy_context;"));
  /* a stride shorter than a row is refused */
  setup(2, 800, 480, 3196, 0);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 0);
  CHECK(strstr(g_why, "get buffer STRIDE failed") && strstr(g_why, "stride 3196)"));
}

/* CHS_PIP_SCREEN_DISPLAY picks another entry; CHS_PIP_VIDEO takes precedence over the screen */
static void test_env(void)
{
  int w[3] = { 800, 1280, 800 }, h[3] = { 480, 480, 480 };
  fs_config(3, w, h, 3200, 0);
  setenv("CHS_PIP_SCREEN_DISPLAY", "2", 1);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 1);
  CHECK(has("disp_get_iv d2 40;") && has("win_set_pv 11 d2;"));
  pip_out_close();
  setenv("CHS_PIP_SCREEN_DISPLAY", "x", 1);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 0);
  CHECK(!strcmp(g_why, "CHS_PIP_SCREEN_DISPLAY is not one digit"));
  unsetenv("CHS_PIP_SCREEN_DISPLAY");
  setup(2, 800, 480, 3200, 0);
  setenv("CHS_PIP_VIDEO", "127.0.0.1:9", 1);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 1);
  CHECK(!strcmp(g_name, "udp") && fs_log()[0] == 0);
  pip_out_hide();                     /* nothing to hide on udp */
  CHECK(fs_log()[0] == 0);
  pip_out_close();
  unsetenv("CHS_PIP_VIDEO");
}

/* before any load: a library that is not there */
static void test_no_library(void)
{
  setenv("CHS_TEST_SCREEN_LIB", "/nonexistent/libscreen.so.1", 1);
  CHECK(pip_out_open(g_name, sizeof g_name, g_why, sizeof g_why) == 0);
  CHECK(!strcmp(g_name, "screen") && !strcmp(g_why, "dlopen /nonexistent/libscreen.so.1 failed"));
  CHECK(pip_out_begin(g_frame, 1) == -1);
}

int main(int argc, char **argv)
{
  void *h;
  if (argc < 2) {
    fprintf(stderr, "usage: test_pip_screen <fake libscreen>\n");
    return 2;
  }
  h = dlopen(argv[1], RTLD_NOW);
  if (!h) {
    fprintf(stderr, "cannot load %s\n", argv[1]);
    return 2;
  }
  *(void **)&fs_config = dlsym(h, "fake_screen_config");
  *(void **)&fs_log = dlsym(h, "fake_screen_log");
  *(void **)&fs_clear_log = dlsym(h, "fake_screen_clear_log");
  *(void **)&fs_mem = dlsym(h, "fake_screen_mem");
  *(void **)&fs_posts = dlsym(h, "fake_screen_posts");
  *(void **)&fs_visible = dlsym(h, "fake_screen_visible");
  *(void **)&fs_windows = dlsym(h, "fake_screen_windows");
  if (!fs_config || !fs_log || !fs_clear_log || !fs_mem || !fs_posts || !fs_visible || !fs_windows) {
    fprintf(stderr, "the fake library lacks its control functions\n");
    return 2;
  }
  unsetenv("CHS_PIP_VIDEO");
  unsetenv("CHS_PIP_SCREEN_DISPLAY");
  test_no_library();
  setenv("CHS_TEST_SCREEN_LIB", argv[1], 1);
  test_open_sequence();
  test_frames();
  test_failures();
  test_env();
  printf("pip screen tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
