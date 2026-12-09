/* Log to $CHS_SHM_DIR/clusterhud.log. Lines start with the part name. */
#include "svc.h"

int svc_log_level = 1;
static int g_fd = -1;
static uint32_t g_bytes;
static char g_path[CHS_SHM_PATH_MAX];

#define LOG_MAX_BYTES (256u * 1024u) /* /dev/shmem is RAM: start over past this */

void svc_log_open(const char *dir)
{
  chs_scopy(g_path, dir, sizeof g_path);
  chs_scat(g_path, "/clusterhud.log", sizeof g_path);
  g_fd = open(g_path, O_WRONLY | O_CREAT | O_APPEND, CHS_FILE_MODE);
  if (g_fd >= 0) chs_shared(g_path, CHS_FILE_MODE);
  g_bytes = 0;
}

void svc_log_close(void)
{
  if (g_fd >= 0) close(g_fd);
  g_fd = -1;
}

void chs_log(int level, const char *fmt, ...)
{
  char buf[256];
  unsigned n;
  va_list ap;
  if (level > svc_log_level || g_fd < 0) return;
  n = chs_dec(buf, chs_mono_ms());
  buf[n++] = ' ';
  va_start(ap, fmt);
  {
    int r = vsnprintf(buf + n, sizeof buf - n - 1, fmt, ap);
    if (r < 0) r = 0;
    if ((unsigned)r > sizeof buf - n - 2) r = (int)(sizeof buf - n - 2);
    n += (unsigned)r;
  }
  va_end(ap);
  buf[n++] = '\n';
  if (g_bytes + n > LOG_MAX_BYTES) {
    close(g_fd);
    g_fd = open(g_path, O_WRONLY | O_CREAT | O_TRUNC, CHS_FILE_MODE);
    g_bytes = 0;
    if (g_fd < 0) return;
  }
  if (write(g_fd, buf, n) > 0) g_bytes += n;
}
