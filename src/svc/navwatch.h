/* navwatch.h - "is BMW's own navigation guiding?" read by the service itself, where the head unit can be asked (EntryNav2:
 * EB navigation's CommonAPI interface on the session D-Bus). The answer goes into the flag file both back ends read as a factory
 * sign, $CHS_SHM_DIR/clusterhud-ric-factory ("route" / "0", ric_factory.h): someip-ric took it already, most-hudterm takes it as
 * its fourth sign (factory.c). Where nobody can be asked (NBT Evo: another process, e.g. an HMI plugin, may write the file), the
 * watcher does nothing. */
#ifndef CHS_NAVWATCH_H
#define CHS_NAVWATCH_H

#include <stdint.h>

void navwatch_start(const char *shm_dir); /* once, after the prefs: switch navwatch_off leaves it off */
void navwatch_step(uint32_t now_ms);      /* every tick; never blocks */
void navwatch_stop(void);                 /* the flag file goes back to "0" if this watcher had set it */
int navwatch_state(void);                 /* 1 guiding, 0 not, -1 not known (no bus, no navigation, no answer) */

#endif
