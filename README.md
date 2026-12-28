# ARMDECK-Bootloader — 引导器仓库 / Bootloader Repository

[English README](README-en.md) | 中文

ArmDeck 的引导器仓库，包含两套平台引导程序及共享菜单核心：

- `abl/`：Qualcomm EDK2 ABL（Odin 3 / Odin 2 / Odin 2 Portal / Pocket ACE 等高通机型）
- `LK/`：MediaTek MT6785 LK（AYANEO Pocket Air Mini / Konkr Pocket Advance）
- `menu/`：ABL / LK 共享菜单 UI 核心与宿主机测试

## 版本 / Version

LK 与 ABL 共用根目录 `VERSION` 文件：

- `1.0.x`：修复 / 重新编译发布（`1.0.0 → 1.0.1 → 1.0.2`）
- `1.1.0`、`1.1.1`…：新增功能、机型、UI 等小版本更新
- `2.0.0`：引导格式、分区布局等不兼容变更

构建产物与 ABL / LK 系统信息页都会带上统一版本号（当前 `1.0.1`）。

## 构建

在仓库根目录执行顶层通用入口 `build.sh`：

```sh
# 构建全部（LK + ABL sm8750/sm8650/sm8550）
./build.sh

# 单独构建
./build.sh lk                 # 产物 LK/out/lk_v1.0.1.img
./build.sh abl                # 构建三个 SoC 的 ABL
./build.sh abl sm8750         # 只构建指定 SoC（sm8650 / sm8550 同理）
./build.sh menu               # 宿主机测试共享菜单核心
```

顶层 `build.sh` 只负责分发，具体编译逻辑在子目录脚本：
- `LK/build.sh`
- `abl/build_and_sign.sh`

也可以进入子目录单独构建：

```sh
cd LK && ./build.sh
cd abl && ./build_and_sign.sh sm8750   # sm8650 / sm8550 同理
```

### Linux 实机（无需容器）

在 Linux 宿主机上检测到 `uname -s = Linux` 时，构建脚本会：

1. 检查编译依赖，缺失时自动通过本机包管理器安装（apt / pacman / dnf / yum / zypper / apk，需要 root 或 sudo）
2. 本机直接编译，不再创建或使用 Docker 容器
3. 编译完成后签名并生成镜像

说明：

- `LK/build.sh` 使用仓库内置的 x86_64 Linux 交叉工具链，因此 LK 本机构建需要 x86_64 Linux 主机
- `abl/build_and_sign.sh` 使用本机 `clang`、`lld`、`llvm-ar`/`llvm-objcopy`、Python/Pillow、`dtc`、`uuidgen` 等工具
- 首次自动安装依赖需要网络和 sudo/root 权限

### macOS（使用 Docker）

检测到 `uname -s = Darwin` 时仍使用 Docker：

- ABL：`abl-builder:aarch64` 镜像
- LK：首次自动创建并准备 `lkb-arch` 容器（`archlinux/amd64`）

### Windows

建议使用 WSL（Linux x86_64），在 WSL 中按 Linux 实机方式构建。

## 产物

- `LK/out/lk_v1.0.1.img`（2 MiB 签名镜像，刷入 `lk_a` + `lk_b`）
- `abl/out/abl_v1.0.1_<soc>_1mb.bin`（刷入 `abl_a` + `abl_b`）

版本号来自仓库根目录 `VERSION`，ABL 与 LK 共用同一版本。
