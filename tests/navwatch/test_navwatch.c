/* test_navwatch.c - src/svc/navwatch.c against a stand-in libdbus (fake_dbus.c): the flag file follows the navigation's answers. */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/svc/svc.h"
#include "../../src/svc/navwatch.h"

static int g_off;
int svc_log_level = 2;
void chs_log(int level, const char *fmt, ...)
{
  va_list ap;
  if (!getenv("NAV_TEST_VERBOSE")) return;
  va_start(ap, fmt);
  printf("  [%d] ", level);
  vprintf(fmt, ap);
  printf("\n");
  va_end(ap);
}
int prefs_get(const char *key, char *value, unsigned n)
{
  if (!g_off || strcmp(key, "navwatch_off")) return -1;
  snprintf(value, n, "1");
  return 0;
}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static char g_dir[200], g_file[300];
static uint32_t g_now = 5000;
static void steps(uint32_t ms) { uint32_t t; for (t = 0; t < ms; t += 50) { g_now += 50; navwatch_step(g_now); } }
static const char *flag(void)
{
  static char b[32];
  FILE *f = fopen(g_file, "r");
  size_t n;
  if (!f) return "(none)";
  n = fread(b, 1, sizeof b - 1, f);
  fclose(f);
  b[n] = 0;
  return b;
}

int main(int argc, char **argv)
{
  void *h;
  void (*mode)(int), (*bus)(int), (*refuse)(int);
  int (*opened)(void), (*exit_set)(void);
  const char *(*last)(void);
  if (argc < 3) return 2;
  snprintf(g_dir, sizeof g_dir, "%s", argv[2]);
  snprintf(g_file, sizeof g_file, "%s/clusterhud-ric-factory", g_dir);
  setenv("CHS_DBUS_LIB", argv[1], 1);
  setenv("CHS_DBUS_ADDR", "unix:path=/tmp/test_bus", 1);
  h = dlopen(argv[1], RTLD_NOW);
  if (!h) return 2;
  *(void **)&mode = dlsym(h, "fake_mode");
  *(void **)&bus = dlsym(h, "fake_bus");
  *(void **)&refuse = dlsym(h, "fake_refuse_open");
  *(void **)&opened = dlsym(h, "fake_opened");
  *(void **)&exit_set = dlsym(h, "fake_exit_set");
  *(void **)&last = dlsym(h, "fake_last");

  /* switched off: nothing opened, nothing written */
  g_off = 1;
  navwatch_start(g_dir);
  steps(2000);
  CHECK(opened() == 0 && !strcmp(flag(), "(none)") && navwatch_state() == -1);
  navwatch_stop();
  g_off = 0;

  /* guiding: the bus at the given address, the navigation's names, the flag says route */
  mode(0);
  navwatch_start(g_dir);
  steps(200);
  CHECK(opened() == 1 && exit_set() == 0);
  CHECK(!strcmp(last(), "call com.bmw.navigation.guiding.Guiding.MainInstance /com/bmw/navigation/guiding/Guiding/MainInstance "
                        "com.bmw.navigation.guiding.Guiding getGuidanceActiveAttribute"));
  CHECK(navwatch_state() == 1 && !strcmp(flag(), "route\n"));
  /* guidance ends */
  mode(1);
  steps(1200);
  CHECK(navwatch_state() == 0 && !strcmp(flag(), "0\n"));
  /* guiding again, then no answer at all: not known after 2 s, nothing claimed for BMW */
  mode(0);
  steps(1200);
  CHECK(!strcmp(flag(), "route\n"));
  mode(3);
  steps(1200);
  CHECK(navwatch_state() == 1);
  steps(2500);
  CHECK(navwatch_state() == -1 && !strcmp(flag(), "0\n"));
  /* an error reply (the navigation is not on the bus): not known */
  mode(2);
  steps(1200);
  CHECK(navwatch_state() == -1);
  /* the bus goes away: dropped; a new connection only 10 s after the last one was opened */
  mode(0);
  steps(1200);
  CHECK(navwatch_state() == 1);
  bus(0);
  steps(100);
  CHECK(navwatch_state() == -1 && !strcmp(flag(), "0\n") && opened() == 1);
  refuse(1); /* a bus that refuses: tried again 10 s later, not at every tick */
  steps(2000);
  refuse(0);
  steps(5000);
  CHECK(opened() == 1);
  steps(11000);
  CHECK(opened() == 2 && navwatch_state() == 1);
  /* the service ends while BMW guides: the flag goes back to 0 */
  navwatch_stop();
  CHECK(!strcmp(flag(), "0\n"));
  printf("navwatch: %s\n", fails ? "FAILED" : "ok");
  return fails ? 1 : 0;
}
