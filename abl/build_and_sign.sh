#!/usr/bin/env bash
# Linux 实机：自动安装本机编译依赖后直接 make（不需要容器）。
# macOS：在 abl-builder:aarch64 容器里编译。
# 编译后用 qtestsign 做测试签名，填充到 1 MiB。
#
# 多 SoC：目标来自 overlay/soc/<soc>/build.env（BOARD_BOOTLOADER_PRODUCT_NAME + EXTRA_MAKE，
# 与 overlay 共用同一份单一真源）。默认 sm8750。
#
# 版本号：共享 .armdeck_build_number，每次构建自增 bNNN，写回 ArmdeckInfo.c 的
# ARMDECK_BUILD_TAG；产物按 SoC 命名归档到 out/abl_bNNN_<soc>[_1mb].bin。
#
# 用法：
#   ./build_and_sign.sh                # 默认 sm8750
#   ./build_and_sign.sh sm8650
#   ./build_and_sign.sh sm8550 --flash # 编完直接刷机
#   SOC=sm8750 ./build_and_sign.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$ROOT/edk2-abl"
HOST_OS="$(uname -s)"
IMG="${IMG:-abl-builder:aarch64}"
QTESTSIGN="$ROOT/tools/qtestsign"
OUT="$ROOT/out"
VERSION_FILE="$ROOT/../VERSION"
PAD_BYTES=1048576

SOC="${SOC:-sm8750}"
FLASH=0
for arg in "$@"; do
  case "$arg" in
    --flash) FLASH=1 ;;
    -*) echo "未知参数: $arg" >&2; exit 1 ;;
    *) SOC="$arg" ;;
  esac
done

if [ "$HOST_OS" = "Linux" ]; then
  . "$ROOT/../linux-deps.sh"
  armdeck_linux_ensure_deps abl
fi

ENVFILE="$ROOT/overlay/soc/$SOC/build.env"
[ -f "$ENVFILE" ] || { echo "未知 SoC: $SOC（缺 $ENVFILE，见 overlay/soc/）" >&2; exit 1; }
# shellcheck disable=SC1090
. "$ENVFILE"
: "${BOARD_BOOTLOADER_PRODUCT_NAME:?build.env 未定义 BOARD_BOOTLOADER_PRODUCT_NAME}"
EXTRA_MAKE="${EXTRA_MAKE:-}"

VERSION="$(cat "$VERSION_FILE" 2>/dev/null || true)"
[ -n "$VERSION" ] || { echo "缺少统一版本文件: $VERSION_FILE" >&2; exit 1; }

# LK 与 ABL 共用仓库根目录 VERSION；源码变化仅用于触发字库重算，
# 不再自动递增独立 bNNN 版本号。
# 指纹里把 ArmdeckInfo.c 的 ARMDECK_BUILD_TAG 行归一化（否则版本号自指）。
TAGFILE="$SRC/QcomModulePkg/Library/BootLib/ArmdeckInfo.c"
HASHFILE="$SRC/.armdeck_src_hash"
hash_stdin() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum | awk '{print $1}'
  else
    shasum -a 256 | awk '{print $1}'
  fi
}

src_fingerprint() {
  # 始终按 QcomModulePkg 源文件内容计算指纹（不包含 HEAD/版本号/build tag），
  # 这样多个 SoC 连续构建共用同一个 bNNN，提交版本号也不会再次递增。
  (
    cd "$SRC" || exit 1
    find QcomModulePkg -type f \
      ! -path '*/Build/*' ! -path '*/Conf/*' \
      ! -name '*.elf' ! -name '*.log' ! -name '*.bin' \
      ! -name '.armdeck_build_number' ! -name '.armdeck_src_hash' \
      | LC_ALL=C sort \
      | while IFS= read -r f; do
          echo "== $f"
          if [ "$f" = "QcomModulePkg/Library/BootLib/ArmdeckInfo.c" ]; then
            sed -E 's/#define ARMDECK_BUILD_TAG "[^"]*"/#define ARMDECK_BUILD_TAG ""/' "$f"
          else
            cat "$f"
          fi
        done
  ) | hash_stdin
}
CUR_FP="$(src_fingerprint)"
LAST_FP="$(cat "$HASHFILE" 2>/dev/null || echo '')"
if [ "$CUR_FP" != "$LAST_FP" ]; then
  # b410: 源码变了就在编译前按源码重算字库（宿主机上跑，不进 docker）。
  # sync 幂等：重复运行不会叠加注释；build 只重写生成头；失败会因 set -e 退出。
  echo "==> 同步字库字符集"
  python3 "$SRC/QcomModulePkg/Tools/sync_font_chars.py"
  python3 "$SRC/QcomModulePkg/Tools/build_armdeck_fonts.py"
  touch "$SRC/QcomModulePkg/Library/BootLib/DrawUI.c"

  # 字库脚本会改写 build_armdeck_fonts.py / 生成头；指纹要记录"跑完字库之后"
  # 的状态，否则下一次构建会误判源码又变了。
  CUR_FP="$(src_fingerprint)"
  echo "$CUR_FP" > "$HASHFILE"
