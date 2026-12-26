#!/usr/bin/env python3
"""Recompute the Armdeck font character sets from the menu sources.

BIG_CJK / BIG_ASCII are the characters used by BIG_FACTOR (armdeck4x, large)
strings; SMALL_CJK is every CJK character used by any string literal (a safe
superset of the COMMON_FACTOR small font). Comments are stripped first, so only
text that can actually be drawn counts.

This rewrites the three constants inside build_armdeck_fonts.py. After running
it, regenerate the HII headers and force a recompile:

    python3 QcomModulePkg/Tools/sync_font_chars.py
    python3 QcomModulePkg/Tools/build_armdeck_fonts.py
    touch QcomModulePkg/Library/BootLib/DrawUI.c
"""
import glob
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TARGET = os.path.join(HERE, "build_armdeck_fonts.py")

SCAN_ROOTS = ("Library/BootLib", "Application", "Include")
SKIP = ("/Build/", "lz4", "boringssl", "OpenDice")


def source_files():
    files = []
    for root in SCAN_ROOTS:
        base = os.path.join(REPO, root)
        for ext in ("c", "h"):
            files += glob.glob(os.path.join(base, "**", "*." + ext), recursive=True)
    return [f for f in files if not any(s in f for s in SKIP)]


def strip_comments(text):
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            i = n if j < 0 else j + 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


def literals(text):
    for m in re.finditer(r'"(?:[^"\\]|\\.)*"', text):
        nearby = text[max(0, m.start() - 60):m.end() + 60]
        yield m.group(0)[1:-1], ("BIG_FACTOR" in nearby)


def compute():
    all_cjk, big_cjk, big_ascii = set(), set(), set()
    for path in source_files():
        text = strip_comments(open(path, encoding="utf-8", errors="replace").read())
        for lit, is_big in literals(text):
            for ch in lit:
                if ord(ch) > 0x3000:
                    all_cjk.add(ch)
                    if is_big:
                        big_cjk.add(ch)
                elif is_big and 0x20 <= ord(ch) <= 0x7e:
                    big_ascii.add(ch)
    # A backslash only ever appears as an escape ("\n"); it is never drawn.
    big_ascii.discard("\\")
    return sorted(all_cjk), sorted(big_cjk), sorted(big_ascii)


def main():
    all_cjk, big_cjk, big_ascii = compute()
    block = (
        '# 下面三个集合由 Tools/sync_font_chars.py 扫描源码「去注释后的字符串字面量」得出：\n'
        '# BIG_* 只统计 BIG_FACTOR（armdeck4x 大字）字符串，SMALL_CJK 统计全部字面量（安全超集）。\n'
        '# 菜单里增删文字后重跑 sync_font_chars.py 即可重新生成，再跑本脚本 + touch DrawUI.c。\n'
        'BIG_CJK = ("%s")\n' % "".join(big_cjk) +
        'BIG_ASCII = "%s"\n\n' % "".join(big_ascii) +
        'SMALL_CJK = ("%s")\n' % "".join(all_cjk)
    )
    text = open(TARGET, encoding="utf-8").read()
    new, n = re.subn(
        r'BIG_CJK = \(.*?\n\nSMALL_CJK = \(".*?"\)\n',
        block, text, count=1, flags=re.S)
    if n != 1:
        raise SystemExit("could not locate the BIG_CJK/SMALL_CJK block")
    open(TARGET, "w", encoding="utf-8").write(new)
    print("BIG_CJK   %3d" % len(big_cjk))
    print("BIG_ASCII %3d" % len(big_ascii))
    print("SMALL_CJK %3d" % len(all_cjk))


if __name__ == "__main__":
    main()
