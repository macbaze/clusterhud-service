#!/bin/sh
# clusterhud on EntryNav2 in QEMU: docs/ENTRYNAV2.md "QEMU proof"
sleep 25
exec >/dev/ttyAMA0 2>&1
H=/opt/app/cisu/clusterhud
echo "=== CHS PROOF begin"
uname -a; mount | grep -E " /dev/shm | / "; ls -l $H
echo "--- 1. test client as user carplay, no service yet: the client must start it"
systemctl start chs-proof-client.service
cat /dev/shm/chs-tool.stdout
P=$(cat /dev/shm/clusterhud-pid 2>/dev/null)
echo "--- 2. the service process: pid file '$P'"
grep -E "^(Name|PPid|Uid|Gid)" /proc/$P/status
grep -m2 libclusterhud /proc/$P/maps
echo "--- UDP sockets on 42890 (0xA78A)"; grep -i ":A78A" /proc/net/udp
echo "--- state file"; head -n 30 /dev/shm/clusterhud-state
echo "--- service log"; tail -40 /dev/shm/clusterhud.log
echo "--- 3. client again, service already up"
systemctl start chs-proof-client.service
tail -4 /dev/shm/chs-tool.stdout
echo "--- 4. SIGTERM to the service (the installer's stop)"
kill -TERM $P; sleep 3
if [ -d /proc/$P ]; then echo "service still running"; else echo "service ended"; fi
ls -l /dev/shm/clusterhud-pid 2>&1
tail -5 /dev/shm/clusterhud.log
echo "--- 5. MOST over vMOST: service started by hand with the terminal's address given (CHS_MOST_HOSTS=101), as root"
grep -i "most:" /dev/shm/clusterhud.log | head -n 20
(CHS_MOST_HOSTS=101 CLUSTERHUD_HOME=$H LD_LIBRARY_PATH=/usr/local/lib LD_PRELOAD=$H/libclusterhud-svc.so /bin/cat </dev/null >/dev/null 2>&1 &)
sleep 12
grep -i -E "most|core: up" /dev/shm/clusterhud.log | tail -25
P=$(cat /dev/shm/clusterhud-pid 2>/dev/null); grep vmost_sockstream /proc/net/unix | head -3; ls -l /proc/$P/fd 2>/dev/null | grep -c socket
kill -TERM $P; sleep 2
echo "=== CHS PROOF end"
