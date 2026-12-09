/* navwatch.c - BMW's navigation guiding or not, asked over D-Bus (navwatch.h). EntryNav2 (CHS_LINUX) only; on the host only when a
 * test names a stand-in library (CHS_DBUS_LIB); on QNX it compiles to nothing.
 *
 * What is asked, read in Entry Evo 002_079 (3bbc libBusinessLogicCommonAPI.so: introspection XML and the CommonAPI address
 * "local:com.bmw.navigation.guiding.Guiding:com.bmw.navigation.guiding.Guiding.MainInstance"; HmiMain3D has the same proxy):
 *   interface com.bmw.navigation.guiding.Guiding, method getGuidanceActiveAttribute, reply one boolean "value".
 *   bus name com.bmw.navigation.guiding.Guiding.MainInstance, object /com/bmw/navigation/guiding/Guiding/MainInstance (the
 *   CommonAPI-D-Bus default for that address; the same pair Jiraiya43/EntryNav2-Android-Auto evo_bmw_guidance uses on cars).
 * The session bus: unix:path=/tmp/session_bus_socket (etc/profile.d/dbus-session.sh, dbus_session.socket); its policy lets any
 * user connect (etc/dbus-1/session-local.conf: allow user="*"), so the service may run as carplay.
 *
 * libdbus-1.so.3 is loaded with dlopen. Nothing blocks in the loop: one call at a time with send_with_reply, then
 * read_write_dispatch(0) each tick until the pending call completes; a new question every 1 s, at most 2 s per question. The bus
 * HELLO (dbus_bus_register) is the one round trip that waits, once at start and after a lost connection (at most every 10 s).
 * exit_on_disconnect is switched off: libdbus would otherwise _exit the process when the bus goes away.
 */
#include "svc.h"
#include "navwatch.h"

#if defined(CHS_LINUX) || defined(CHS_HOST)

#define NAV_BUS   "com.bmw.navigation.guiding.Guiding.MainInstance"
#define NAV_PATH  "/com/bmw/navigation/guiding/Guiding/MainInstance"
#define NAV_IFACE "com.bmw.navigation.guiding.Guiding"
#define NAV_GET   "getGuidanceActiveAttribute"
#define BUS_ADDR  "unix:path=/tmp/session_bus_socket"
#define ASK_MS    1000u
#define WAIT_MS   2000
#define REOPEN_MS 10000u
#define DBUS_TYPE_INVALID 0
#define DBUS_TYPE_BOOLEAN ((int)'b')
#define DBUS_MESSAGE_TYPE_METHOD_RETURN 2

/* DBusError: two pointers, a word of bit fields, a pointer; room for both ABIs */
struct dbus_err { const char *name, *message; unsigned bits; void *pad; void *spare[4]; };

static struct {
  void *(*open_private)(const char *, struct dbus_err *);
  unsigned (*bus_register)(void *, struct dbus_err *);
  void (*set_exit)(void *, unsigned);
  unsigned (*is_connected)(void *);
  void (*conn_close)(void *);
  void (*conn_unref)(void *);
  unsigned (*rwd)(void *, int);
  void *(*new_call)(const char *, const char *, const char *, const char *);
  unsigned (*send_reply)(void *, void *, void **, int);
  void (*msg_unref)(void *);
  int (*msg_type)(void *);
  unsigned (*get_args)(void *, struct dbus_err *, int, ...);
  unsigned (*completed)(void *);
  void *(*steal)(void *);
  void (*pend_unref)(void *);
  void (*err_init)(struct dbus_err *);
  void (*err_free)(struct dbus_err *);
} D;

static struct {
  uint8_t on, loaded, wrote;
  int8_t state;        /* 1, 0, -1 */
  int8_t written;      /* what the file says now: 1 route, 0, -1 nothing written yet */
  void *conn, *pend;
  uint32_t ask_at, sent_at, open_at;
  char addr[128];
  char path[CHS_SHM_PATH_MAX];
} W;

static int load(void)
{
  const char *name = getenv("CHS_DBUS_LIB");
  void *h;
#ifdef CHS_HOST
  if (!name || !*name) return -1; /* a computer has no BMW navigation: tests only */
#endif
  h = dlopen(name && *name ? name : "libdbus-1.so.3", RTLD_NOW);
  if (!h) return -1;
  *(void **)&D.open_private = dlsym(h, "dbus_connection_open_private");
  *(void **)&D.bus_register = dlsym(h, "dbus_bus_register");
  *(void **)&D.set_exit = dlsym(h, "dbus_connection_set_exit_on_disconnect");
  *(void **)&D.is_connected = dlsym(h, "dbus_connection_get_is_connected");
  *(void **)&D.conn_close = dlsym(h, "dbus_connection_close");
  *(void **)&D.conn_unref = dlsym(h, "dbus_connection_unref");
  *(void **)&D.rwd = dlsym(h, "dbus_connection_read_write_dispatch");
  *(void **)&D.new_call = dlsym(h, "dbus_message_new_method_call");
  *(void **)&D.send_reply = dlsym(h, "dbus_connection_send_with_reply");
  *(void **)&D.msg_unref = dlsym(h, "dbus_message_unref");
  *(void **)&D.msg_type = dlsym(h, "dbus_message_get_type");
  *(void **)&D.get_args = dlsym(h, "dbus_message_get_args");
  *(void **)&D.completed = dlsym(h, "dbus_pending_call_get_completed");
  *(void **)&D.steal = dlsym(h, "dbus_pending_call_steal_reply");
  *(void **)&D.pend_unref = dlsym(h, "dbus_pending_call_unref");
  *(void **)&D.err_init = dlsym(h, "dbus_error_init");
  *(void **)&D.err_free = dlsym(h, "dbus_error_free");
  if (!D.open_private || !D.bus_register || !D.set_exit || !D.is_connected || !D.conn_close || !D.conn_unref || !D.rwd ||
      !D.new_call || !D.send_reply || !D.msg_unref || !D.msg_type || !D.get_args || !D.completed || !D.steal || !D.pend_unref ||
      !D.err_init || !D.err_free)
    return -1;
  return 0;
}