fi
sed -i.bak -E "s/#define ARMDECK_BUILD_TAG \"[^\"]*\"/#define ARMDECK_BUILD_TAG \"v${VERSION}\"/" \
  "$TAGFILE"
rm -f "$TAGFILE.bak"
echo "==> 版本 v${VERSION}  SoC=${SOC}  PRODUCT=${BOARD_BOOTLOADER_PRODUCT_NAME}"

echo "==> 编译 (unsigned_abl.elf)"
# EDK2 BuildEnv.sh 会缓存旧工作区路径（例如换宿主机/容器挂载路径后仍指向旧路径），
# 每次构建前移除，让 edksetup.sh 按当前环境重新生成。
rm -f "$SRC/Conf/BuildEnv.sh"
if [ "$HOST_OS" = "Linux" ]; then
  TOOLCHAIN_DIR="$(armdeck_linux_prepare_abl_toolchain "$ROOT")"
  echo "    Linux 本机编译（$(uname -m)），工具链目录: $TOOLCHAIN_DIR"
  (
    cd "$SRC"
    # shellcheck disable=SC2086
    env TZ=Asia/Shanghai \
      BOARD_BOOTLOADER_PRODUCT_NAME="$BOARD_BOOTLOADER_PRODUCT_NAME" \
      CLANG_BIN="$TOOLCHAIN_DIR" \
      CLANG_PREFIX="$TOOLCHAIN_DIR" \
      PREBUILT_PYTHON_PATH=python3 \
      make BUILD_NATIVE_AARCH64=true SIGN_ABL_IMAGE=false $EXTRA_MAKE
  )
else
  docker run --rm --platform linux/arm64 \
    -e TZ=Asia/Shanghai \
    -e BOARD_BOOTLOADER_PRODUCT_NAME="$BOARD_BOOTLOADER_PRODUCT_NAME" \
    -e CLANG_BIN=/usr/bin/ \
    -e CLANG_PREFIX=/usr/bin/ \
    -v "$SRC":/build/abl/edk2 -w /build/abl/edk2 "$IMG" \
    bash -c "make BUILD_NATIVE_AARCH64=true SIGN_ABL_IMAGE=false PREBUILT_PYTHON_PATH=python3 $EXTRA_MAKE"
fi

echo "==> 测试签名 (abl_qtestsign.elf)"
cd "$QTESTSIGN"
PYTHONDONTWRITEBYTECODE=1 python3 qtestsign.py -v 7 abl \
  "$SRC/unsigned_abl.elf" -o "$SRC/abl_qtestsign.elf"

mkdir -p "$OUT"
ELF="$OUT/abl_v${VERSION}_${SOC}.elf"
BIN="$OUT/abl_v${VERSION}_${SOC}_1mb.bin"
cp -f "$SRC/abl_qtestsign.elf" "$ELF"
python3 - "$ELF" "$BIN" "$PAD_BYTES" <<'PY'
import sys
src, dst, size = sys.argv[1], sys.argv[2], int(sys.argv[3])
d = open(src, "rb").read()
if len(d) > size:
    sys.exit("image larger than pad size: %d > %d" % (len(d), size))
open(dst, "wb").write(d + b"\x00" * (size - len(d)))
print("padded %d -> %d bytes" % (len(d), size))
PY

echo "==> 产物 (版本 v${VERSION}, ${SOC})"
ls -l "$SRC/unsigned_abl.elf" "$ELF" "$BIN"

if [ "$FLASH" = "1" ]; then
  echo "==> 等待 fastboot 设备"
  dev=""
  for i in $(seq 1 150); do
    dev=$(fastboot devices 2>/dev/null | awk 'NR==1{print $1}')
    [ -n "$dev" ] && break
    sleep 1
  done
  [ -z "$dev" ] && { echo "没检测到 fastboot 设备" >&2; exit 1; }
  echo "==> 刷写 $dev: abl_a + abl_b"
  for try in 1 2 3 4 5; do
    if fastboot flash abl_a "$BIN" && fastboot flash abl_b "$BIN"; then
      echo "==> 刷写完成，重启"; fastboot reboot; break
    else
      echo ">> try $try 失败，重试"; sleep 3
    fi
  done
fi
