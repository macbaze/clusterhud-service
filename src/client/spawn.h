/* spawn.h - starting the service. */
#ifndef CHS_CLIENT_SPAWN_H
#define CHS_CLIENT_SPAWN_H
/* Starts the service once, detached, and returns at once: 0 if a process was
 * started, -1 if none could or should be (host without CHS_SVC_BIN). Never
 * waits for it. */
int chs_spawn_service(void);
/* Collects the spawned service if it has exited (waitpid WNOHANG), so it does not stay a zombie while the app runs. Never
 * blocks. Called from chs_poll. */
void chs_spawn_reap(void);
#endif
