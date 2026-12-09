#!/bin/bash
# The QEMU proof of docs/ENTRYNAV2.md: the unit's own root file system (3bb8 002_079_004) booted on QEMU virt with a Debian armmp
# kernel, as the Entry Evo session of 2026-11-30 set it up (files outside any repository, see docs/ENTRYNAV2.md "QEMU proof").
# The root image is never written (snapshot=on): a second initrd archive copies out/linux/*.so and the proof units into the root
# before switch_root. Run ./build_entrynav2.sh first. PROOF=unit: the optional clusterhud.service instead (chs-proof-unit.sh). Output: $WORK/boot.log, $WORK/fado.log.
#   EMU=<dir with vmlinuz, initrd.cpio.gz, root.img, src/fado.py>  WORK=<scratch dir>  tools/linux/qemu/run_proof.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
EMU=${EMU:-$HOME/.hmiemu-old/c05-work/entryevo/emu}
WORK=${WORK:?set WORK to a scratch directory}
mkdir -p "$WORK"
python3 -I - "$HERE" "$REPO/plugin/entrynav2" "$EMU" "$WORK" <<'EOF'
import gzip, os, sys
here, libs, emu, work = sys.argv[1:5]
files = [(f, open(os.path.join(libs, f), 'rb').read()) for f in ('libclusterhud-svc.so', 'libclusterhud.so', 'libchs-tool.so')]
proof = os.environ.get('PROOF', '')
files += [('chs-proof.sh', open(os.path.join(here, 'chs-proof-%s.sh' % proof if proof else 'chs-proof.sh'), 'rb').read())]
files += [(f, open(os.path.join(here, f), 'rb').read()) for f in ('chs-proof.service', 'chs-proof-client.service')]
if proof == 'unit':
    files += [('clusterhud.service', open(os.path.join(libs, 'clusterhud.service'), 'rb').read())]
init = open(os.path.join(emu, 'init'), 'rb').read().rstrip(b'\n').rsplit(b'\n', 1)[0] + b'\n' + open(os.path.join(here, 'init-tail.sh'), 'rb').read()
out, ino = bytearray(), [90000]
def ent(name, mode, data=b''):
    ino[0] += 1
    n = name.encode() + b'\0'
    out.extend(b'070701' + b''.join(b'%08X' % v for v in (ino[0], mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(n), 0)) + n)
    out.extend(b'\0' * ((4 - (110 + len(n)) % 4) % 4)); out.extend(data); out.extend(b'\0' * ((4 - len(data) % 4) % 4))
ent('chs', 0o40755)
for f, d in files: ent('chs/' + f, 0o100755, d)
ent('init', 0o100755, init); ent('TRAILER!!!', 0)
base = open(os.path.join(emu, 'initrd.cpio.gz'), 'rb').read()
base += b'\0' * ((4 - len(base) % 4) % 4)   # the kernel takes a second archive only at a 4-byte boundary
open(os.path.join(work, 'initrd-chs.img'), 'wb').write(base + gzip.compress(bytes(out)))
EOF
rm -f "$WORK/boot.log" "$WORK/fado.log"
python3 -I "$EMU/src/fado.py" "$WORK/fado.log" & FADO=$!
cd "$WORK"
# qemu ignores SIGALRM: a parent stops it at the proof's last line or after 200 s
perl -e '$p=fork; if(!$p){exec @ARGV} $t=0; while(waitpid($p,1)==0){ select(undef,undef,undef,1); $t++;
  $l=`cat boot.log 2>/dev/null`; if($t>280 || $l=~/CHS PROOF end/){ sleep 1; kill "TERM",$p; waitpid($p,0); last } }' \
  qemu-system-arm -M virt -cpu cortex-a15 -smp 2 -m 1024 -kernel "$EMU/vmlinuz" -initrd initrd-chs.img -append "console=ttyAMA0 rw" \
  -drive if=none,file="$EMU/root.img",format=raw,snapshot=on,id=d -device virtio-blk-device,drive=d \
  -netdev user,id=n -device virtio-net-device,netdev=n -display none -serial file:boot.log -monitor none
kill $FADO 2>/dev/null || true
tr -d '\000\r' < boot.log | sed -n '/CHS PROOF begin/,/CHS PROOF end/p'
