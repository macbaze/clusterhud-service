H=/newroot/opt/app/cisu/clusterhud
# /opt/app/cisu is its own rw partition on the car (mmcblk0p6); here a tmpfs stands in, as / is read-only once systemd runs
/bin/busybox mkdir -p /newroot/opt/app/cisu && /bin/busybox mount -t tmpfs -o mode=0775 cisu /newroot/opt/app/cisu
# what an app's installer does on EntryNav2 (docs/ENTRYNAV2.md "Install"): home root-owned, its writable folders shared
/bin/busybox mkdir -p $H/prefs $H/users $H/state
/bin/busybox cp /chs/libclusterhud-svc.so /chs/libclusterhud.so /chs/libchs-tool.so $H/
echo 2 > $H/prefs/log; echo 1.0.0 > $H/version; : > $H/users/chs-tool
/bin/busybox chmod -R a+rX /newroot/opt/app/cisu
/bin/busybox chmod 0777 $H/prefs $H/users $H/state
/bin/busybox cp /chs/chs-proof.sh /newroot/usr/local/bin/chs-proof.sh
/bin/busybox cp /chs/chs-proof.service /chs/chs-proof-client.service /newroot/etc/systemd/system/
# PROOF=unit: the optional supervised start, installed as an installer would (unit file + link into unfocussed.target.wants)
if [ -f /chs/clusterhud.service ]; then
  /bin/busybox cp /chs/clusterhud.service /newroot/etc/systemd/system/
  /bin/busybox ln -sf ../clusterhud.service /newroot/etc/systemd/system/unfocussed.target.wants/clusterhud.service
  /bin/busybox ln -sf ../clusterhud.service /newroot/etc/systemd/system/navigation.target.wants/clusterhud.service
fi
/bin/busybox ln -sf ../chs-proof.service /newroot/etc/systemd/system/multi-user.target.wants/chs-proof.service
echo "idemu-entryevo: clusterhud proof files in place"
exec /bin/busybox switch_root /newroot /lib/systemd/systemd
