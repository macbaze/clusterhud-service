/* spawn.c - the one place the library starts a process. */
#include "../port/chs_port.h"
#include "spawn.h"

#ifdef CHS_HOST

/* A computer: only when CHS_SVC_BIN names the service executable. The child is not waited for here; chs_spawn_reap() collects it
 * without blocking once it has exited. */
static pid_t g_child;

void chs_spawn_reap(void)
{
  int st;
  if (g_child > 0 && waitpid(g_child, &st, WNOHANG) != 0) g_child = 0; /* collected, or not ours any more */
}

int chs_spawn_service(void)
{
  const char *bin = getenv("CHS_SVC_BIN");
  pid_t p;
  if (!bin || !*bin) return -1;
  p = fork();
  if (p < 0) return -1;
  if (p == 0) {
    int fd;
    long top = sysconf(_SC_OPEN_MAX);
    /* only stdin, stdout and stderr go to the service: the app's sockets must not live on in it (a worker's lease socket held
     * by the service locked the worker out of its own gateway: iDriveDeck ShiftDeck in IDEmu) */
    if (top < 64 || top > 4096) top = 4096;
    for (fd = 3; fd < top; fd++) close(fd);
    setsid();
    fd = open("/dev/null", O_RDONLY);
    if (fd >= 0) { dup2(fd, 0); if (fd > 2) close(fd); }
    execl(bin, bin, (char *)0);
    _exit(127);
  }
  g_child = p;
  return 0;
}

#elif defined(CHS_LINUX)

/* EntryNav2 (research, docs/ENTRYNAV2.md): no spawnle. Fork twice so that the service is not the app's child (the app never has
 * to reap it, as P_NOWAITO on QNX), then exec /bin/sh with the same one-line script the QNX branch runs:
 *   CLUSTERHUD_HOME='<home>' LD_PRELOAD='<home>/libclusterhud-svc.so' exec /bin/cat < /dev/null > /dev/null 2>&1
 * The intermediate child exits at once; the waitpid for it is the only wait and lasts one fork. Between fork and exec only
 * async-signal-safe calls (setsid, execle, _exit): the app may have threads (CARPLAY has many). Nothing is left to reap. */
static char g_script[512];
static char *g_envp[8];
static char g_ld[1024];
static char g_path[] = "PATH=/bin:/usr/bin:/sbin:/usr/sbin:/usr/local/bin";

/* chs_poll() calls this on every platform since clusterhud 0.5 (the service became the app's own child on the computer
 * and on QNX). Here it never is: nothing to collect. */
void chs_spawn_reap(void)
{
}

static int put(char *dst, int at, int cap, const char *s)
{
  while (*s && at < cap - 1) dst[at++] = *s++;
  dst[at] = 0;
  return at;
}


int chs_spawn_service(void)
{
  const char *home = getenv("CLUSTERHUD_HOME");
  const char *ld = getenv("LD_LIBRARY_PATH");
  const char *p;
  int n, k = 0, pid, st;

  if (!home || !*home) home = CHS_HOME_DEFAULT;
  for (p = home; *p; p++)
    if (*p == '\'') { home = CHS_HOME_DEFAULT; break; }
  n = put(g_script, 0, (int)sizeof g_script, "CLUSTERHUD_HOME='");
  n = put(g_script, n, (int)sizeof g_script, home);
  n = put(g_script, n, (int)sizeof g_script, "' LD_PRELOAD='");
  n = put(g_script, n, (int)sizeof g_script, home);
  n = put(g_script, n, (int)sizeof g_script, "/libclusterhud-svc.so' exec /bin/cat < /dev/null > /dev/null 2>&1");
  if (n >= (int)sizeof g_script - 1) return -1;
  g_envp[k++] = g_path;
  if (ld && *ld) {
    n = put(g_ld, 0, (int)sizeof g_ld, "LD_LIBRARY_PATH=");
    n = put(g_ld, n, (int)sizeof g_ld, ld);
    if (n < (int)sizeof g_ld - 1) g_envp[k++] = g_ld;
  }
  g_envp[k] = 0;

  pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    if (fork() == 0) {
      setsid();
      execle("/bin/sh", "sh", "-c", g_script, (char *)0, g_envp);
    }
    _exit(0);
  }
  waitpid(pid, &st, 0);
  return 0;
}

#else

#define CHS_DEFAULT_HOME CHS_HOME_DEFAULT

