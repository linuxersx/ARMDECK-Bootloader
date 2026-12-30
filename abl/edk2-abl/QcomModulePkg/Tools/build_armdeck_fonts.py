#!/usr/bin/env python3
"""Regenerate the Armdeck HII font headers.

Include/Library/ArmdeckCjkFontSmall.h / ArmdeckCjkFontList.h are generated
artefacts; this file is the source of truth for their parameters. Run it from
anywhere (b410 removed the unused 84px armdeck4x package):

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
# >>> 由 Tools/sync_font_chars.py 生成（勿手改） >>>
# SMALL_CJK：源码里所有字符串字面量的汉字（30px 卡片/标题/页脚）。
# LIST_CJK ：进入 36px 列表标签的汉字（OPTION_ITEM 的 Msg）。
# TITLE_CJK：进入 42px 页面标题的汉字（Cfg.Title / Title 缓冲）。
SMALL_CJK = ("、。「」一上下不与丢个中为主丿之书买交仅他件任会位住体何作你使供信候停储像先免入全共关兼内再写准出分切列初删到制刷前加动化匹区单卡即卸厂原参取变古句可台号名后启员和响器回固在块型处备复大失头如始字存安定容导将小少尚就尾屏展工己已常幕平并序建开式引强当录影径待志态急恢息您意或所打执扩扫找把拉择拿挂按换据接描提操效数文方旋无日时明显暂有期未末本机条来板构柄查标栈校核根槽模次正此步没活流浏消清源滚烦版状率理用电画的盘目直看确磁示禁秒移程稍立等系紧红线组绘统继绪续缺置者自花菜行被装要览解言认记设试该语说请读调败购费起路转载辨返还进连逆选部配里重量钱锁键镜长闭间队除零需面音页项香验骤麻默！（），：；")
LIST_CJK = ("上为主位信储关兼内写分切到加动区单卡卸原取启回型复存容已开式志态恢息择按换日机标槽模消清状用确禁系统继续置自菜言认记设试语调载返还选部重量长闭除音项默：")
TITLE_CJK = ("上为储内分动区单卸原启型存定导引志态择日机浏状的置菜览解认设载还选部重锁项默")
# <<< 由 Tools/sync_font_chars.py 生成 <<<
# The small package keeps the full printable ASCII range: it draws the fastboot
# style screens, whose text is not curated down to a fixed set.
SMALL_ASCII = None

JOBS = (
    # b383: 小字档从 42px（scale 2 的 21*2）降到 30px 行高。cell_height 是
    # 生成器里唯一能脱离 21*scale 的旋钮：宽度仍按 2x 取（latin 8*2=16、
    # CJK 30），字形按 24px em 画，比格高小 6px，留给 latin 的 g/p/q/y
    # 下沿（与 CJK 共用基线）。见 Tools/gen_hiifont.py build_package()。
    dict(name="armdeck2x", scale=2, cell_height=30, cjk_width=30,
         cjk=SMALL_CJK, y_offset=3, cjk_size=24,
         ascii_chars=SMALL_ASCII, cjk_index=2, ascii_width=8,
         header="ArmdeckCjkFontSmall.h", array="mArmdeckFontPkgSmall",
         prefix="ARMDECK_FONT_SMALL",
         macro="ARMDECK_FONT_SMALL_PACKAGE_SIZE"),
    # b416: 列表标签从 42px 降到 36px（仍明显大于正文 30px），标题继续 42px。
    # 两档拆开是为了只把"真正会出现的字"放进各自包里；ASCII 仍保留可打印
    # 全集（机型名/ESP 路径是运行时动态文本）。
    dict(name="armdecklistx", scale=2, cell_height=36, cjk_width=31,
         cjk=LIST_CJK, y_offset=4, cjk_size=28,
         ascii_chars=SMALL_ASCII, cjk_index=2, ascii_width=10,
         header="ArmdeckCjkFontList.h", array="mArmdeckFontPkgList",
         prefix="ARMDECK_FONT_LIST",
         macro="ARMDECK_FONT_LIST_PACKAGE_SIZE"),
    # b416: 42px 只给页面标题用（主菜单/子菜单标题统一 42px）。
    dict(name="armdecktitle", scale=2, cell_height=42, cjk_width=32,
         cjk=TITLE_CJK, y_offset=4, cjk_size=32,
         ascii_chars=SMALL_ASCII, cjk_index=2, ascii_width=11,
         header="ArmdeckCjkFontTitle.h", array="mArmdeckFontPkgTitle",
         prefix="ARMDECK_FONT_TITLE",
         macro="ARMDECK_FONT_TITLE_PACKAGE_SIZE"),
)


def main():
    for job in JOBS:
        blob, stats = G.build_package(
            job["name"], job["scale"], job["cjk"], HIRAGINO, 0,
            job["y_offset"], with_ascii=True, tracking=0,
            ascii_width=job["ascii_width"], ascii_font=SFMONO_BOLD,
            ascii_index=0, ascii_chars=job["ascii_chars"],
            cjk_size=job["cjk_size"], cjk_index=job["cjk_index"],
            cell_height=job.get("cell_height"),
            cjk_width=job.get("cjk_width"))
        path = os.path.join(HEADER_DIR, job["header"])
        G.emit_header(blob, stats, path, job["array"], job["prefix"],
                      job["macro"])
        print("%-22s %5d ASCII %3d CJK  %6d bytes  %s"
              % (job["name"], stats["ascii"], stats["cjk"], len(blob),
                 job["header"]))


if __name__ == "__main__":
    main()
