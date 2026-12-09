/* fake_dbus.c - stand-in for the parts of libdbus-1.so.3 that src/svc/navwatch.c loads, built as a shared library for
 * tests/navwatch. One connection, one pending call at a time; the test sets how the navigation answers. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

struct err { const char *name, *message; unsigned bits; void *pad; void *spare[4]; };
static int conn_obj, pend_obj, msg_obj, reply_obj;
static int g_connected, g_opened, g_registered, g_exit_set = 1, g_sent, g_completed, g_refuse_open;
static int g_mode;            /* 0 true, 1 false, 2 error reply, 3 never completes */
static char g_last[512];

void *dbus_connection_open_private(const char *addr, struct err *e)
{
  (void)e;
  if (g_refuse_open) return 0;
  g_opened++;
  g_connected = 1;
  snprintf(g_last, sizeof g_last, "open %s", addr);
  return &conn_obj;
}
unsigned dbus_bus_register(void *c, struct err *e) { (void)c; (void)e; g_registered++; return 1; }
void dbus_connection_set_exit_on_disconnect(void *c, unsigned on) { (void)c; g_exit_set = (int)on; }
unsigned dbus_connection_get_is_connected(void *c) { (void)c; return (unsigned)g_connected; }
void dbus_connection_close(void *c) { (void)c; }
void dbus_connection_unref(void *c) { (void)c; }
unsigned dbus_connection_read_write_dispatch(void *c, int ms)
{
  (void)c;
  if (ms != 0) return 0; /* the watcher must never wait */
  if (g_sent && g_mode != 3) g_completed = 1;
  return 1;
}
void *dbus_message_new_method_call(const char *dest, const char *path, const char *iface, const char *m)
{
  snprintf(g_last, sizeof g_last, "call %s %s %s %s", dest, path, iface, m);
  return &msg_obj;
}
unsigned dbus_connection_send_with_reply(void *c, void *m, void **pend, int timeout)
{
  (void)c; (void)m; (void)timeout;
  g_sent++;
  g_completed = 0;
  *pend = &pend_obj;
  return 1;
}
void dbus_message_unref(void *m) { (void)m; }
int dbus_message_get_type(void *m) { (void)m; return g_mode == 2 ? 3 : 2; }
unsigned dbus_message_get_args(void *m, struct err *e, int type, ...)
{
  va_list ap;
  unsigned *b;
  (void)m; (void)e;
  if (type != 'b') return 0;
  va_start(ap, type);
  b = va_arg(ap, unsigned *);
  *b = g_mode == 0;
  va_end(ap);
  return 1;
}
unsigned dbus_pending_call_get_completed(void *p) { (void)p; return (unsigned)g_completed; }
void *dbus_pending_call_steal_reply(void *p) { (void)p; return &reply_obj; }
void dbus_pending_call_unref(void *p) { (void)p; g_sent = 0; }
void dbus_error_init(struct err *e) { memset(e, 0, sizeof *e); }
void dbus_error_free(struct err *e) { (void)e; }

/* ---- for the test ---- */
void fake_mode(int m) { g_mode = m; }
void fake_bus(int up) { g_connected = up; }
void fake_refuse_open(int on) { g_refuse_open = on; }
int fake_opened(void) { return g_opened; }
int fake_exit_set(void) { return g_exit_set; }
const char *fake_last(void) { return g_last; }
