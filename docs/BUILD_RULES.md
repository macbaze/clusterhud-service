# Build rules

Two builds of the same sources.

## Host build (computer)

- `make` builds `out/host/clusterhud-svc`, `out/host/libclusterhud.a`, `out/host/libclusterhud.so` (the client for apps that `dlopen` it), the tools and the tests with the system C compiler. `make test` runs every test.
- C99 for the client and the core; the back ends moved from nbtevo-carplay-advanced may stay C++ (no runtime features, see below).
- Environment on a computer: `CHS_PORT` (UDP port), `CHS_SHM_DIR` (instead of `/dev/shmem`), `CLUSTERHUD_HOME` (prefs), `CHS_NULL_FAMILY`, `CHS_NULL_FACTORY` (null back end).
- Tests never use the default port or `/dev/shmem`; each test takes a free port and a temporary directory.
- Warnings are errors: `-Wall -Wextra -Werror`.

## Target build (head unit)

QNX 6.5, ARMv7, two nodes. No vendor SDK is needed; the build is the one nbtevo-carplay-advanced uses (`build.sh` there, AGENTS.md lines 75–102):

```
clang -target armv7-none-eabi -march=armv7-a -mfloat-abi=soft -ffreestanding -fPIC -Os
      -mno-unaligned-access -fno-exceptions -fno-rtti -nostdlib -nostdinc++
ld.lld -shared --allow-shlib-undefined   (against soname stand-ins for libc.so.3)
```

The tools are one pinned upstream LLVM (`toolchain.txt`, sourced by `build.sh` through `toolchain.sh`; `LLVM=<prefix>`; another version stops the build). Never Apple's clang or a rustup lld.

Everything that goes to the unit follows these rules:

1. **No C++ runtime, no STL, no `new`/`delete`, no exceptions, no RTTI, no static constructors** except zero-initialised plain data.
2. **No floating point.** Fixed point and tables only.
3. **No division or modulo by a variable.** QNX `libc.so.3` has no `__aeabi_uidivmod` / `__aeabi_idiv`. Use shifts, constants, or the `chs_udiv()` helper (shift-subtract) in `src/svc/util.h`.
4. `__aeabi_memcpy*` / `__aeabi_memclr*` are missing too: each shared object defines hidden copies (see `rghud.cpp:30-49` in nbtevo-carplay-advanced).
5. After a build, `objdump -T <so> | grep UND | grep aeabi` must print nothing.
6. Socket functions are in `libsocket.so.3`: look them up with `dlsym` at start (`src/svc/net.h` wraps this; on the host it calls the system directly).
7. The client library allocates once in `chs_open` and never again; the service allocates only at start.
8. No function in the client library blocks: sockets are non-blocking, files are small and local.
9. Unaligned access is not allowed: build structs field by field or `memcpy`.

10. **No system headers on the target.** The freestanding compiler has none and no SDK is used. Target code includes only `src/port/chs_port.h`, which declares the few libc functions, types and QNX constants needed (each constant with a note of where it was checked), and `<stdint.h>` / `<stddef.h>` / `<stdarg.h>` from the compiler. `src/port/chs_aeabi.c` holds the hidden `__aeabi_mem*` copies, linked once into each shared object.

The host build defines `CHS_HOST`. Code under `#ifdef CHS_HOST` may use the normal C library freely (tests, tools).

## Target build (EntryNav2 / Entry Evo)

Linux 3.12, Ubuntu EGLIBC 2.15, ARMv7 **hard-float** (docs/ENTRYNAV2.md). The same `build.sh`, told the head unit: `./build.sh entrynav2`
(or `TARGET=entrynav2 ./build.sh`); `./build.sh all` builds both. What differs is the script's table for the head unit (flags, link,
imports, back ends, files left out), and the pinned LLVM of `toolchain.txt` is the same for both:

```
clang -target armv7-unknown-linux-gnueabihf -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard -ffreestanding -fPIC -Os
      -mno-unaligned-access -fno-exceptions -fno-rtti -nostdlib -DCHS_LINUX
ld.lld -shared   against the unit's libc.so.6 libdl.so.2 librt.so.1 (-z defs), or stand-ins + a verified import list
```

The rules above hold unchanged (no system headers, no floating point, no division by a variable); `chs_port.h` has a
`CHS_LINUX` section with the glibc numbers. Differences that matter: `dlopen` is in `libdl.so.2` and `clock_gettime` in
`librt.so.1` (glibc 2.15), the sockets are in `libc.so.6`, errno is `__errno_location()`, files the service or the client create are
0666 / 0777 (`CHS_FILE_MODE`, `CHS_DIR_MODE`, `chs_shared()`), because the service may run as root or as `carplay`. Output:
`plugin/entrynav2/`. QEMU check on the unit's own image: `tools/linux/qemu/run_proof.sh`.

One tree for both head units: nothing of EntryNav2 needs a branch of its own. The low level differs (`CHS_LINUX` sections, the link files of
`most_hudterm`, the start in `spawn.c`) and is kept in the package that needs it; everything above the back ends is written once and
compiled for both. A change in shared code is built for both head units by `./build.sh all`.

## Layout and ownership

Each package writes only inside its own directories (`SOURCES.md` lists them). The `Makefile` compiles by directory wildcards, so adding a file needs no edit outside the package.

```
include/clusterhud.h        contract
src/proto/chs_wire.h        contract
src/backend/backend.h       contract
src/svc/arbiter.h           contract
src/client/                 package A
src/svc/                    packages B (core) and C (arbiter.c)
src/backend/most_hudterm/   package D
src/render/                 package E (fitting, text coding, compression: service side)
src/draw/                   package E (drawing helper: app side, public headers only)
src/backend/someip_ric/     package F
src/backend/someip_pip/     package G
src/profile/ src/maneuver/  package H
src/port/                   package P
src/render/render.h         contract
Makefile build.sh src/backend/null/ tools/ tests/   package I
```

## Style

- Comments say what the code cannot: why a number is what it is, which car or firmware taught it.
- Every number taken from `FAMILIES.md` lives in a profile, not in back-end code.
- Log lines start with the part name (`ipc:`, `arb:`, `most:`).
