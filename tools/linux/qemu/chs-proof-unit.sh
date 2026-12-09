#!/bin/sh
# QEMU proof of the optional clusterhud.service (docs/ENTRYNAV2.md): run_proof.sh with PROOF=unit
sleep 20
exec >/dev/ttyAMA0 2>&1
L=/dev/shm/clusterhud.log
mainpid() { systemctl show -p MainPID clusterhud.service | cut -d= -f2; }
echo "=== CHS PROOF begin (systemd unit)"
echo "--- 0. the order systemd computed: CARPLAY after clusterhud"
systemctl show -p After CARPLAY.service | tr ' ' '\n' | grep -E "clusterhud|^After" 
systemctl show -p Before clusterhud.service
echo "--- 1. the boot phase that starts CarPlay (as SystemManager and the boot manager do): navigation.path -> navigation.target"
systemctl start navigation.path   # SystemManager.service does this (ExecStartPost); it does not get that far in QEMU
mkdir -p /tmp/bootwart; : > /tmp/bootwart/bootwart_multimedia_start_navigation
i=0; while [ $i -lt 30 ] && [ "$(mainpid)" = "0" ]; do sleep 1; i=$((i+1)); done
P=$(mainpid); echo "clusterhud.service main pid $P after ${i} s"
if [ "$P" = "0" ]; then
  echo "not started: its jobs wait for focussed.target, which QEMU never reaches (no GPU for the HMI); CARPLAY waits for it too:"
  systemctl list-jobs | grep -E "clusterhud|CARPLAY|aufs_mount|focussed|navigation" | head -n 8
  echo "started without its ordering, to check the unit itself:"
  systemctl --ignore-dependencies start clusterhud.service
  i=0; while [ $i -lt 10 ] && [ "$(mainpid)" = "0" ]; do sleep 1; i=$((i+1)); done
  P=$(mainpid); echo "clusterhud.service main pid $P"
fi
systemctl status clusterhud.service | grep -E "Active|Main PID"
grep -E "^(Name|PPid|Uid)" /proc/$P/status
grep -i ":A78A" /proc/net/udp | head -n 1
echo "--- 2. a client as carplay: uses it, starts no second one"
systemctl start chs-proof-client.service
head -n 2 /dev/shm/chs-tool.stdout
echo "service pid now $(cat /dev/shm/clusterhud-pid), processes named cat: $(ps | grep -c '[c]at$')"
echo "--- 3. 70 s with no session (an app-started service ends after 60)"
sleep 70
if [ -d /proc/$P ]; then echo "pid $P still up (CHS_KEEP)"; else echo "pid $P ended"; fi
echo "--- 4. kill -9: systemd starts it again"
kill -9 $P; sleep 8
P3=$(mainpid); echo "main pid now $P3"; grep -E "^Uid" /proc/$P3/status
systemctl status clusterhud.service | grep -E "Active"
echo "--- 5. systemctl stop: SIGTERM, ends clean, not started again"
systemctl stop clusterhud.service; sleep 7
systemctl status clusterhud.service | grep -E "Active"
if [ -d /proc/$P3 ]; then echo "still running"; else echo "pid $P3 ended"; fi
grep -E "core: (up|down|SIGTERM)|nav:" $L | tail -n 8
echo "=== CHS PROOF end"
