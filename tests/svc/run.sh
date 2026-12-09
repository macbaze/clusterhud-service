#!/bin/sh
# Builds and runs the service core tests (host only). Run from anywhere:
#   sh tests/svc/run.sh
set -e
cd "$(dirname "$0")/../.."
OUT=${TMPDIR:-/tmp}/chs-svc-tests.$$
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT
CC=${CC:-cc}
INC="-Iinclude -Isrc/proto -Isrc/backend -Isrc/svc"
FLAGS="-std=c99 -Wall -Wextra -Werror -DCHS_HOST $INC"

# the core, without the arbiter (the tests bring their own so they do not move when package C replaces it) and without mains
CORE=""
for f in src/svc/*.c; do
  case "$f" in
    */main_preload.c|*/main_host.c|*/arbiter.c) ;;
    *) CORE="$CORE $f" ;;
  esac
done

# PROTOCOL.md "Shared files" / "State file": QNX /dev/shmem takes no seek to a non-zero offset and no rename(). Nothing in the
# client or the service may use either on those files (prefs.c keeps its rename: that directory is on the real file system).
if grep -nE 'lseek\([^,]*, *[^0 ]' src/client/*.c src/svc/*.c; then
  echo "svc tests: FAIL, a seek to a non-zero offset (above)"; exit 1
fi
if grep -nE '\brename\(' src/client/*.c src/svc/state.c src/svc/sessions.c src/svc/log.c; then
  echo "svc tests: FAIL, rename() on a file under the shm directory (above)"; exit 1
fi

$CC $FLAGS -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
   -o "$OUT/test_core" tests/svc/test_core.c tests/svc/harness.c $CORE src/render/scale.c src/render/fit.c
$CC $FLAGS -o "$OUT/test_util" tests/svc/test_util.c
$CC $FLAGS -o "$OUT/test_arb" tests/svc/test_arb.c src/svc/arbiter.c
# the programs the other packages link must at least compile
$CC $FLAGS -c -o "$OUT/main_host.o" src/svc/main_host.c

"$OUT/test_util"
"$OUT/test_arb"
"$OUT/test_core"
echo "svc tests: all passed"
