#!/usr/bin/env bash
# Shared Linux native-build dependency helpers for ARMDECK-Bootloader.
# Sourced by LK/build.sh and abl/build_and_sign.sh on Linux hosts.
# macOS builds continue to use Docker containers in the platform scripts.

armdeck_linux_sudo() {
    if [ "$(id -u)" -eq 0 ]; then
        "$@"
    elif command -v sudo >/dev/null 2>&1; then
        sudo "$@"
    else
        echo "!! 需要 root 或 sudo 权限安装编译依赖" >&2
        return 1
    fi
}

armdeck_linux_find_tool() {
    local name="$1"
    if command -v "$name" >/dev/null 2>&1; then
        command -v "$name"
        return 0
    fi
    ls /usr/lib/llvm-*/bin/"$name" 2>/dev/null | sort -V | tail -n 1
}

armdeck_linux_lk_ready() {
    command -v make >/dev/null 2>&1 &&
    command -v python3 >/dev/null 2>&1 &&
    command -v openssl >/dev/null 2>&1 &&
    python3 -c 'import PIL' >/dev/null 2>&1 &&
    [ -e /lib/ld-linux.so.2 ]
}

armdeck_linux_ensure_ld32() {
    local src
    [ -e /lib/ld-linux.so.2 ] && return 0
    for src in /lib32/ld-linux.so.2 /usr/lib32/ld-linux.so.2; do
        if [ -e "$src" ]; then
            armdeck_linux_sudo ln -sf "$src" /lib/ld-linux.so.2
            return 0
        fi
    done
    return 1
}

armdeck_linux_abl_ready() {
    local c
    for c in make gcc g++ python3 openssl dtc uuidgen bison flex perl file; do
        command -v "$c" >/dev/null 2>&1 || return 1
    done
    [ -n "$(armdeck_linux_find_tool clang)" ] || return 1
    [ -n "$(armdeck_linux_find_tool ld.lld)" ] || return 1
    [ -n "$(armdeck_linux_find_tool llvm-ar)" ] || return 1
    [ -n "$(armdeck_linux_find_tool llvm-objcopy)" ] || return 1
    python3 -c 'import PIL' >/dev/null 2>&1 || return 1
}

armdeck_linux_install_deps() {
    local role="$1"
    local arch="$2"
    local -a pkgs=()

    if command -v apt-get >/dev/null 2>&1; then
        export DEBIAN_FRONTEND=noninteractive
        if [ "$role" = "lk" ]; then
            pkgs=(make python3 python3-pil openssl perl file libc6-i386)
        else
            pkgs=(build-essential make clang lld llvm python3 python3-pil
                  python3-setuptools openssl device-tree-compiler uuid-runtime
                  uuid-dev bison flex perl file)
            if [ "$arch" = "x86_64" ]; then
                pkgs+=(gcc-aarch64-linux-gnu libc6-dev-arm64-cross)
            fi
        fi
        echo "==> Linux 依赖缺失，使用 apt-get 安装: ${pkgs[*]}"
        armdeck_linux_sudo apt-get update -qq
        armdeck_linux_sudo apt-get install -y --no-install-recommends "${pkgs[@]}"
    elif command -v pacman >/dev/null 2>&1; then
        if [ "$role" = "lk" ]; then
            if ! grep -q '^\[multilib\]' /etc/pacman.conf 2>/dev/null; then
                printf '\n[multilib]\nInclude = /etc/pacman.d/mirrorlist\n' | \
                    armdeck_linux_sudo tee -a /etc/pacman.conf >/dev/null
            fi
            pkgs=(make python python-pillow openssl perl file lib32-glibc)
        else
            pkgs=(base-devel make clang lld llvm python python-pillow
                  python-setuptools openssl dtc util-linux bison flex perl file)
            if [ "$arch" = "x86_64" ]; then
                pkgs+=(aarch64-linux-gnu-gcc)
            fi
        fi
        echo "==> Linux 依赖缺失，使用 pacman 安装: ${pkgs[*]}"
        armdeck_linux_sudo pacman -Sy --noconfirm --needed "${pkgs[@]}"
    elif command -v dnf >/dev/null 2>&1; then
        if [ "$role" = "lk" ]; then
            pkgs=(make python3 python3-pillow openssl perl file glibc.i686)
        else
            pkgs=(gcc gcc-c++ make clang lld llvm python3 python3-pillow
                  python3-setuptools openssl dtc libuuid-devel util-linux
                  bison flex perl file)
            if [ "$arch" = "x86_64" ]; then
                pkgs+=(gcc-aarch64-linux-gnu glibc-devel-aarch64-linux-gnu)
            fi
        fi
        echo "==> Linux 依赖缺失，使用 dnf 安装: ${pkgs[*]}"
        armdeck_linux_sudo dnf install -y "${pkgs[@]}"
    elif command -v yum >/dev/null 2>&1; then
        if [ "$role" = "lk" ]; then
            pkgs=(make python3 python3-pillow openssl perl file glibc.i686)
        else
            pkgs=(gcc gcc-c++ make clang lld llvm python3 python3-pillow
                  python3-setuptools openssl dtc libuuid-devel util-linux
                  bison flex perl file)
            if [ "$arch" = "x86_64" ]; then
                pkgs+=(gcc-aarch64-linux-gnu glibc-devel-aarch64-linux-gnu)
            fi
        fi
        echo "==> Linux 依赖缺失，使用 yum 安装: ${pkgs[*]}"
        armdeck_linux_sudo yum install -y "${pkgs[@]}"
    elif command -v zypper >/dev/null 2>&1; then
        if [ "$role" = "lk" ]; then
            pkgs=(make python3 python3-Pillow openssl perl file glibc-32bit)
        else
            pkgs=(gcc gcc-c++ make clang lld llvm python3 python3-Pillow
                  python3-setuptools openssl dtc uuid-devel util-linux
                  bison flex perl file)
        fi
        echo "==> Linux 依赖缺失，使用 zypper 安装: ${pkgs[*]}"
        armdeck_linux_sudo zypper --non-interactive install "${pkgs[@]}"
    elif command -v apk >/dev/null 2>&1; then
        if [ "$role" = "lk" ]; then
            pkgs=(make python3 py3-pillow openssl perl file)
        else
            pkgs=(build-base make clang lld llvm python3 py3-pillow
                  openssl dtc util-linux-dev bison flex perl file)
        fi
        echo "==> Linux 依赖缺失，使用 apk 安装: ${pkgs[*]}"
        armdeck_linux_sudo apk add --no-cache "${pkgs[@]}"
    else
        echo "!! 未识别到受支持的包管理器（apt/pacman/dnf/yum/zypper/apk），请手动安装依赖" >&2
        return 1
    fi
    : "$arch"
}

