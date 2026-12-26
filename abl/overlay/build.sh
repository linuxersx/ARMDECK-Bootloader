#!/usr/bin/env bash
#
# Assemble ARMDECK ABL from the upstream CodeLinaro edk2 and build it.
#
#   overlay/common/src/       通用新增文件（Armdeck*.c/.h, GopRotate.c, fonts...）
#   overlay/common/patches/   对上游 tracked 文件的通用改动（unified diff, -p1）
#   overlay/soc/<soc>/src/    该 SoC 覆盖 common/src 的同名文件
#   overlay/soc/<soc>/patches/该 SoC 追加/覆盖 common/patches 的补丁
#   overlay/soc/<soc>/build.env  该 SoC 的 BOARD_BOOTLOADER_PRODUCT_NAME + EXTRA_MAKE
#
# 用法:
#   ./build.sh [soc]        soc 默认 sm8750
#   ./build.sh --all        依次编译所有 SoC（默认列表 sm8750 sm8650 sm8550，
#                           可用 SOC_LIST="sm8750 sm8650" 覆盖），各 SoC 独立装配：
#                           reset 基线 → common/src → common/patches →
#                           soc/<soc>/src → soc/<soc>/patches → 编译 → 签名 → 填充。
#                           针对同一上游文件的 soc 补丁会覆盖 common 的（后者胜）；
#                           补丁打不上则当场报错。
#
# 环境变量 TOOLCHAIN：
#   docker  默认。用本机 abl-builder:aarch64 镜像（我们的电脑）。
#   cross   在 x86_64 Linux 上用本机交叉工具链直接编译（不用容器）：
#           CLANG_BIN=/usr/bin/  CLANG_PREFIX=/usr/bin/aarch64-linux-gnu-
#
# If the clone cannot reach the remote:
#   export https_proxy=http://127.0.0.1:7890 http_proxy=http://127.0.0.1:7890
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
UPSTREAM_REPO="${UPSTREAM_REPO:-https://git.codelinaro.org/clo/la/abl/tianocore/edk2}"
UPSTREAM_COMMIT="${UPSTREAM_COMMIT:-9dd1d0b8f913b0a1bdac06f32efb0ced8a721b35}"

# docker mounts $BUILD_ROOT at /build; container path = /build/abl/edk2
BUILD_ROOT="${BUILD_ROOT:-$HERE/work}"
WORK="${WORK:-$BUILD_ROOT/abl/edk2}"
REL_WORK="${WORK#"$BUILD_ROOT"/}"
IMG="${IMG:-abl-builder:aarch64}"
OUT="${OUT:-$HERE/out}"

# 编译通道：docker（默认，用本机 abl-builder:aarch64 镜像）或 cross（在 x86_64 Linux
# 上用本机交叉工具链直接编译，不用容器）。
TOOLCHAIN="${TOOLCHAIN:-docker}"
# cross 通道的交叉链前缀（覆盖 Makefile 默认的 /usr/bin/aarch64-redhat-linux-）。
CLANG_BIN="${CLANG_BIN:-/usr/bin/}"
CLANG_PREFIX="${CLANG_PREFIX:-/usr/bin/aarch64-linux-gnu-}"
PREBUILT_PYTHON_PATH="${PREBUILT_PYTHON_PATH:-python3}"

QTESTSIGN="${QTESTSIGN:-$HERE/../tools/qtestsign}"

log() { echo "[overlay] $*"; }

