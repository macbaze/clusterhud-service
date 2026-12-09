/* ric_factory.c - the flag-file source of the factory detector (ric_factory.h). */
#include "../../port/chs_port.h"
#include "clusterhud.h"
#include "ric_factory.h"

static char g_path[200];

static unsigned scopy(char *d, unsigned cap, const char *s)
{
  unsigned i = 0;
  while (s[i] && i + 1 < cap) { d[i] = s[i]; i++; }
  d[i] = 0;
  return i;
}

static void file_start(void)
{
  const char *dir = getenv("CHS_SHM_DIR");
  unsigned n;
  if (!dir || !*dir) dir = CHS_SHM_DEFAULT;
  n = scopy(g_path, sizeof g_path, dir);
  scopy(g_path + n, sizeof g_path - n, "/clusterhud-ric-factory");
}

/* case-sensitive search of a short word in the first n bytes */
static int has(const char *s, unsigned n, const char *w)
{
  unsigned i, j;
  for (i = 0; i < n; i++) {
    for (j = 0; w[j] && i + j < n && s[i + j] == w[j]; j++) {}
    if (!w[j]) return 1;
  }
  return 0;
}

uint8_t ric_factory_parse(const char *s, unsigned n)
{
  uint8_t b = 0;
  if (has(s, n, "both") || has(s, n, "route") || has(s, n, "1")) return (uint8_t)((1u << CHS_DISPLAY_CLUSTER) | (1u << CHS_DISPLAY_HUD));
  if (has(s, n, "cluster")) b |= (uint8_t)(1u << CHS_DISPLAY_CLUSTER);
  if (has(s, n, "hud")) b |= (uint8_t)(1u << CHS_DISPLAY_HUD);
  return b;
}

static uint8_t file_poll(uint32_t now)
{
  char buf[32];
  long r;
  int fd;
  (void)now;
  if (!g_path[0]) file_start();
  fd = open(g_path, O_RDONLY);
  if (fd < 0) return 0;
  r = (long)read(fd, buf, sizeof buf);
  close(fd);
  if (r <= 0) return 0;
  return ric_factory_parse(buf, (unsigned)r);
}

static void file_note(int what, uint32_t now) { (void)what; (void)now; }

const struct ric_factory_src ric_factory_file = { "file", file_start, file_poll, file_note };
