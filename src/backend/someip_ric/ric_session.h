/* ric_session.h - the guidance back end's B006 session, shared with the picture-in-picture back end
 * (src/backend/someip_pip, docs/PIP_MODELS.md).
 *
 * There is one TCP connection to the cluster's service 0xB006 and one guidance instance (the handle ric_create
 * returns). The picture-in-picture back end does not open its own: it puts its few requests (ric_setResource of the
 * video resource, ric_setGuidingData of the element that names it) into the guidance back end's queue, and asks
 * it to name that element in the maneuver description it sends. Everything here acts on the one static context of
 * chs_backend_ric; before that back end is opened every call is a harmless no-op (ready 0, request -1).
 */
#ifndef RIC_SESSION_H
#define RIC_SESSION_H

#include <stdint.h>
#include "backend.h"

/* 1 while the session is open (handle known) and BMW's navigation does not hold the cluster. */
int      ric_session_ready(void);
uint32_t ric_session_handle(void);
/* 1 while our guidance is on the cluster (description + guidance state "active" sent): the cluster shows the
 * picture-in-picture sink only inside its guidance view. */
int      ric_session_guiding(void);
/* Displays (bits 1 << CHS_DISPLAY_*) BMW's own navigation holds now (the guidance back end's factory source). */
uint8_t  ric_session_factory(void);
/* The family profile the guidance back end works with (pref, measured or generic). NULL before it is opened. */
const struct chs_profile *ric_session_profile(void);
/* Queues one B006 request (payload without the SOME/IP header) behind the guidance messages already queued.
 * 0 queued, -1 no session / no room / factory. The answer is matched and counted like the guidance back end's own. */
int      ric_session_request(uint16_t method, const uint8_t *payload, unsigned n);
/* Free bytes in the send queue (a caller can ask before building a long message). */
unsigned ric_session_room(void);
/* The guiding element the maneuver description names (0: none). A change sends the maneuver part again. */
void     ric_session_element(uint32_t id);
/* Called each time a session opens (after ric_initialize was answered, before the guidance goes out), so that
 * resources and elements the description names can be set up again first. One hook; NULL removes it. */
void     ric_session_hook(void (*on_open)(void *user), void *user);
/* Where the cluster's display sink points (the selection of B009 event 8001: 0 HUD, 1 cluster; 0xFF unknown). Used
 * for navi_here on either-or families. Set by the picture-in-picture back end. */
void     ric_session_sink(uint8_t selection);
/* The size the cluster's display sink asked for on display d (B009 event 8001). Each family with a sink has its own
 * sizes (g30-high: cluster 620x313, HUD 277x160; supra-mid: cluster 460x237), so a size that exactly one profile has
 * names the family (MEASURED) when no `family` pref decided it. Set by the picture-in-picture back end. */
void     ric_session_sink_size(uint8_t display, uint16_t w, uint16_t h);

#endif
