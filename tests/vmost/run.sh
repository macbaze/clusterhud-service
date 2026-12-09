#!/bin/sh
# The EntryNav2 vMOST link (src/backend/most_hudterm/link_vmost.c) on the host, against a stand-in libvmostclient
# (tests/vmost/fake_vmostclient.c, built as a shared library from vmost.h). Three runs: a vmostd socket that is there, the
# terminal's address given by CHS_MOST_HOSTS, no socket at all.
set -e
cd "$(dirname "$0")/../.."
OUT=${TMPDIR:-/tmp}/chs-vmost-tests.$$
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT
CC=${CC:-cc}
CF="-std=gnu99 -Wall -Wextra -Werror -DCHS_HOST -Iinclude -Isrc/proto -Isrc/backend -Isrc/svc"
$CC $CF -shared -fPIC -o "$OUT/libfakevmost.so" tests/vmost/fake_vmostclient.c
$CC $CF -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -o "$OUT/test_vmost" \
  tests/vmost/test_vmost.c src/backend/most_hudterm/link_vmost.c
: > "$OUT/sock"
perl -e 'alarm 30; exec @ARGV' "$OUT/test_vmost" "$OUT/libfakevmost.so" "$OUT/sock"
perl -e 'alarm 30; exec @ARGV' "$OUT/test_vmost" "$OUT/libfakevmost.so" "$OUT/sock" hosts
perl -e 'alarm 30; exec @ARGV' "$OUT/test_vmost" "$OUT/libfakevmost.so" "$OUT/missing" nosock
