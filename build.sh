#!/usr/bin/env bash
# ARMDECK-Bootloader 顶层通用构建入口
# 子目录脚本：LK/build.sh、abl/build_and_sign.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CMD="${1:-all}"

build_lk() {
    (cd "$ROOT/LK" && ./build.sh out/lk_build.img)
}

build_abl() {
    local socs
    if [ "$#" -gt 0 ]; then
        socs=("$@")
    else
        socs=(sm8750 sm8650 sm8550)
    fi
    for s in "${socs[@]}"; do
        echo "==> ABL $s"
        (cd "$ROOT/abl" && ./build_and_sign.sh "$s")
    done
}

menu_test() {
    mkdir -p "$ROOT/out"
    clang -std=c99 -Wall -Wextra -Werror \
        -I"$ROOT/menu/include" -I"$ROOT/menu/src" \
        -o "$ROOT/out/ui_test" \
        "$ROOT/menu/src/ui_core.c" "$ROOT/menu/tools/test_ui_core.c"
    "$ROOT/out/ui_test"
}

case "$CMD" in
    lk|LK)   build_lk ;;
    abl|ABL) shift; build_abl "$@" ;;
    menu|test) menu_test ;;
    all|both|"")
        build_lk
        build_abl
        ;;
    *)
        echo "用法: $0 [lk|abl [soc...]|menu|all]" >&2
        exit 1
        ;;
esac
