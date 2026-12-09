/* prefs: the user's switches, one file per key under $CLUSTERHUD_HOME/prefs/. */
#include "svc.h"

#define DEFAULT_HOME CHS_HOME_DEFAULT

static char g_dir[160];

static const char *const k_display[CHS_DISPLAYS] = {"cluster", "hud"};
static const char *const k_area[CHS_AREAS] = {"guidance", "side", "map"};

void prefs_init(void)
{
  char home[128];
  const char *e = getenv("CLUSTERHUD_HOME");
  chs_scopy(home, e && e[0] ? e : DEFAULT_HOME, sizeof home);
  mkdir(home, CHS_DIR_MODE);
  chs_scopy(g_dir, home, sizeof g_dir);
  chs_scat(g_dir, "/prefs", sizeof g_dir);
  if (mkdir(g_dir, CHS_DIR_MODE) == 0) chs_shared(g_dir, CHS_DIR_MODE); /* other users write keys here (tmp + rename) */
}

int prefs_key_ok(const char *key)
{
  unsigned n = 0;
  if (!key) return 0;
  while (key[n]) {
    char c = key[n];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    if (++n > 31) return 0;
  }
  return n >= 1;
}

static void path_of(char *out, unsigned n, const char *key, const char *prefix)
{
  chs_scopy(out, g_dir, n);
  chs_scat(out, "/", n);
  if (prefix) chs_scat(out, prefix, n);
  chs_scat(out, key, n);
}

int prefs_get(const char *key, char *value, unsigned n)
{
  char p[224];
  int fd;
  long r;
  unsigned len;
  if (!prefs_key_ok(key) || n == 0) return -1;
  path_of(p, sizeof p, key, 0);
  fd = open(p, O_RDONLY, 0);
  if (fd < 0) return -1;
  r = read(fd, value, n - 1);
  close(fd);
  len = r > 0 ? (unsigned)r : 0;
  while (len && (value[len - 1] == '\n' || value[len - 1] == '\r' || value[len - 1] == ' ')) len--;
  value[len] = 0;
  return 0; /* a file that exists is a switch that is set, even an empty one */
}

int prefs_set(const char *key, const char *value)
{
  char p[224], t[224];
  int fd;
  unsigned n;
  if (!prefs_key_ok(key)) return CHS_E_ARG;
  path_of(p, sizeof p, key, 0);
  if (!value || !value[0]) {
    unlink(p);
    return 0;
  }
  path_of(t, sizeof t, key, ".tmp-"); /* '.' cannot be in a key: no clash */
  fd = open(t, O_WRONLY | O_CREAT | O_TRUNC, CHS_FILE_MODE);
  if (fd < 0) return CHS_E_NOT_ALLOWED;
  chs_shared(t, CHS_FILE_MODE);
  n = chs_slen(value);
  if (write(fd, value, n) != (long)n) {
    close(fd);
    unlink(t);
    return CHS_E_NOT_ALLOWED;
  }
  close(fd);
  if (rename(t, p) < 0) {
    unlink(t);
    return CHS_E_NOT_ALLOWED;
  }
  return 0;
}

static int exists(const char *key)
{
  char v[8];
  return prefs_get(key, v, sizeof v) == 0;
}

static void load_order(char dst[ARB_ORDER_MAX][16], const char *val)
{
  unsigned n = 0;
  while (*val && n < ARB_ORDER_MAX) {
    unsigned l = 0;
    while (*val == ' ' || *val == '\t' || *val == ',') val++;
    if (!*val) break;
    while (val[l] && val[l] != ' ' && val[l] != '\t' && val[l] != ',') l++;
    if (l <= 15) {
      memcpy(dst[n], val, l);
      dst[n][l] = 0;
      n++;
    }
    val += l;
  }
  while (n < ARB_ORDER_MAX) dst[n++][0] = 0;
}

/* Fills the switch-driven parts of the arbiter's environment (order, off,
 * urgent_off, standalone, display off) and the flags the core itself reads. */
void prefs_load(struct arb_env *env, const struct svc_session *sess, struct prefs_flags *f)
{
  unsigned d, a, i, no = 0, nu = 0, nn = 0;
  char key[40], val[168];
  memset(env->order, 0, sizeof env->order);
  memset(env->off_app, 0, sizeof env->off_app);
  memset(env->urgent_off, 0, sizeof env->urgent_off);
  memset(env->near_off, 0, sizeof env->near_off);
  for (d = 0; d < CHS_DISPLAYS; d++) {
    chs_scopy(key, "off_", sizeof key);
    chs_scat(key, k_display[d], sizeof key);
    env->display[d].off = (uint8_t)exists(key);
    for (a = 0; a < CHS_AREAS; a++) {
      chs_scopy(key, "order_", sizeof key);
      chs_scat(key, k_display[d], sizeof key);
      chs_scat(key, "_", sizeof key);
      chs_scat(key, k_area[a], sizeof key);
      val[0] = 0;
      prefs_get(key, val, sizeof val);
      load_order(env->order[d][a], val);
    }
  }
  for (i = 0; i < SVC_MAX_SESSIONS; i++) {
    if (!sess[i].used) continue;
    chs_scopy(key, "off_", sizeof key);
    chs_scat(key, sess[i].app, sizeof key);
    if (no < ARB_ORDER_MAX && exists(key)) chs_scopy(env->off_app[no++], sess[i].app, 16);
    chs_scopy(key, "urgent_off_", sizeof key);
    chs_scat(key, sess[i].app, sizeof key);
    if (nu < ARB_ORDER_MAX && exists(key)) chs_scopy(env->urgent_off[nu++], sess[i].app, 16);
    chs_scopy(key, "near_off_", sizeof key);
    chs_scat(key, sess[i].app, sizeof key);
    if (nn < ARB_ORDER_MAX && exists(key)) chs_scopy(env->near_off[nn++], sess[i].app, 16);
  }
  env->standalone = (uint8_t)exists("standalone");
  /* switch keep, or CHS_KEEP in the environment: a service a supervisor starts (EntryNav2's clusterhud.service) never ends when
   * idle, so no app has to start a second one under its own user */
  {
    const char *k = getenv("CHS_KEEP");
    f->keep = (uint8_t)(exists("keep") || (k && k[0] && !(k[0] == '0' && !k[1])));
  }
  val[0] = 0;
  f->log = 1;
  if (prefs_get("log", val, sizeof val) == 0 && val[0] >= '0' && val[0] <= '2') f->log = (uint8_t)(val[0] - '0');
}

void prefs_load_overlay(struct ovl_env *o, const struct svc_session *sess)
{
  unsigned d, i, nb = 0;
  char key[40], val[168];
  memset(o->order, 0, sizeof o->order);
  memset(o->base_off, 0, sizeof o->base_off);
  for (d = 0; d < CHS_DISPLAYS; d++) {
    chs_scopy(key, "order_", sizeof key);
    chs_scat(key, k_display[d], sizeof key);
    chs_scat(key, "_overlay", sizeof key);
    val[0] = 0;
    prefs_get(key, val, sizeof val);
    load_order(o->order[d], val);
  }
  for (i = 0; i < SVC_MAX_SESSIONS; i++) {
    if (!sess[i].used) continue;
    chs_scopy(key, "overlay_off_", sizeof key);
    chs_scat(key, sess[i].app, sizeof key);
    if (nb < ARB_ORDER_MAX && exists(key)) chs_scopy(o->base_off[nb++], sess[i].app, 16);
  }
  o->near_off = (uint8_t)exists("overlay_near_off");
}