/* The head unit: started like nbtevo-carplay-advanced's helpers, but with spawn() and an explicit descriptor map (below) (rghook.c rg_watch_once, rghook.c:1353-1378, which is
 * known to work in the car, used spawnle(P_NOWAITO, "/bin/ksh", "ksh", "-c", <script>, 0, envp)) with a script that runs
 *   LD_PRELOAD=<lib> /bin/cat < /dev/null > /dev/null 2>&1
 * spawnle hands every descriptor of the app on to ksh and the service, and an app's sockets then live on in the service: in IDEmu
 * (MINI F54) iDriveDeck's ShiftDeck worker lost its own gateway lease socket and HSFZ connection to the service it started.
 * spawn() with a map of three descriptors (all /dev/null) gives the child only those, as iDriveDeck's plugin starts its
 * workers; signals as there: the defaults, nothing blocked. The child is ours now: chs_spawn_reap() collects it once it ends. /bin/cat is only a host process: the preload's
 * constructor runs the service and ends the process (src/svc/main_qnx.c or src/svc/main_preload.c for entrynav2). Static buffers: no heap. The directory goes into
 * the script in single quotes, so a quote in it is refused (the default is used).
 *
 * The environment: the app's own values of the names below, never all of it (the app's LD_PRELOAD must not reach the service).
 * PATH alone was not enough in the car (F54, 2026-12-09): the MOST back end dlopens libsys_dsi_colibry.gpp.so.8 from /opt/sys/lib,
 * which loads only with the unit's LD_LIBRARY_PATH ("most: ... not found", nothing drawn); with mm-ipod's LD_LIBRARY_PATH and DSI
 * variables the same service found the HUD at once. Without an LD_LIBRARY_PATH in the app the default below is used. */
static char g_script[512];
static int g_child;
static char g_envbuf[2048];
static char *g_envp[16];

static const char *const k_env_names[] = {
  "LD_LIBRARY_PATH", "DSI_IP_ADDRESS", "DSI_APS_PARTITION_NAME", "COMMONAPI_DSI_CONFIG", "COMMONAPI_SOMEIP_CONFIG",
  "COMMONAPI_SOMEIP_SERVICES", "SOMEIP_CONFIG", "MALLOC_MMAP_NOZERO", 0};
#define CHS_DEFAULT_PATH "PATH=/boot/bin:/bin:/usr/bin:/proc/boot:/opt/sys/bin"
#define CHS_DEFAULT_LDPATH "/boot/lib:/lib:/opt/sys/lib:/opt/share/lib"

static int put(char *dst, int at, int cap, const char *s)
{
  while (*s && at < cap - 1) dst[at++] = *s++;
  dst[at] = 0;
  return at;
}

/* one NAME=value into g_envbuf at *at; 0 when it did not fit */
static char *env_put(int *at, const char *name, const char *val)
{
  char *s = g_envbuf + *at;
  int n = *at;
  n = put(g_envbuf, n, (int)sizeof g_envbuf, name);
  n = put(g_envbuf, n, (int)sizeof g_envbuf, "=");
  n = put(g_envbuf, n, (int)sizeof g_envbuf, val);
  if (n >= (int)sizeof g_envbuf - 1) { g_envbuf[*at] = 0; return 0; }
  *at = n + 1;
  return s;
}

static void build_env(void)
{
  int at = 0, k = 0, i;
  const char *v;
  char *s;
  g_envp[k++] = (char *)CHS_DEFAULT_PATH;
  for (i = 0; k_env_names[i] && k < (int)(sizeof g_envp / sizeof g_envp[0]) - 1; i++) {
    v = getenv(k_env_names[i]);
    if ((!v || !*v) && i == 0) v = CHS_DEFAULT_LDPATH;
    if (!v || !*v) continue;
    s = env_put(&at, k_env_names[i], v);
    if (s) g_envp[k++] = s;
  }
  g_envp[k] = 0;
}

int chs_spawn_service(void)
{
  const char *home = getenv("CLUSTERHUD_HOME");
  const char *p;
  int n;

  if (!home || !*home) home = CHS_DEFAULT_HOME;
  for (p = home; *p; p++)
    if (*p == '\'') { home = CHS_DEFAULT_HOME; break; }
  n = put(g_script, 0, (int)sizeof g_script, "CLUSTERHUD_HOME='");
  n = put(g_script, n, (int)sizeof g_script, home);
  n = put(g_script, n, (int)sizeof g_script, "' LD_PRELOAD='");
  n = put(g_script, n, (int)sizeof g_script, home);
  n = put(g_script, n, (int)sizeof g_script, "/libclusterhud-svc.so' /bin/cat < /dev/null > /dev/null 2>&1");
  if (n >= (int)sizeof g_script - 1) return -1; /* cut short: do not run half a command */
  build_env();
  {
    static char a0[] = "ksh", a1[] = "-c";
    char *argv[4];
    int fds[3], null = open("/dev/null", O_RDWR), pid;
    struct chs_inheritance inh;
    if (null < 0) return -1;
    fds[0] = fds[1] = fds[2] = null;
    memset(&inh, 0, sizeof inh);
    inh.flags = CHS_SPAWN_SIGMASK_SIGDEF;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    argv[0] = a0;
    argv[1] = a1;
    argv[2] = g_script;
    argv[3] = 0;
    pid = spawn("/bin/ksh", 3, fds, &inh, argv, g_envp);
    close(null);
    if (pid == -1) return -1;
    g_child = pid;
  }
  return 0;
}

void chs_spawn_reap(void)
{
  if (g_child > 0 && waitpid(g_child, 0, WNOHANG) != 0) g_child = 0;
}

#endif