# ---- 单个 SoC：从基线重新装配 + 编译 + 签名 + 填充 ----
build_one() {
  local SOC="$1"
  local SOC_DIR="$HERE/soc/$SOC"
  [ -d "$SOC_DIR" ] || { echo "[overlay] 未知 SoC: $SOC（见 overlay/soc/）" >&2; return 1; }
  # shellcheck disable=SC1090
  . "$SOC_DIR/build.env"
  : "${BOARD_BOOTLOADER_PRODUCT_NAME:?build.env 未定义 BOARD_BOOTLOADER_PRODUCT_NAME}"
  local EXTRA_MAKE="${EXTRA_MAKE:-}"

  log "==== $SOC (PRODUCT=$BOARD_BOOTLOADER_PRODUCT_NAME) ===="

  # 1. upstream at pinned commit
  if [ ! -d "$WORK/.git" ]; then
    log "clone upstream $UPSTREAM_REPO @ $UPSTREAM_COMMIT"
    rm -rf "$WORK"; mkdir -p "$(dirname "$WORK")"
    git init -q "$WORK"
    git -C "$WORK" remote add origin "$UPSTREAM_REPO"
  else
    log "reuse upstream copy: $WORK"
  fi

  log "reset to baseline $UPSTREAM_COMMIT"
  if git -C "$WORK" cat-file -e "${UPSTREAM_COMMIT}^{commit}" 2>/dev/null; then
    log "commit already present locally, skipping fetch"
    git -C "$WORK" reset -q --hard "$UPSTREAM_COMMIT"
  else
    git -C "$WORK" fetch -q --depth 1 origin "$UPSTREAM_COMMIT"
    git -C "$WORK" reset -q --hard FETCH_HEAD
  fi
  git -C "$WORK" clean -fdq -e Build -e Conf/.cache

  # 2. 装配：common 先，soc 覆盖 + 追加
  log "copy common/src + soc/$SOC/src"
  cp -R "$HERE/common/src/." "$WORK/"
  [ -d "$SOC_DIR/src" ] && cp -R "$SOC_DIR/src/." "$WORK/"

  log "apply common/patches + soc/$SOC/patches"
  local p
  for p in "$HERE"/common/patches/*.patch; do
    [ -e "$p" ] || continue
    git -C "$WORK" apply --whitespace=nowarn "$p"
  done
  for p in "$SOC_DIR"/patches/*.patch; do
    [ -e "$p" ] || continue
    git -C "$WORK" apply --whitespace=nowarn "$p"
  done

  # 3. build
  if [ "$TOOLCHAIN" = "cross" ]; then
    log "build $SOC (cross toolchain: ${CLANG_PREFIX})"
    ( cd "$WORK" && \
      make BUILD_NATIVE_AARCH64=true SIGN_ABL_IMAGE=false \
        PREBUILT_PYTHON_PATH="$PREBUILT_PYTHON_PATH" \
        CLANG_BIN="$CLANG_BIN" CLANG_PREFIX="$CLANG_PREFIX" \
        BOARD_BOOTLOADER_PRODUCT_NAME="$BOARD_BOOTLOADER_PRODUCT_NAME" \
        $EXTRA_MAKE )
  else
    log "build $SOC (docker $IMG)"
    docker run --rm -e TZ=Asia/Shanghai \
      -e BOARD_BOOTLOADER_PRODUCT_NAME="$BOARD_BOOTLOADER_PRODUCT_NAME" \
      -v "$BUILD_ROOT":/build -w "/build/$REL_WORK" "$IMG" \
      bash -c "make BUILD_NATIVE_AARCH64=true SIGN_ABL_IMAGE=false PREBUILT_PYTHON_PATH=$PREBUILT_PYTHON_PATH $EXTRA_MAKE"
  fi

  # 4. output：签名 + 填充到 1 MiB（可刷机）
  mkdir -p "$OUT"
  cp -f "$WORK/unsigned_abl.elf" "$OUT/unsigned_abl_${SOC}.elf"

  local SIGNED="$OUT/abl_${SOC}.elf"
  local BIN="$OUT/abl_${SOC}_1mb.bin"
  if [ -d "$QTESTSIGN" ]; then
    log "qtestsign sign ($SOC)"
    ( cd "$QTESTSIGN" && PYTHONDONTWRITEBYTECODE=1 python3 qtestsign.py -v 7 abl \
        "$WORK/unsigned_abl.elf" -o "$SIGNED" )
    python3 - "$SIGNED" "$BIN" 1048576 <<'PY'
import sys
src, dst, size = sys.argv[1], sys.argv[2], int(sys.argv[3])
d = open(src, "rb").read()
if len(d) > size:
    sys.exit("image larger than pad size: %d > %d" % (len(d), size))
open(dst, "wb").write(d + b"\x00" * (size - len(d)))
PY
    log "done $SOC: $SIGNED + $BIN"
  else
    log "跳过签名（未找到 $QTESTSIGN）；只有 $OUT/unsigned_abl_${SOC}.elf"
  fi
}

# ---- 参数 ----
ALL=0
SOC=""
for arg in "$@"; do
  case "$arg" in
    --all|all) ALL=1 ;;
    -*) echo "[overlay] 未知参数: $arg" >&2; exit 1 ;;
    *) SOC="$arg" ;;
  esac
done

if [ "$ALL" = "1" ]; then
  # 默认列表（可 SOC_LIST 覆盖），只取实际存在的 SoC 目录。
  LIST="${SOC_LIST:-sm8750 sm8650 sm8550}"
  ok=0; failed=""
  for s in $LIST; do
    [ -d "$HERE/soc/$s" ] || { log "跳过（无 soc/$s）: $s"; continue; }
    if build_one "$s"; then ok=$((ok+1)); else failed="$failed $s"; fi
  done
  log "==== 汇总: 成功 $ok，失败:${failed:- 无} ===="
  [ -z "$failed" ] || exit 1
else
  build_one "${SOC:-sm8750}"
fi
