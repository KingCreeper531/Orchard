#!/bin/zsh
# Builds arm64run and its tests inside Orchard's macOS (Command Line Tools, CMake and the Unicorn
# 2.1.4 source needed).
# UNICORN: the Unicorn source folder, built in its build/ subfolder. Its patches (patches/) are
# applied here, and Unicorn rebuilt, when one is missing.
set -e
cd "${0:A:h}"
UNICORN=${UNICORN:-$HOME/arm64/tools/unicorn-2.1.4}
CMAKE_BIN=(${HOME}/arm64/tools/cmake-*/CMake.app/Contents/bin(N))
path=($HOME/arm64/tools/bin $CMAKE_BIN $path)   # bin: the pkg-config stand-in Unicorn's build wants

rebuild=0
for p in $PWD/patches/unicorn-*.patch; do
    if ! (cd "$UNICORN" && patch -p1 -R -s -f --dry-run < "$p" >/dev/null 2>&1); then
        echo "applying ${p:t}"
        (cd "$UNICORN" && patch -p1 -s -N < "$p")
        rebuild=1
    fi
done
if [[ $rebuild == 1 || ! -e "$UNICORN/build/libunicorn.dylib" ]]; then
    [[ -d "$UNICORN/build" ]] || cmake -S "$UNICORN" -B "$UNICORN/build" -DCMAKE_BUILD_TYPE=Release -DUNICORN_ARCH=aarch64
    cmake --build "$UNICORN/build" -j8 | tail -1
fi

mkdir -p out
# Linked high up, so the program's own addresses (0x100000000 and up) stay free for it; reserve.s
# keeps macOS from putting arm64run's own memory there.
clang -O2 -g -Wall -I"$UNICORN/include" arm64run.c reserve.s -o out/arm64run \
    -L"$UNICORN/build" -lunicorn -Wl,-rpath,"$UNICORN/build" -Wl,-no_pie -Wl,-image_base,0x200000000000 \
    -Wl,-segaddr,__ARM64,0x100000000 -Wl,-segprot,__ARM64,rw,---
for t in tests/*.s; do
    clang -arch arm64 -nostdlib -static -e _main "$t" -o "out/${${t:t}%.s}"
done
for t in tests/*.c(N); do
    clang -arch arm64 -O1 "$t" -o "out/${${t:t}%.c}"
done
for t in tests/*.m(N); do
    clang -arch arm64 -O1 -fobjc-arc "$t" -framework AppKit -o "out/${${t:t}%.m}"
done
echo built
