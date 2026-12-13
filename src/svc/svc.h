/* svc.h - internal declarations shared by the files of the service core
 * (ipc, sessions, prefs, state, log, core). Not a contract file. */
#ifndef CHS_SVC_H
#define CHS_SVC_H

#include "../port/chs_port.h"
#include "clusterhud.h"
#include "chs_wire.h"
#include "backend.h"
#include "arbiter.h"
#include "util.h"
#include "net.h"
#include "core.h"

#define SVC_MAX_SESSIONS 8   /* 8 sessions x 6 areas = ARB_MAX_CLAIMS */
#define SVC_MAX_BACKENDS 4
#define SVC_MAX_PROBES   8
#define SVC_TICK_MS      50u
#define SVC_IDLE_EXIT_MS 60000u
#define SVC_PROBE_WAIT_MS 10000u
#define SVC_SHM_MAX      (8u << 20)  /* PROTOCOL.md: largest shared file */
#ifndef SVC_PIC_MAX
#define SVC_PIC_MAX      (2u << 20)  /* bytes one stored picture / video unit can take (allocated at start) */
#endif
#ifndef SVC_VID_BOX_PIX
#define SVC_VID_BOX_PIX  (640u * 320u) /* pixels of the nominal box a video is scaled into (allocated at start) */
#endif
#ifndef SVC_PIC_SLOTS
#define SVC_PIC_SLOTS    6           /* pictures kept at once over all sessions */
#endif

/* every kind there is: guidance data, bitmap, video, drawing (0x02 and 0x04 were service-drawn widgets and text) */
#define KINDS_ALL (CHS_KIND_GUIDANCE | CHS_KIND_BITMAP | CHS_KIND_VIDEO | CHS_KIND_DRAWING)

/* ---- sessions ---------------------------------------------------------- */

/* Urgency of one session in one area: the lift is limited to 15 s, then the
 * session has to wait as long as the lift lasted. */
struct svc_urg {
  uint8_t  want_level;  /* from chs_urgent() */
  uint32_t want_until;
  uint8_t  active;      /* a lift is running */
  uint32_t start;
  uint8_t  cooling;
  uint32_t cool_until;
};

struct svc_area {
  uint8_t  claimed, kinds;
  uint8_t  preempted;   /* told PREEMPTED and not yet RESUMED */
  uint8_t  was_fresh;
  uint32_t flags;
  uint32_t active_since;
  struct svc_urg urg;
  /* bitmap */
  int8_t   pic_slot;    /* -1 none */
  int16_t  pic_x, pic_y;
  uint16_t pic_w, pic_h;
  uint32_t pic_stride;
  uint8_t  pic_flags, pic_slotno, pic_colours;
  uint32_t b_rev;
  /* video */
  uint8_t  video_on;
  uint32_t v_arrived;   /* service clock when the last video unit came in */
  /* drawing: the latest one, kept until replaced, removed, released or the session ends (5.2 KB per area, in the static
   * session table: the service allocates nothing for it) */
  uint8_t  has_d;
  uint32_t d_rev;       /* changes with every accepted drawing and every removal */
  struct chs_drawing d;
};

struct svc_session {
  uint8_t  used;
  uint32_t id;
  char     app[16];
  struct chs_addr addr;
  uint32_t pid, last_seen;
  struct svc_area area[CHS_DISPLAYS][CHS_AREAS];
  uint8_t  has_g;
  uint32_t g_rev;
  uint32_t g_arrived;   /* service clock when chs_guidance last arrived (also for the same state again) */
  struct chs_guidance g;
};

extern struct svc_session g_sess[SVC_MAX_SESSIONS];

int  sess_init(void);               /* allocates the picture pool */
void sess_shutdown(void);
struct svc_session *sess_by_id(uint32_t id);
struct svc_session *sess_lookup(uint32_t id, const struct chs_addr *from);
struct svc_session *sess_hello(const char *app, uint32_t pid, const struct chs_addr *from);
unsigned sess_count(void);
void sess_drop(struct svc_session *s);
/* leases, pid check (once a second) */
void sess_housekeeping(uint32_t now);
int  sess_claim(struct svc_session *s, const struct chs_m_where *w);
int  sess_release(struct svc_session *s, const struct chs_m_where *w);
int  sess_urgent(struct svc_session *s, const struct chs_m_where *w, uint32_t now);
int  sess_guidance(struct svc_session *s, const struct chs_guidance *g, uint32_t now);
/* DRAW. Takes the app's drawing out of its shared file into the staging buffer and checks its structure (counts,
 * first + n inside n_pt, tone and role values, texts terminated); m->remove takes the stored drawing down at once.
 * Returns CHS_OK (*out = the staged drawing, or NULL after a removal), 1 when the file already holds a newer frame, or a
 * CHS_E_* with *lim. The area's limits are the core's (core_draw_check); sess_draw_commit() stores the staged drawing once
 * they are met, so a refused drawing never replaces the one that is shown. */
