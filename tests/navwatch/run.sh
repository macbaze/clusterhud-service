#!/bin/sh
# src/svc/navwatch.c (BMW navigation guiding, asked over D-Bus on EntryNav2) against a stand-in libdbus
# (tests/navwatch/fake_dbus.c, a shared library): the factory flag file follows the answers.
set -e
cd "$(dirname "$0")/../.."
OUT=${TMPDIR:-/tmp}/chs-navwatch-tests.$$
mkdir -p "$OUT/shm"
trap 'rm -rf "$OUT"' EXIT
CC=${CC:-cc}
CF="-std=gnu99 -Wall -Wextra -Werror -DCHS_HOST -Iinclude -Isrc/proto -Isrc/backend -Isrc/svc"
$CC -std=gnu99 -Wall -Wextra -Werror -shared -fPIC -o "$OUT/libfakedbus.so" tests/navwatch/fake_dbus.c
$CC $CF -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -o "$OUT/test_navwatch" \
  tests/navwatch/test_navwatch.c src/svc/navwatch.c
perl -e 'alarm 30; exec @ARGV' "$OUT/test_navwatch" "$OUT/libfakedbus.so" "$OUT/shm"
