#!/usr/bin/env python3
"""Regenerate the Armdeck HII font headers.

Include/Library/ArmdeckCjkFont.h and ArmdeckCjkFontSmall.h are generated
artefacts; this file is the source of truth for their parameters. Run it from
anywhere:

    python3 QcomModulePkg/Tools/build_armdeck_fonts.py

The EDK2 makefiles do not track the headers as dependencies of DrawUI.c, so
touch Library/BootLib/DrawUI.c (or clean-build) after regenerating them.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
QCOM = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import gen_hiifont as G  # noqa: E402

HIRAGINO_SYS = "/System/Library/Fonts/Hiragino Sans GB.ttc"
SFMONO_BOLD_SYS = ("/System/Applications/Utilities/Terminal.app/Contents/"
                   "Resources/Fonts/SF-Mono-Bold.otf")

# The source fonts are shipped inside the repo (Tools/fonts/) so regeneration
# works on any machine; fall back to the macOS system copies if missing.
FONT_DIR = os.path.join(HERE, "fonts")


def pick_font(name, system_path):
    local = os.path.join(FONT_DIR, name)
    return local if os.path.exists(local) else system_path


HIRAGINO = pick_font("Hiragino Sans GB.ttc", HIRAGINO_SYS)
SFMONO_BOLD = pick_font("SF-Mono-Bold.otf", SFMONO_BOLD_SYS)
HEADER_DIR = os.path.join(QCOM, "Include", "Library")

# Only characters a menu can actually reach are bundled: every extra ASCII
# glyph costs cell_w * cell_h / 8 bytes in the FV, which is nearly full. The
# digits, a-f, ':' and 'p' are needed by the System Info page to print the SD
# controller register dump ("SD:c%08x p%08x").
BIG_CJK = ("启动系统菜单模式重到关机备选槽位设置来源：调试日志已用禁返回信息"
           "自动闭长按音量加从卡"
           "其分区它择"
           "切换"
           "语言中文"
           # 卸载内部存储 Linux 相关（标题用大字）
           "卸载内部储存上的"
           # b372: 分区列表页用字。
           "内部储存没找到可读分区继续取消")
BIG_ASCII = "' >ACDEFKLMPRSWcdeinorvy0123456789abcdefp:"

SMALL_CJK = ("处理器序列号平台设备状态已解锁定安全启用禁校验来源镜像内存"
             "显示版本部储卡上一步骤日志系统信息屏幕引导置退出返回按音量键选择，"
             "电确认动模式重到关机："
             "浏览从未找到菜单"
             "分区为录此目空"
             # 浏览页的"选择其它分区"和列表行用同一套小字，条高才对齐。
             "其它"
             # 设置页（COMMON_FACTOR = 小字）用到的字：启动来源 / 切换启动槽位 /
             # 调试日志 / 自动启动 / 长按音量加 / 关闭 / 返回 / 日志写到 SD 卡。
             "位切加换槽自试调长闭写到分区开"
             # v331: 设置页与主菜单的"语言"项（切换语言 / 语言：中文）。
             "语言中文"
             # b370: 「卸载内部储存Linux」菜单项与确认页。
             "卸载内部储存上将删除之后所有并把扩展到磁盘末尾此操作不可逆数据会丢"
             "失确认取全"
             # b372: 分区列表页用字。
             "内部储存没找到可读分区继续取消"
             # b376: 主菜单标题下新增的免费声明行。
             "本仅免费使如您花钱购买请他麻烦")
# The small package keeps the full printable ASCII range: it draws the fastboot
# style screens, whose text is not curated down to a fixed set.
SMALL_ASCII = None

JOBS = (
    dict(name="armdeck4x", scale=4, cjk=BIG_CJK, y_offset=9, cjk_size=64,
         ascii_chars=BIG_ASCII, cjk_index=2, ascii_width=11,
         header="ArmdeckCjkFont.h", array="mArmdeckFontPkg",
         prefix="ARMDECK_FONT", macro="ARMDECK_FONT_PACKAGE_SIZE"),
    dict(name="armdeck2x", scale=2, cjk=SMALL_CJK, y_offset=4, cjk_size=32,
         ascii_chars=SMALL_ASCII, cjk_index=2, ascii_width=11,
         header="ArmdeckCjkFontSmall.h", array="mArmdeckFontPkgSmall",
         prefix="ARMDECK_FONT_SMALL",
         macro="ARMDECK_FONT_SMALL_PACKAGE_SIZE"),
)


def main():
    for job in JOBS:
        blob, stats = G.build_package(
            job["name"], job["scale"], job["cjk"], HIRAGINO, 0,
            job["y_offset"], with_ascii=True, tracking=0,
            ascii_width=job["ascii_width"], ascii_font=SFMONO_BOLD,
            ascii_index=0, ascii_chars=job["ascii_chars"],
            cjk_size=job["cjk_size"], cjk_index=job["cjk_index"])
        path = os.path.join(HEADER_DIR, job["header"])
        G.emit_header(blob, stats, path, job["array"], job["prefix"],
                      job["macro"])
        print("%-22s %5d ASCII %3d CJK  %6d bytes  %s"
              % (job["name"], stats["ascii"], stats["cjk"], len(blob),
                 job["header"]))


if __name__ == "__main__":
    main()
