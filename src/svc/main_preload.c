/* Both head units (NBT Evo, QNX; EntryNav2, Linux with glibc) run the service the way nbtevo-carplay-advanced runs its helpers
 * (reboot.c, probe.cpp):
 *   LD_PRELOAD=<home>/libclusterhud-svc.so /bin/cat
 * /bin/cat is only a host process. The preload's constructor runs the service and the process ends with it, so cat's main is
 * never reached. The client starts it that way (src/client/spawn.c). Compiled only without CHS_HOST. */
#include "../port/chs_port.h"
#include "core.h"

__attribute__((constructor)) static void chs_svc_start(void)
{
  _exit(chs_core_run());
}
