H=/newroot/opt/app/cisu/clusterhud
/bin/busybox mkdir -p $H/prefs $H/users
/bin/busybox cp /chs/libclusterhud-svc.so /chs/libclusterhud.so /chs/libchs-tool.so $H/
echo 2 > $H/prefs/log; echo 1.0.0 > $H/version; : > $H/users/chs-tool
/bin/busybox chmod -R a+rX /newroot/opt/app/cisu
/bin/busybox cp /chs/chs-proof.sh /newroot/usr/local/bin/chs-proof.sh
/bin/busybox cp /chs/chs-proof.service /chs/chs-proof-client.service /newroot/etc/systemd/system/
/bin/busybox ln -sf ../chs-proof.service /newroot/etc/systemd/system/multi-user.target.wants/chs-proof.service
echo "idemu-entryevo: clusterhud proof files in place"
exec /bin/busybox switch_root /newroot /lib/systemd/systemd