armdeck_linux_ensure_deps() {
    local role="$1"
    local arch
    arch="$(uname -m)"

    case "$role" in
        lk)
            if ! armdeck_linux_lk_ready; then
                armdeck_linux_install_deps lk "$arch"
                armdeck_linux_ensure_ld32 || true
            fi
            armdeck_linux_lk_ready || {
                echo "!! LK 依赖安装后仍缺少命令、Python Pillow 或 32 位动态加载器 /lib/ld-linux.so.2" >&2
                return 1
            }
            ;;
        abl)
            armdeck_linux_abl_ready && return 0
            armdeck_linux_install_deps abl "$arch"
            armdeck_linux_abl_ready || {
                echo "!! ABL 依赖安装后仍缺少命令（需要 clang/lld/llvm-ar/llvm-objcopy/Pillow/uuidgen/dtc 等）" >&2
                return 1
            }
            ;;
        *)
            echo "!! 未知的依赖角色: $role" >&2
            return 1
            ;;
    esac
}

# Build a private toolchain symlink directory so EDK2 can find clang, ld.lld,
# llvm-ar/ar and llvm-objcopy/objcopy regardless of how the distro names them.
armdeck_linux_prepare_abl_toolchain() {
    local base="$1"
    local dest="$base/out/.linux-toolchain"
    local cc lld ar objcopy

    cc="$(armdeck_linux_find_tool clang)"
    lld="$(armdeck_linux_find_tool ld.lld)"
    ar="$(armdeck_linux_find_tool llvm-ar)"
    objcopy="$(armdeck_linux_find_tool llvm-objcopy)"
    [ -n "$cc" ] && [ -n "$lld" ] && [ -n "$ar" ] && [ -n "$objcopy" ] || {
        echo "!! 无法定位 clang / ld.lld / llvm-ar / llvm-objcopy" >&2
        return 1
    }
    rm -rf "$dest"
    mkdir -p "$dest"
    wrap_tool() {
        local name="$1" target="$2"
        cat > "$dest/$name" <<EOF
#!/bin/sh
exec "$target" "\$@"
EOF
        chmod +x "$dest/$name"
    }
    if [ -d /usr/aarch64-linux-gnu/include ]; then
        cat > "$dest/clang" <<EOF
#!/bin/sh
exec "$cc" --sysroot=/usr/aarch64-linux-gnu "\$@"
EOF
        chmod +x "$dest/clang"
    else
        wrap_tool clang "$cc"
    fi
    wrap_tool ld.lld "$lld"
    wrap_tool llvm-ar "$ar"
    wrap_tool ar "$ar"
    wrap_tool llvm-objcopy "$objcopy"
    wrap_tool objcopy "$objcopy"
    printf '%s/\n' "$dest"
}
