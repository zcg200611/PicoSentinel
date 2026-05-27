#!/bin/sh

set -eu

TOOLCHAIN_FILE="${1:-toolchains/rv1106.cmake}"

if [ -z "${RV1106_TOOLCHAIN_ROOT:-}" ]; then
    for candidate in \
        "$HOME/luckfox-pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf" \
        "/home/e1525/luckfox-pico/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf"
    do
        if [ -x "$candidate/bin/arm-rockchip830-linux-uclibcgnueabihf-g++" ]; then
            export RV1106_TOOLCHAIN_ROOT="$candidate"
            break
        fi
    done
fi

if [ -z "${RV1106_TOOLCHAIN_ROOT:-}" ]; then
    echo "RV1106_TOOLCHAIN_ROOT is not set and no Luckfox toolchain was found under ~/luckfox-pico" >&2
    exit 1
fi

echo "RV1106_TOOLCHAIN_ROOT=$RV1106_TOOLCHAIN_ROOT"
cmake -S app -B app/build-rv1106 -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN_FILE"
cmake --build app/build-rv1106
