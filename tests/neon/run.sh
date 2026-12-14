#!/bin/bash
# Builds neontest.cpp for the Kobo (static, with the flags of the app) and for this machine, and runs both, the
# Kobo build under qemu-arm-static. See tests/README.md.
#   tests/neon/run.sh [arm] [host]   both by default
# BUILD_DIR (default build/tests of the repository, the binaries go to its neon/), KOBO_TOOLCHAIN (default
# ~/Projekte/kobo/x-tools/arm-kobo-linux-gnueabihf), QEMU_ARM (default qemu-arm-static), CXX (default g++) and
# NEON_SEED (of the random data, default 1) can be set in the environment.
# The last line starts with "ok" if it passed (exit status 0; without the toolchain or qemu the Kobo build isn't
# run, and that line says so). Exit status 1 if it failed (a difference or a crash), 2 if it didn't build.
set -u

TESTS=$(cd "$(dirname "$0")/.." && pwd)
REPO=$(dirname "$TESTS")
OUT=${BUILD_DIR:-$REPO/build/tests}/neon
TOOLCHAIN=${KOBO_TOOLCHAIN:-$HOME/Projekte/kobo/x-tools/arm-kobo-linux-gnueabihf}
QEMU=${QEMU_ARM:-qemu-arm-static}
SEED=${NEON_SEED:-1}

FILES=("$TESTS/neon/neontest.cpp" "$REPO/src/imagerotate.cpp" "$REPO/thirdparty/simdimageresize.cpp")
FLAGS=(-std=gnu++2b -Wall -Wextra -I"$REPO/src" -I"$REPO")
# those of the app's Kobo build
KOBO_FLAGS=(-O3 -march=armv7-a -mtune=cortex-a8 -mfpu=neon -mthumb -mfloat-abi=hard)

targets=("$@")
[ ${#targets[@]} -eq 0 ] && targets=(arm host)
mkdir -p "$OUT" || exit 2

status=0
ran=()
for target in "${targets[@]}"; do
    case $target in
        arm)
            cxx=$TOOLCHAIN/bin/arm-kobo-linux-gnueabihf-g++
            if [ ! -x "$cxx" ]; then
                ran+=("arm NOT run: no toolchain at $TOOLCHAIN")
                continue
            fi
            "$cxx" --sysroot="$TOOLCHAIN/arm-kobo-linux-gnueabihf/sysroot" "${KOBO_FLAGS[@]}" -static "${FLAGS[@]}" \
                "${FILES[@]}" -o "$OUT/neontest-arm" || exit 2
            if ! command -v "$QEMU" > /dev/null; then
                ran+=("arm built, NOT run: no $QEMU")
                continue
            fi
            echo "arm, under $QEMU:"
            "$QEMU" "$OUT/neontest-arm" "$SEED" || status=1
            ran+=("arm under $QEMU")
            ;;
        host)
            "${CXX:-g++}" -O2 "${FLAGS[@]}" "${FILES[@]}" -o "$OUT/neontest-host" || exit 2
            echo "host:"
            "$OUT/neontest-host" "$SEED" || status=1
            ran+=(host)
            ;;
        *)
            echo "usage: tests/neon/run.sh [arm] [host]"
            exit 2
            ;;
    esac
done

summary=
for r in "${ran[@]}"; do
    summary+="${summary:+; }$r"
done
if [ $status = 0 ]; then
    echo "ok ($summary)"
else
    echo "FAILED ($summary), see above"
fi
exit $status
