#!/bin/bash
# LK 构建：先补字库（源码里新增中文会自动收进子集），再编译、签名。
# 用法：./build.sh [输出名]   （默认 out/lk_build.img）
#
# 所有构建容器统一用 Arch Linux，持久化，软件源走国内镜像。
# 首次运行会自动创建 lkb-arch 容器并安装 LK 工具链依赖；之后直接复用。
set -e
cd "$(dirname "$0")"
OUT=${1:-out/lk_build.img}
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
docker exec "$CTR" bash -lc 'cd /lk && make k85v1_64 -j$(nproc)'

echo ">> 签名"
mkdir -p out
python3 tools/ayaneo/sign_lk.py build-k85v1_64/lk.img "$OUT"
echo ">> 完成: $OUT"
