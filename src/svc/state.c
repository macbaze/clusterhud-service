/* state file: <shm>/clusterhud-state = struct chs_caps + a text part. */
#include "svc.h"

static char g_path[CHS_SHM_PATH_MAX];
static uint8_t g_last[sizeof(struct chs_caps) + 768];
static unsigned g_last_n;

static const char *const k_display[CHS_DISPLAYS] = {"cluster", "hud"};
static const char *const k_area[CHS_AREAS] = {"guidance", "side", "map"};

void state_init(const char *dir)
{
  chs_scopy(g_path, dir, sizeof g_path);
  chs_scat(g_path, "/clusterhud-state", sizeof g_path);
  g_last_n = 0;
}

static unsigned put(uint8_t *buf, unsigned n, const char *s)
{
  unsigned l = chs_slen(s);
  if (n + l > sizeof g_last) l = (unsigned)sizeof g_last - n;
  memcpy(buf + n, s, l);
  return n + l;
}

/* a log line for each area whose owner changed (the state file is written with every change, so this sees each one) */
static char g_owner[CHS_DISPLAYS][CHS_AREAS][16];

static void owners_log(const struct chs_caps *caps)
{
  unsigned d, a;
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) {
      const struct chs_area_caps *ac = &caps->display[d].area[a];
      if (chs_seq(ac->owner, g_owner[d][a])) continue;
      chs_log(1, "core: %s.%s now %s%s (was %s)", k_display[d], k_area[a], ac->owner[0] ? ac->owner : "nobody's",
              ac->owner_level == 0 ? " (BMW's own output)" : "", g_owner[d][a][0] ? g_owner[d][a] : "nobody's");
      chs_scopy(g_owner[d][a], ac->owner, sizeof g_owner[d][a]);
    }
}

void state_write(const struct chs_caps *caps, uint32_t epoch)
{
  uint8_t buf[sizeof g_last];
  char num[12], line[64];
  unsigned n = sizeof *caps, d, a;
  int fd;
  owners_log(caps);
  memcpy(buf, caps, sizeof *caps);
  n = put(buf, n, "epoch=");
  chs_dec(num, epoch);
  n = put(buf, n, num);
  n = put(buf, n, "\nfamily=");
  n = put(buf, n, caps->family);
  n = put(buf, n, "\n");
  for (d = 0; d < CHS_DISPLAYS; d++)
    for (a = 0; a < CHS_AREAS; a++) {
      const struct chs_area_caps *ac = &caps->display[d].area[a];
      chs_scopy(line, k_display[d], sizeof line);
      chs_scat(line, ".", sizeof line);
      chs_scat(line, k_area[a], sizeof line);
      chs_scat(line, "=", sizeof line);
      n = put(buf, n, line);
      n = put(buf, n, ac->owner);
      n = put(buf, n, " level=");
      chs_dec(num, ac->owner_level);
      n = put(buf, n, num);
      n = put(buf, n, "\n");
    }
  if (n == g_last_n && memcmp(buf, g_last, n) == 0) return; /* only when it changes */
  /* In place (PROTOCOL.md "State file"): /dev/shmem on QNX cannot rename files. The file is cut to nothing, the whole text is written
   * with `size` (the first four bytes) at 0, and `size` is set last by rewriting offset 0: a reader that finds the file empty or
   * `size` 0 reads again. The only seek is to offset 0. */
  g_last_n = 0; /* until it is complete, the next pass writes it again */
  fd = open(g_path, O_WRONLY | O_CREAT | O_TRUNC, CHS_FILE_MODE);
  if (fd < 0) return;
  chs_shared(g_path, CHS_FILE_MODE);
  {
    uint32_t zero = 0, size = (uint32_t)caps->size;
    memcpy(buf, &zero, 4);
    if (write(fd, buf, n) != (long)n || chs_lseek(fd, 0, SEEK_SET) < 0 || write(fd, &size, 4) != 4) {
      close(fd);
      return;
    }
  }
  close(fd);
  memcpy(g_last, buf, n);
  memcpy(g_last, caps, 4); /* what g_last compares against is the buffer as built */
  g_last_n = n;
}

void state_remove(void)
{
  if (g_path[0]) unlink(g_path);
  g_last_n = 0;
}
