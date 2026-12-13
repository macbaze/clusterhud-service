# Sourced by build.sh: one pinned upstream LLVM (version in toolchain.txt) for clang, ld.lld, llvm-objdump / -nm / -objcopy / -strip.
#   LLVM=/path/to/prefix   the prefix whose bin/ has clang (default: Homebrew's llvm, /usr/lib/llvm-<major>, /usr/local, PATH)
#   LLD=/path/to/ld.lld    only if lld is not in $LLVM/bin (Homebrew ships it as the separate formula "lld")
#   LLVM_ANY=1             skip the version check (outputs may then differ from plugin/)
LLVM_PIN=$(tr -d ' \n' < toolchain.txt)
if [ -z "$LLVM" ]; then
  for c in /opt/homebrew/opt/llvm /usr/local/opt/llvm /usr/lib/llvm-${LLVM_PIN%%.*} /usr/lib/llvm${LLVM_PIN%%.*} /opt/llvm; do
    [ -x "$c/bin/clang" ] && { LLVM=$c; break; }
  done
fi
[ -z "$LLVM" ] && command -v clang >/dev/null 2>&1 && LLVM=$(dirname "$(dirname "$(command -v clang)")")
[ -x "$LLVM/bin/clang" ] || { echo "build.sh: no LLVM $LLVM_PIN (set LLVM=<prefix>; macOS: brew install llvm lld; Linux: a release from github.com/llvm/llvm-project)" >&2; exit 1; }
CC=$LLVM/bin/clang
if [ -z "$LLD" ]; then
  for c in $LLVM/bin/ld.lld /opt/homebrew/opt/lld/bin/ld.lld /usr/local/opt/lld/bin/ld.lld; do [ -x "$c" ] && { LLD=$c; break; }; done
fi
[ -x "$LLD" ] || { echo "build.sh: no ld.lld in $LLVM/bin (set LLD=; macOS: brew install lld)" >&2; exit 1; }
OBJDUMP=$LLVM/bin/llvm-objdump; NM=$LLVM/bin/llvm-nm; OBJCOPY=$LLVM/bin/llvm-objcopy; STRIP=$LLVM/bin/llvm-strip; READELF=$LLVM/bin/llvm-readelf
for t in $OBJDUMP $NM $OBJCOPY; do [ -x "$t" ] || { echo "build.sh: $t missing (LLVM=$LLVM is incomplete)" >&2; exit 1; }; done
if [ -z "$LLVM_ANY" ]; then
  v1=$("$CC" --version | sed -n 's/.*clang version \([0-9][0-9.]*\).*/\1/p;1q')
  v2=$("$LLD" --version | sed -n 's/.*LLD \([0-9][0-9.]*\).*/\1/p;1q')
  [ "$v1" = "$LLVM_PIN" ] && [ "$v2" = "$LLVM_PIN" ] \
    || { echo "build.sh: wants LLVM $LLVM_PIN (toolchain.txt), found clang ${v1:-?} at $CC and ld.lld ${v2:-?} at $LLD (LLVM_ANY=1 skips this check)" >&2; exit 1; }
fi
export CC LLD OBJDUMP NM OBJCOPY STRIP READELF
