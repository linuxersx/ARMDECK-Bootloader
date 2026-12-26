#!/usr/bin/env bash
#
# 从主工作树重新导出 overlay 的**通用层**：
#   common/src/     我们新增的文件（相对上游基线未跟踪的）
#   common/patches/ 我们改过的上游文件（每个文件一个 unified diff，-p1 可应用）
#
# 上游基线 = 主工作树 edk2-abl 的 HEAD（9dd1d0b8…，与 d8776a52… 树内容一致）。
# SoC 专有的覆盖/补丁放在 soc/<soc>/ 下，本脚本不动它们。
#
# 用法： ./export.sh            # 导出 common/
#        ./build.sh [soc]       # 再用 overlay 内容组装并编译验证
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
TREE="${TREE:-$HERE/../edk2-abl}"
BASE="${BASE:-9dd1d0b8f913b0a1bdac06f32efb0ced8a721b35}"
DEST="$HERE/common"

cd "$TREE"
head="$(git rev-parse HEAD)"
if [ "$head" != "$BASE" ]; then
  # 允许 HEAD 与 BASE 不同但树内容一致（同一 release 的不同 merge commit）。
  if [ "$(git diff --name-only "$BASE" HEAD | wc -l | tr -d ' ')" != "0" ]; then
    echo "[export] !! 工作树 HEAD=$head 与基线 $BASE 树内容不同，先确认基线再导出" >&2
    exit 1
  fi
  echo "[export] HEAD=$head 与 $BASE 树内容一致，按 $BASE 导出"
fi

rm -rf "$DEST/src" "$DEST/patches"
mkdir -p "$DEST/src" "$DEST/patches"

n_src=0
while IFS= read -r f; do
  [ -n "$f" ] || continue
  case "$f" in
    Build/*|Conf/*|.DS_Store|*.pyc|.armdeck_build_number|.armdeck_src_hash|abl_qtestsign.elf|unsigned_abl.elf|build_modulepkg.log) continue ;;
  esac
  mkdir -p "$DEST/src/$(dirname "$f")"
  cp -p "$f" "$DEST/src/$f"
  n_src=$((n_src + 1))
done <<EOF
$(git ls-files --others --exclude-standard)
EOF

# overlay 独有的东西（主工作树里没有，但 overlay 需要）：字体生成器 + 字体源
if [ -d "$HERE/keep/QcomModulePkg/Tools" ]; then
  mkdir -p "$DEST/src/QcomModulePkg"
  cp -R "$HERE/keep/QcomModulePkg/Tools" "$DEST/src/QcomModulePkg/"
fi

n_patch=0
for f in $(git diff --name-only HEAD); do
  n_patch=$((n_patch + 1))
  name="$(printf '%03d' "$n_patch")-$(echo "$f" | tr '/' '-').patch"
  git diff HEAD -- "$f" > "$DEST/patches/$name"
done

echo "[export] 基线 $BASE → common/"
echo "[export] common/src/     $n_src 个新增文件（+ keep/ 里的 overlay 独有内容）"
echo "[export] common/patches/ $n_patch 个修改文件"
