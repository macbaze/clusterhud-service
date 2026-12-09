/* core.h - entry points of the service core, for main_host.c, main_preload.c and
 * tests. Everything else in src/svc is internal (svc.h). */
#ifndef CHS_CORE_H
#define CHS_CORE_H

#include <stdint.h>

/* Reads the environment (host: CHS_PORT, CHS_SHM_DIR, CLUSTERHUD_HOME), binds
 * the port, opens the back ends. Returns 0 when running, 1 when the port is
 * taken (another service runs: leave quietly), <0 on any other failure. */
int  chs_core_init(void);
/* One turn of the loop: waits up to timeout_ms for a datagram (0 = do not
 * wait), handles every datagram that is there, then the timers (tick, leases,
 * stale widgets, urgency), the arbiter and the drawing. */
void chs_core_step(int timeout_ms);
/* 1 when the service should exit: no session for 60 s and no switch `keep`. */
int  chs_core_done(void);
/* Clears what it drew, closes the back ends, removes the state file. Safe to
 * call twice; chs_core_init() may follow (tests). */
void chs_core_shutdown(void);
/* init + step(50) until done + shutdown. 0 also when another service already
 * runs. */
int  chs_core_run(void);
/* The core takes its time from this function only. NULL restores
 * chs_mono_ms(). Set before chs_core_init(). */
void chs_core_set_clock(uint32_t (*now_ms)(void));
/* The UDP port in use (valid after chs_core_init). */
uint16_t chs_core_port(void);

#endif