int  sess_draw_take(struct svc_session *s, const struct chs_m_draw *m, struct chs_limit *lim, const struct chs_drawing **out);
void sess_draw_commit(struct svc_session *s, uint8_t d, uint8_t a);
int  sess_bitmap(struct svc_session *s, const struct chs_m_bitmap *m, struct chs_limit *lim);
/* Copies one video unit out of the shared file into the staging buffer.
 * Returns CHS_OK (*len filled, data at sess_stage()), 1 when the unit was
 * already replaced by a newer one, or a CHS_E_* code. */
int  sess_video_stage(struct svc_session *s, const struct chs_m_video *m, struct chs_limit *lim, uint32_t *len);
const uint8_t *sess_stage(void);
const uint8_t *sess_pic_data(const struct svc_area *ar);
/* now: guidance older than CHS_GUIDANCE_FRESH_MS and video older than CHS_VIDEO_FRESH_MS are not fresh */
uint8_t sess_fresh(const struct svc_session *s, uint8_t d, uint8_t a, uint32_t now);
/* Effective urgency after the 15 s limit; keeps the lift state. */
uint8_t sess_urgency(struct svc_session *s, uint8_t d, uint8_t a, uint32_t now, int urgent_off);
unsigned sess_build_claims(struct arb_claim *out, unsigned max, uint32_t now,
                           const struct arb_env *env, const uint32_t near_m[CHS_DISPLAYS]);
void sess_shm_dir(const char *dir);

/* ---- prefs ------------------------------------------------------------- */

struct prefs_flags { uint8_t keep, log; };

void prefs_init(void);
int  prefs_key_ok(const char *key);
int  prefs_get(const char *key, char *value, unsigned n);   /* 0 set, <0 not set */
int  prefs_set(const char *key, const char *value);         /* empty value removes; 0 or <0 */
void prefs_load(struct arb_env *env, const struct svc_session *sess, struct prefs_flags *f);

/* ---- state file -------------------------------------------------------- */

void state_init(const char *dir);
void state_write(const struct chs_caps *caps, uint32_t epoch);
void state_remove(void);

/* ---- log --------------------------------------------------------------- */

extern int svc_log_level;
void svc_log_open(const char *dir);
void svc_log_close(void);
void chs_log(int level, const char *fmt, ...);

/* ---- ipc --------------------------------------------------------------- */

extern uint32_t svc_epoch;
int  ipc_open(uint16_t port);
void ipc_close(void);
/* Waits up to timeout_ms, then handles every datagram that is waiting. */
void ipc_poll(int timeout_ms);
void ipc_send(const struct chs_addr *to, uint16_t type, uint32_t session, uint32_t seq, const void *pl, unsigned n);
void ipc_event(const struct svc_session *s, uint8_t type, uint8_t display, uint8_t area, uint8_t detail, const char *app);
void ipc_ack(const struct chs_addr *to, uint32_t session, uint32_t seq, int code, const struct chs_limit *lim);

/* ---- core services used by ipc ----------------------------------------- */

uint32_t svc_now(void);
/* Runs caps refresh, arbiter and drawing now. */
void core_pass(void);
/* Same, and returns the first error a back end gave to a draw call for this
 * session and these kinds (0 if none), with its limit. */
int  core_pass_sync(uint32_t session, uint8_t kinds, struct chs_limit *lim);
void core_prefs_changed(void);
const struct chs_caps *core_caps(void);
int  core_area_info(uint8_t d, uint8_t a, struct chs_area_info *out);
void core_probe_request(const struct chs_addr *to, uint32_t session, uint32_t seq, uint8_t d, uint8_t a);
/* One video unit for an area the session claimed (data in sess_stage()). */
int  core_video_unit(struct svc_session *s, const struct chs_m_video *m, uint32_t len, struct chs_limit *lim);
/* A drawing taken for d/a, judged against the area's limits: unit found, text roles, chs_fit_check. 0 or a CHS_E_* with *lim. */
int  core_draw_check(uint8_t d, uint8_t a, const struct chs_drawing *dr, struct chs_limit *lim);
/* Claim checks against what the car has: 0 or CHS_E_UNSUPPORTED/NOT_ALLOWED/OFF */
int  core_claim_check(const struct svc_session *s, uint8_t d, uint8_t a, uint8_t kinds);
void core_now_session_changed(void);
/* CHS_M_SEEN: each record to every back end that takes them (seen()), then their tick(). Never answered. */
void core_seen(const struct chs_m_seen *m);

#endif
