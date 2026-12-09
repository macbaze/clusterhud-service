/* test_vmost.c - the EntryNav2 vMOST link (src/backend/most_hudterm/link_vmost.c) against the stand-in library.
 *   test_vmost <fake .so> <socket file>          registry, sends, packetizer, receive, connection lost and back
 *   test_vmost <fake .so> <socket file> hosts    CHS_MOST_HOSTS given: no registry question
 *   test_vmost <fake .so> <missing path> nosock  no vmostd socket: open fails, the library is never loaded */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/backend/most_hudterm/most_int.h"

struct most_link *chs_most_link_vmost(void);
uint32_t most_hash(const uint8_t *d, uint32_t n) { uint32_t h = 2166136261u; while (n--) h = (h ^ *d++) * 16777619u; return h; }

static uint32_t g_now = 1000;
static uint32_t now(void) { return g_now; }
static void logf_(int level, const char *fmt, ...)
{
  va_list ap;
  if (!getenv("VMOST_TEST_VERBOSE")) return;
  va_start(ap, fmt);
  printf("  [%d] ", level);
  vprintf(fmt, ap);
  printf("\n");
  va_end(ap);
}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const char *(*f_log)(void);
static void (*f_clear)(void), (*f_drop)(void);
static void (*f_inject)(uint16_t, uint8_t, uint8_t, uint16_t, uint32_t, const uint8_t *, uint16_t);
static int has(const char *s) { return strstr(f_log(), s) != 0; }

int main(int argc, char **argv)
{
  struct chs_env env;
  struct most_link *l = chs_most_link_vmost();
  struct most_rx rx;
  void *h;
  const char *mode = argc > 3 ? argv[3] : "";
  memset(&env, 0, sizeof env);
  env.now_ms = now;
  env.log = logf_;
  setenv("CHS_VMOST_LIB", argv[1], 1);
  setenv("CHS_VMOST_SOCKET", argv[2], 1);

  if (!strcmp(mode, "nosock")) {
    CHECK(l->open(l, &env) != 0);
    CHECK(!l->registered);
    printf("vmost nosock: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
  }
  if (!strcmp(mode, "hosts")) setenv("CHS_MOST_HOSTS", "101,105", 1);

  CHECK(l->open(l, &env) == 0);
  h = dlopen(argv[1], RTLD_NOW);
  CHECK(h != 0);
  if (!h) return 1;
  *(void **)&f_log = dlsym(h, "fake_log");
  *(void **)&f_clear = dlsym(h, "fake_clear");
  *(void **)&f_drop = dlsym(h, "fake_drop");
  *(void **)&f_inject = dlsym(h, "fake_inject");
  CHECK(has("connect flag 0"));
  CHECK(has("shadow 82/00") && has("shadow 82/02") && has("shadow 52/00") && has("shadow 02/00"));
  CHECK(l->self == 0x0010 && l->registered && l->attached);

  if (!strcmp(mode, "hosts")) {
    CHECK(l->host_of[0] == 0x101 && l->host_of[1] == 0x105 && l->registry);
    CHECK(!has("send 0100 02/00 a01"));
    printf("vmost hosts: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
  }

  /* the registry is asked for both terminals; its answer fills host_of and is handed on */
  CHECK(has("send 0100 02/00 a01 op 1 tx 0:8200") && has("send 0100 02/00 a01 op 1 tx 0:8202"));
  {
    static const uint8_t rec[] = { 0x01, 0x01, 0x82, 0x00, 0x01, 0x05, 0x41, 0x00 };
    f_inject(0x0100, 0x02, 0x00, 0xA01, MOST_OP_STATUS, rec, sizeof rec);
  }
  CHECK(l->poll(l, &rx) == 1);
  CHECK(rx.fb == 0x02 && rx.fkt == 0xA01 && rx.src == 0x0100 && rx.dst == 0x0010 && rx.n == 8 && rx.full == 8 && rx.normal);
  CHECK(l->host_of[0] == 0x0101 && l->host_of[1] == 0 && l->registry);
  CHECK(l->poll(l, &rx) == 0);

  /* single calls: type 0 and 1 plain, type 4 through the packetizer with a flush 0x300 */
  f_clear();
  {
    static const uint8_t d[] = { 0x00, 0x05 };
    CHECK(l->send(l, 0x101, MOST_FB_HUD, 0, F_GETSIZE, MOST_OP_START_RA, d, 2, 0) == 0);
    CHECK(l->send(l, 0x101, MOST_FB_HUD, 0, F_GETSIZE, MOST_OP_START_RA, d, 2, 1) == 0);
    CHECK(l->send(l, 0x101, MOST_FB_HUD, 0, F_SETVIS, MOST_OP_START_RA, d, 2, 4) == 0);
    CHECK(l->send(l, 0, MOST_FB_HUD, 0, F_SETVIS, MOST_OP_START_RA, d, 2, 0) != 0); /* no address: refused */
  }
  CHECK(has("send 0101 82/00 c04 op 6 tx 0:0005\nsend 0101 82/00 c04 op 6 tx 0:0005\n"));
  CHECK(has("send 0101 82/00 204 op 6 tx 2:0005\nflush 0101 82/00 300 op 0\n"));

  /* a picture's records: each into the packetizer, one flush */
  f_clear();
  {
    static const uint8_t rec[] = { 0x21, 0xB6, 0x00, 0x03, 0x00, 0x05, 0x04,             /* 21B ImageSetFillColor */
                                   0x21, 0xD6, 0x00, 0x02, 0x00, 0x05 };                 /* 21D (cut short for the test) */
    CHECK(l->send_batch(l, 0x101, 2, rec, sizeof rec) == 0);
  }
  CHECK(!strcmp(f_log(), "send 0101 82/02 21b op 6 tx 2:000504\nsend 0101 82/02 21d op 6 tx 2:0005\nflush 0101 82/02 300 op 0\n"));

  /* the cluster's answer, as vmostd hands it on */
  {
    static const uint8_t a[] = { 0x00, 0x05, 0x00, 0xB0, 0x00, 0x7E };
    f_inject(0x0101, MOST_FB_HUD, 0, F_GETSIZE, MOST_OP_RESULTACK, a, sizeof a);
  }
  CHECK(l->poll(l, &rx) == 1);
  CHECK(rx.src == 0x101 && rx.fb == MOST_FB_HUD && rx.fkt == F_GETSIZE && rx.op == MOST_OP_RESULTACK && rx.n == 6 && rx.d[3] == 0xB0);
  CHECK(rx.hash == most_hash(rx.d, 6));

  /* the library drops the connection: detached at once, nothing sent, a new connection 5 s later with the shadows again */
  f_clear();
  f_drop();
  CHECK(l->poll(l, &rx) == 0);
  CHECK(!l->registered && !l->attached);
  CHECK(l->send(l, 0x101, MOST_FB_HUD, 0, F_SETVIS, MOST_OP_START_RA, (const uint8_t *)"\0\5", 2, 0) != 0);
  g_now += 4000;
  CHECK(l->poll(l, &rx) == 0 && !l->registered);
  g_now += 1500;
  CHECK(l->poll(l, &rx) == 0);
  CHECK(l->registered && l->attached && has("connect flag 0") && has("shadow 82/00"));
  CHECK(!has("send 0100 02/00 a01")); /* the terminal's address is known: no new question */

  l->close(l);
  CHECK(!l->registered);
  printf("vmost link: %s\n", fails ? "FAILED" : "ok");
  return fails ? 1 : 0;
}