static void write_flag(int guiding)
{
  int fd;
  const char *s = guiding ? "route\n" : "0\n";
  if (W.written == guiding) return;
  fd = open(W.path, O_WRONLY | O_CREAT | O_TRUNC, CHS_FILE_MODE);
  if (fd < 0) {
    chs_log(0, "nav: cannot write %s", W.path);
    return;
  }
  chs_shared(W.path, CHS_FILE_MODE);
  if (write(fd, s, chs_slen(s)) < 0) { /* the next change writes again */ }
  close(fd);
  W.written = (int8_t)guiding;
  W.wrote = 1;
}

static void set_state(int s)
{
  if (s == W.state) return;
  chs_log(1, "nav: BMW navigation %s", s > 0 ? "guides" : s == 0 ? "does not guide" : "not known (no answer)");
  W.state = (int8_t)s;
  /* not known: nothing is claimed for BMW, a route we had written ends */
  write_flag(s > 0);
}

static void drop_conn(const char *why)
{
  if (W.pend) D.pend_unref(W.pend);
  W.pend = 0;
  if (W.conn) {
    chs_log(1, "nav: D-Bus connection dropped (%s)", why);
    D.conn_close(W.conn);
    D.conn_unref(W.conn);
  }
  W.conn = 0;
  set_state(-1);
}

static void open_conn(uint32_t now)
{
  struct dbus_err e;
  W.open_at = now | 1u;
  D.err_init(&e);
  W.conn = D.open_private(W.addr, &e);
  D.err_free(&e);
  if (!W.conn) return;
  D.set_exit(W.conn, 0);
  D.err_init(&e);
  if (!D.bus_register(W.conn, &e)) {
    D.err_free(&e);
    D.conn_close(W.conn);
    D.conn_unref(W.conn);
    W.conn = 0;
    return;
  }
  D.err_free(&e);
  chs_log(1, "nav: on the session bus %s", W.addr);
}

static void finish(void)
{
  void *r = D.steal(W.pend);
  int s = -1;
  D.pend_unref(W.pend);
  W.pend = 0;
  if (r) {
    if (D.msg_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
      unsigned b = 0;
      struct dbus_err e;
      D.err_init(&e);
      if (D.get_args(r, &e, DBUS_TYPE_BOOLEAN, &b, DBUS_TYPE_INVALID)) s = b ? 1 : 0;
      D.err_free(&e);
    }
    D.msg_unref(r);
  }
  set_state(s);
}

void navwatch_start(const char *shm_dir)
{
  char v[8];
  const char *a = getenv("CHS_DBUS_ADDR");
  memset(&W, 0, sizeof W);
  W.state = -1;
  W.written = -1;
  if (prefs_get("navwatch_off", v, sizeof v) == 0) {
    chs_log(1, "nav: off (switch navwatch_off)");
    return;
  }
  if (load() != 0) return;
  W.loaded = 1;
  chs_scopy(W.addr, a && *a ? a : BUS_ADDR, sizeof W.addr);
  chs_scopy(W.path, shm_dir, sizeof W.path);
  chs_scat(W.path, "/clusterhud-ric-factory", sizeof W.path);
  W.on = 1;
}

void navwatch_step(uint32_t now)
{
  if (!W.on) return;
  if (!W.conn) {
    if (!W.open_at || chs_since(now, W.open_at) >= (int32_t)REOPEN_MS) open_conn(now);
    if (!W.conn) return;
    W.ask_at = now;
  }
  if (!D.is_connected(W.conn)) {
    drop_conn("bus gone");
    return;
  }
  if (!D.rwd(W.conn, 0)) {
    drop_conn("read failed");
    return;
  }
  if (W.pend) {
    if (D.completed(W.pend)) finish();
    else if (chs_since(now, W.sent_at) > WAIT_MS) {
      D.pend_unref(W.pend);
      W.pend = 0;
      set_state(-1);
    }
    return;
  }
  if (chs_since(now, W.ask_at) < 0) return;
  W.ask_at = now + ASK_MS;
  {
    void *m = D.new_call(NAV_BUS, NAV_PATH, NAV_IFACE, NAV_GET);
    if (!m) return;
    if (!D.send_reply(W.conn, m, &W.pend, WAIT_MS) || !W.pend) W.pend = 0;
    else W.sent_at = now;
    D.msg_unref(m);
  }
}

void navwatch_stop(void)
{
  if (!W.on) return;
  if (W.wrote && W.written == 1) {
    W.written = -1;
    write_flag(0);
  }
  if (W.pend) D.pend_unref(W.pend);
  W.pend = 0;
  if (W.conn) {
    D.conn_close(W.conn);
    D.conn_unref(W.conn);
  }
  W.conn = 0;
  W.on = 0;
}

int navwatch_state(void) { return W.state; }

#else /* QNX: nobody to ask from here */

void navwatch_start(const char *shm_dir) { (void)shm_dir; }
void navwatch_step(uint32_t now_ms) { (void)now_ms; }
void navwatch_stop(void) {}
int navwatch_state(void) { return -1; }

#endif
