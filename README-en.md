# ARMDECK-Bootloader — Bootloader Repository / 引导器仓库

[中文版 README](README.md) | English

The ArmDeck bootloader repository, containing both platform bootloaders and the shared menu UI core:

- `abl/`: Qualcomm EDK2 ABL (Odin 3 / Odin 2 / Odin 2 Portal / Pocket ACE and other Qualcomm devices)
- `LK/`: MediaTek MT6785 LK (AYANEO Pocket Air Mini / Konkr Pocket Advance)
- `menu/`: shared ABL / LK menu UI core and host tests

## Version

LK and ABL share the root `VERSION` file:

- `1.0.x`: bug fixes / rebuild releases (`1.0.0 → 1.0.1 → 1.0.2`)
- `1.1.0`, `1.1.1`, ...: minor feature, device or UI updates
- `2.0.0`: incompatible boot format or partition layout changes

Build artifacts and the ABL / LK system information pages both show the unified version (currently `1.0.1`).

## Build

Run the top-level `build.sh` from the repository root:

```sh
# Build everything (LK + ABL sm8750/sm8650/sm8550)
./build.sh

# Build individually
./build.sh lk                 # output: LK/out/lk_v1.0.1.img
./build.sh abl                # build ABL for all three SoCs
./build.sh abl sm8750         # build only one SoC (sm8650 / sm8550 likewise)
./build.sh menu               # host test for the shared menu core
```

The top-level `build.sh` only dispatches; the actual build logic lives in the subdirectory scripts:
- `LK/build.sh`
- `abl/build_and_sign.sh`

You can also build directly inside a subdirectory:

```sh
cd LK && ./build.sh
cd abl && ./build_and_sign.sh sm8750   # sm8650 / sm8550 likewise
```

### Linux (native, no container)

On a Linux host (`uname -s = Linux`), the build scripts will:

1. Check build dependencies and automatically install missing packages via the host package manager (apt / pacman / dnf / yum / zypper / apk; requires root or sudo)
2. Build natively without creating or using Docker containers
3. Sign and produce the final images

Notes:

- `LK/build.sh` uses the bundled x86_64 Linux cross toolchain, so native LK builds require an x86_64 Linux host
- `abl/build_and_sign.sh` uses the host `clang`, `lld`, `llvm-ar`/`llvm-objcopy`, Python/Pillow, `dtc`, `uuidgen`, etc.
- Automatic dependency installation requires network access and sudo/root privileges

### macOS (Docker)

On macOS (`uname -s = Darwin`), Docker is still used:

- ABL: `abl-builder:aarch64` image
- LK: `lkb-arch` container (`archlinux/amd64`), created and prepared automatically on first use

### Windows

WSL (Linux x86_64) is recommended; follow the Linux native build steps inside WSL.

## Artifacts

- `LK/out/lk_v1.0.1.img` (2 MiB signed image; flash to `lk_a` + `lk_b`)
- `abl/out/abl_v1.0.1_<soc>_1mb.bin` (flash to `abl_a` + `abl_b`)

The version comes from the root `VERSION` file and is shared by ABL and LK.
