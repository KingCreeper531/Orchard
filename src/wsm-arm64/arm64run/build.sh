#!/bin/zsh
# Builds arm64run and its tests inside Orchard's macOS (Command Line Tools and Unicorn needed).
# UNICORN: the Unicorn source folder, built in its build/ subfolder.
set -e
cd "${0:A:h}"
UNICORN=${UNICORN:-$HOME/arm64/tools/unicorn-2.1.4}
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
echo built
