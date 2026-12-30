# ARMDECK-Bootloader TODO

## 高通 ABL 手柄输入驱动（rsinput / UART MCU）

目标：让高通机型在 ABL 菜单里也能像 LK 一样用 D-pad 和 A/B 控制选择、确认、返回。

已调研信息（Odin 3 / SM8750）：

- DTS 中手柄节点为 `compatible = "gamepad,rsinput"`，挂在 `uart15`，115200 波特率。
- Odin 3 供电/使能：`vdd_mcu_3v3` 使用 TLMM GPIO 83，MCU enable 使用 TLMM GPIO 85。
- SM8550（Odin 2 / Portal 等）同样为 `gamepad,rsinput`，但 enable 为 TLMM GPIO 12、供电为 `vreg_bob2`，需要按机型/DTB 区分。
- 协议源码：`packages/linux/linux-mtk-qcom/drivers/input/joystick/rsinput.c`
  - 帧头：`A5 D3 5A 3D`
  - 命令：`CMD_COMMOD = 0x01`、`CMD_STATUS = 0x02`
  - 初始化：拉起 MCU 供电/enable 后等待 100ms，发送版本请求和参数设置命令。
  - 状态帧 payload 前两字节为 16 位按键位图：D-pad 上下左右、NORTH/WEST/EAST/SOUTH、TL/TR、SELECT/START、THUMBL/THUMBR、MODE/BACK。
- 其他高通机型不一定使用 rsinput（可能是其他 MCU/协议/USB HID/GPIO），需要逐个检查 DTS 与协议。

待实现：

- [ ] 在 ABL BootLib 增加通用 `ArmdeckGamepad` 输入层：
  - 统一输出上/下/左/右/A/B/返回等抽象按键事件；
  - 在 `MenuKeysDetection.c` 轮询中与现有音量键/电源键并存；
  - D-pad 上下移动、A 确认、B 返回，保留原有按键行为。
- [ ] 实现 Odin 3（SM8750）最小 rsinput 驱动：
  - 拉起 TLMM GPIO 83/85，等待 MCU 启动；
  - 初始化 UART15 到 115200（优先检查固件是否提供 HSUART 协议，否则写轻量 GENI/UART 轮询驱动）；
  - 发送 `CMD_COMMOD` 版本/参数初始化帧；
  - 解析 `CMD_STATUS` 帧和校验和，映射按键位图。
- [ ] Odin 3 实机验证 ABL 菜单 D-pad + A/B 操作和启动回归。
- [ ] 适配 SM8550（Odin 2 / Portal 等）的 enable GPIO/供电差异。
- [ ] 评估其他 SM8250 / SM8650 / SM8750 机型的手柄协议，按 DTB 信息分支接入并标记待实机验证。
- [ ] 保持无手柄/超时场景快速回退，不拖慢 ABL 启动；代码体积控制在 FVMAIN_COMPACT 余量内。

## 机型选择页支持 \ARMDECK\dtbs.img

当前 `ArmdeckModel.c` 只扫描 `\KERNEL`、`\boot\Image` 等内嵌 DTB 和 `\boot\grub\*.dtb`；统一镜像把多机型 DTB 放在 `\ARMDECK\dtbs.img`，导致选择页退化到旧的 7 机型兜底列表。

- [ ] `ArmdeckModelScan()` 通过 FatFs/raw 卷读取 `\ARMDECK\dtbs.img`，解析 DTBO 条目的 FDT `model` 并去重生成机型列表。
- [ ] 保留现有 `\KERNEL` / `\boot\grub\*.dtb` 扫描作为兼容路径。
- [ ] Odin 3 实机验证新机型列表可选、选中后 DTB 匹配正常。
