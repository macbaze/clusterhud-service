/* ric.h - the "someip-ric" back end (chs_backend_ric): guidance into the
 * G-series / Rolls-Royce / Supra cluster over SOME/IP service 0xB006.
 *
 * Environment:
 *   CHS_RIC_ADDR   "a.b.c.d:port[,port...]" instead of 160.48.199.96 and the port candidates (an emulator's gateway, a test server)
 *   CHS_SHM_DIR    where the factory flag file and the marker live (default /dev/shmem)
 * Switch (prefs): family - a SOME/IP family name skips detection; a MOST family means this car has no B006.
 *                 ric_ports - "<port> [<port>...]": the guidance port candidates (default 30502 32502, see RIC_PORTS).
 *
 * The functions below are for tests and tools; the service only uses chs_backend_ric.
 */
#ifndef RIC_H
#define RIC_H

#include "backend.h"
#include "ric_model.h"
#include "ric_factory.h"

extern const struct chs_backend chs_backend_ric;

#define RIC_DEFAULT_IP   0xA030C760u /* 160.48.199.96: the cluster's tagged address (SOMEIP.md section 2) */
#define RIC_DEFAULT_PORT 30502u
/* The guidance port is the cluster's choice, announced in its SOME/IP-SD offers, not a constant: G20 30502, an F44 32502 (car
 * captures in Jiraiya43/EntryNav2-Android-Auto kombi_offer.hpp). Until the back end reads the offers, it tries these in turn: a
 * connection that never stands moves to the next one; the first port a connection stood on is kept for the run. */
#define RIC_ALT_PORT     32502u
#define RIC_PORTS_MAX    4u

/* Before open(): the codec (NULL = the documented one) and the factory source (NULL = the flag file). */
void ric_codec_use(const struct ric_codec *c);
void ric_factory_use(const struct ric_factory_src *s);

enum { RS_IDLE = 0, RS_CONNECTING, RS_CONNECTED, RS_CREATE, RS_INIT, RS_OPEN };

struct ric_stats {
  uint8_t  state;          /* RS_* */
  uint8_t  have_handle;
  uint8_t  factory;        /* displays held by BMW, bits */
  uint8_t  shown;          /* our guidance is on the cluster */
  uint32_t handle;
  uint32_t connects, drops, sent, answers, doubles, errors, cookies;
  uint32_t backoff_ms;
  uint32_t model_list_len; /* bytes after the handle in the ric_create answer */
  uint8_t  model_list[16]; /* their first bytes */
};
void ric_get_stats(struct ric_stats *s);

#define RIC_MARKER_NAME "clusterhud-ric-marker"

#endif
