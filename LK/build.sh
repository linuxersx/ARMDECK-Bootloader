#!/bin/bash
# LK 构建：先补字库（源码里新增中文会自动收进子集），再编译、签名。
# 用法：./build.sh [输出名]   （默认 out/lk_build.img）
#
# Linux 实机：自动安装本机编译依赖后直接编译（不需要容器）。
# macOS：沿用 Docker 持久容器 lkb-arch（archlinux/amd64）。
set -e
cd "$(dirname "$0")"
ROOT="$PWD"
VERSION="$(cat "$ROOT/../VERSION" 2>/dev/null || true)"
[ -n "$VERSION" ] || { echo "缺少统一版本文件: $ROOT/../VERSION" >&2; exit 1; }
OUT=${1:-out/lk_v${VERSION}.img}

case "$(uname -s)" in
Linux)
    . "$ROOT/../linux-deps.sh"
    armdeck_linux_ensure_deps lk

    if [ "$(uname -m)" != "x86_64" ]; then
        echo "!! LK 内置交叉工具链为 x86_64 Linux 二进制，当前平台: $(uname -m)" >&2
        echo "   请在 x86_64 Linux 实机上构建，或使用 macOS Docker 构建流程" >&2
        exit 1
    fi

    echo ">> 生成字库"
    python3 tools/ayaneo/gen_menu_font.py

    echo ">> 编译（Linux 本机）"
    JOBS="$(nproc 2>/dev/null || echo 4)"
    make k85v1_64 ARMDECK_VERSION="$VERSION" -j"$JOBS"

    echo ">> 签名"
    mkdir -p out
    python3 tools/ayaneo/sign_lk.py build-k85v1_64/lk.img "$OUT"
    echo ">> 完成: $OUT"
    ;;
Darwin)
    CTR=${LK_BUILDER:-lkb-arch}

    ensure_ctr() {
        if ! docker inspect "$CTR" >/dev/null 2>&1; then
            echo ">> 创建持久化 LK 构建容器 $CTR (archlinux/amd64)"
            docker run -d --name "$CTR" --platform linux/amd64 \
                -v "$PWD:/lk" -w /lk archlinux:latest sleep infinity >/dev/null
            docker exec "$CTR" bash -lc '
                set -e
                cat > /etc/pacman.d/mirrorlist <<'"'"'EOF'"'"'
Server = https://mirrors.tuna.tsinghua.edu.cn/archlinux/$repo/os/$arch
Server = https://mirrors.ustc.edu.cn/archlinux/$repo/os/$arch
EOF
                sed -i "s/^#DisableSandboxSyscalls/DisableSandboxSyscalls/" /etc/pacman.conf
                grep -q "^\[multilib\]" /etc/pacman.conf || \
                    printf "\n[multilib]\nInclude = /etc/pacman.d/mirrorlist\n" >> /etc/pacman.conf
                pacman-key --init >/dev/null 2>&1 || true
                pacman-key --populate archlinux >/dev/null 2>&1 || true
                pacman -Syy --noconfirm >/dev/null
                pacman -S --noconfirm --needed \
                    python make file openssl perl \
                    lib32-glibc lib32-gcc-libs lib32-zlib
            '
        elif [ "$(docker inspect -f "{{.State.Running}}" "$CTR")" != "true" ]; then
            echo ">> 启动已存在的 LK 构建容器 $CTR"
            docker start "$CTR" >/dev/null
        fi
    }

    echo ">> 生成字库"
    python3 tools/ayaneo/gen_menu_font.py

    echo ">> 编译（持久容器 $CTR）"
    ensure_ctr
    docker exec "$CTR" bash -lc "cd /lk && make k85v1_64 ARMDECK_VERSION='$VERSION' -j\$(nproc)"

    echo ">> 签名"
    mkdir -p out
    python3 tools/ayaneo/sign_lk.py build-k85v1_64/lk.img "$OUT"
    echo ">> 完成: $OUT"
    ;;
*)
    echo "!! 不支持的宿主系统: $(uname -s)（Linux 使用本机编译，macOS 使用 Docker）" >&2
    exit 1
    ;;
esac
