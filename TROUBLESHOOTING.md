# ABL 调试与恢复笔记 / ABL Debugging & Recovery Notes

> 记录实机踩坑与恢复命令，避免重复排查。
> Notes from on-device debugging and recovery so the same pitfalls are not repeated.

## 1. 设备进 900E（QUSB_BULK_CID）恢复

**现象**：USB 设备名变成 `QUSB_BULK_CID:xxxx_SN:...`，`idVendor=05c6`、`idProduct=0x900e`，不是 fastboot 0x9008，也不是正常 ABL 菜单。

这是高通 **crash dump / RAM dump 模式**（SoC 在 ABL 里崩溃后进入），不是变砖。

```sh
# 需要 qdl >= v2.9 的独立 reset（不需要 programmer）
# Homebrew: brew install qdl  (2.9.1 已验证)
/opt/homebrew/bin/qdl reset
```

输出大致：

```text
Collecting crash dump from device (PID 0x900e, serial: ...)
device reset
```

设备随后会自动重启回 ABL 菜单/fastboot。

**注意**：
- `/Users/mizichao/commandline/qdl/qdl` 是 v2.1，没有独立 `reset` 子命令，只用于带 programmer 的刷写；不要拿它直接 reset。
- 旧版 `qdl <prog> rawprogram.xml` 会走 Firehose 刷写流程，单纯重启不要用。
- 若 `qdl reset` 不可用，可长按电源键约 10 秒强制关机再开机。

## 2. `fastboot oem armdeck-dbg diag` 曾导致 900E 崩溃（已修）

`ArmdeckGamepadDiag()` 原先无论手柄类型都会读取 SM8750 的 UART15/GENI 寄存器
（`GP_UART15_BASE=0x0089C000`）。在 Pocket ACE（SM8550B + USB HID）上访问未映射/不适用
的寄存器会导致 ABL 异常并掉入 900E crash dump 模式。

修复：`mGpFamily == GP_FAM_USBHID` 时跳过 TLMM/GENI/CLK 的原始 MMIO 打印，改为输出
`USB vid/pid/int/ep/max/dev` 信息。`diag` 现在可安全在 Pocket ACE 上使用。

## 3. AYANEO Pocket ACE：Linux 启动后 ABL 菜单手柄无反应

**原因**：Linux 启动时 `armdeck-device-quirks` 会把 AYANEO Pocket MCU 切到 Xbox 360 模式，
枚举为 `045e:028e`。ABL 的 `GpUsbHidPoll()` 目前只按 AYANEO 原生报告布局解析：

- `Rep[0..7]`：4 个 16 位摇杆轴
- `Rep[8]`：低 4 位 hat、高 4 位按键低 4 位
- `Rep[9..10]`：其余按键位
- `Rep[12..13]`：左右扳机

而 `045e:028e` 的 xpad 报告布局不同（buttons data[2..3]、triggers data[4..5]、
sticks data[6..13]），导致 ABL 匹配到设备却解析不到按键。

**已修**：`GpUsbHidPoll()` 按 `mGpUsbVid/mGpUsbPid` 分支：
- `045E:028E` 按 Xbox 360 xpad 报告布局解析（dpad/buttons data[2..3]、triggers data[4..5]、sticks data[6..13]）；
- 原生 `4001:0428` / 默认模式保持现有 16 字节布局。

另外，Android 启动不会执行 Linux 的 quirk，MCU 会回到原生 `4001:0428`，所以从 Android
回 ABL 时手柄会恢复；Linux 启动后切到 `045E:028E` 现在也能正常解析。

## 4. ESP 浏览页为什么不显示 txt / dtbs.img / SHA256SUMS

`ArmdeckEspBrowse.c` 的文件列表只显示：

- 目录
- `.efi` 文件
- 命中和内核/initrd 关键字的名字：`KERNEL`、`ZIMAGE`、`VMLINUX`、`VMLINUZ`、
  `INITRD`、`INITRAMFS`、`UIMAGE`、`FIT.ITB`、`BOOT.IMG`，以及精确的 `Image` / `Image.gz`

所以进入 `\ARMDECK` 只看到 `Image.gz` 和 `initramfs.gz` 是正常现象；
`cmdline.txt`、`title.txt`、`dtbs.img`、`SHA256SUMS` 被过滤掉，不代表被删除。

## 5. 启动选项看不到 SD 卡上的 ARMDECK（已修）

**现象**：ABL 启动选项列表只有 Android，没有 `SD:ARMDECK`；`浏览分区文件` 却能看到
`\ARMDECK\Image.gz` 和 `initramfs.gz`。

**排查**：新增 `fastboot oem armdeck-dbg bootopt` 打印卷/条目，首次主菜单绘制时的预枚举
只得到 `vols=1`（内置卷 `NO NAME`），`linux=0`；而在之后重新探测 SD 后变成
`vols=2`，`vol0 SD part=1 label=ARMDECK_ESP`，并有 `SD:ARMDECK` 条目
（kernel=Image.gz）。根因是主菜单首次绘制的预扫描太早，SD 还没就绪、且扫描结果被缓存。

**修复**：
- `BeEnsureVolumes(TRUE)` 探测 SD 前先 `ArmdeckSdResetProbe()` 清掉早先的失败缓存；
- `ArmdeckBootOptionsInlineOpen()` 打开启动选项时重新探测 SD、重扫卷、重建条目，
  并在必要时重画主菜单（重扫可能触发 ConnectController 清屏）。

**记住**：ESP 浏览页只显示内核/initrd/.efi 名字，`cmdline.txt`、`title.txt`、`dtbs.img`、
`SHA256SUMS` 被过滤掉是正常的，不代表文件丢失。
