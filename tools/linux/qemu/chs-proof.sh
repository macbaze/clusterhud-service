#!/bin/sh
# clusterhud on EntryNav2 in QEMU: docs/ENTRYNAV2.md "QEMU proof"
sleep 25
exec >/dev/ttyAMA0 2>&1
H=/opt/app/cisu/clusterhud
L=/dev/shm/clusterhud.log
echo "=== CHS PROOF begin"
uname -a; mount | grep -E " /dev/shm | / "; ls -la $H
echo "--- 1. test client as user carplay, no service yet: the client must start it"
systemctl start chs-proof-client.service
cat /dev/shm/chs-tool.stdout | head -n 4
P=$(cat /dev/shm/clusterhud-pid 2>/dev/null)
echo "--- 2. the service process: pid file '$P'"
grep -E "^(Name|PPid|Uid)" /proc/$P/status
echo "--- UDP sockets on 42890 (0xA78A)"; grep -i ":A78A" /proc/net/udp
echo "--- files"; ls -la /dev/shm | grep -E "clusterhud|chs-tool"; ls -la $H/state $H/prefs
echo "--- service log"; cat $L; echo "--- flag file"; cat /dev/shm/clusterhud-ric-factory 2>&1
echo "--- 3. SIGTERM (the installer's stop)"
kill -TERM $P; sleep 3
if [ -d /proc/$P ]; then echo "service still running"; else echo "service ended"; fi
echo "--- 4. the service as root (an HMI plugin's), terminal address given, received messages traced"
(CHS_MOST_HOSTS=101 CHS_VMOST_TRACE=40 CLUSTERHUD_HOME=$H LD_LIBRARY_PATH=/usr/local/lib LD_PRELOAD=$H/libclusterhud-svc.so /bin/cat </dev/null >/dev/null 2>&1 &)
sleep 6
P=$(cat /dev/shm/clusterhud-pid 2>/dev/null); grep -E "^Uid" /proc/$P/status
echo "--- 5. another local client sends on 82/00 (the unit's vmostctl), and injections as if from the cluster"
cd /tmp
for m in "0x101.0x82.0x00.0x210.0x6.0x00" "101.82.00.210.6.00" "0x101.0x82.0x00.0xC04.0xD.0x00" "0x100.0x82.0x00.0x204.0x6.0x00"; do
  echo "vmostctl --inject=$m"
  (LD_LIBRARY_PATH=/usr/local/lib /usr/local/bin/vmostctl --inject="$m" > /tmp/vctl.out 2>&1 &); sleep 2; tail -n 3 /tmp/vctl.out; pkill vmostctl
done
sleep 4
grep -E "vmost rx|nav:|most: (82|registry|vMOST|another|factory|BMW)" $L | tail -n 40
kill -TERM $P; sleep 3
echo "--- 6. carplay again, after root's service: rewrites root's files"
systemctl start chs-proof-client.service
head -n 2 /dev/shm/chs-tool.stdout
grep -E "cannot|core: up" $L | tail -n 5
ls -la /dev/shm | grep clusterhud; ls -la $H/state
P=$(cat /dev/shm/clusterhud-pid 2>/dev/null); grep -E "^Uid" /proc/$P/status; kill -TERM $P; sleep 2
echo "=== CHS PROOF end"
