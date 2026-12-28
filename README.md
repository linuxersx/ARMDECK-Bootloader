# ARMDECK-Bootloader

ArmDeck 的引导器仓库，包含两套平台引导程序及共享菜单核心：

- `abl/`：Qualcomm EDK2 ABL（Odin 3 / Odin 2 / Odin 2 Portal / Pocket ACE 等高通机型）
- `LK/`：MediaTek MT6785 LK（AYANEO Pocket Air Mini / Konkr Pocket Advance）
- `menu/`：ABL / LK 共享菜单 UI 核心与宿主机测试

## 构建

在仓库根目录执行顶层通用入口 `build.sh`：

```sh
# 构建全部（LK + ABL sm8750/sm8650/sm8550）
./build.sh

# 单独构建
./build.sh lk                 # 产物 LK/out/lk_build.img
./build.sh abl                # 构建三个 SoC 的 ABL
./build.sh abl sm8750         # 只构建指定 SoC（sm8650 / sm8550 同理）
./build.sh menu              # 宿主机测试共享菜单核心
```

顶层 `build.sh` 只负责分发，具体编译逻辑在子目录脚本：
- `LK/build.sh`
- `abl/build_and_sign.sh`

也可以进入子目录单独构建：

```sh
cd LK && ./build.sh out/lk_build.img
cd abl && ./build_and_sign.sh sm8750   # sm8650 / sm8550 同理
```

### 依赖

- Bash、Python 3、Docker
- ABL 构建需要本地已有 `abl-builder:aarch64` 镜像
- LK 构建首次会自动创建/准备 `lkb-arch` 容器（容器内使用 `make`）
- 菜单测试需要 `clang`

## 产物

- `LK/out/lk_build.img`（2 MiB 签名镜像，刷入 `lk_a` + `lk_b`）
- `abl/out/abl_b<NNN>_<soc>_1mb.bin`（刷入 `abl_a` + `abl_b`）

ABL 构建版本号由 `abl/edk2-abl/.armdeck_build_number` 管理，按源码内容自动递增并在多个 SoC 间共享。
