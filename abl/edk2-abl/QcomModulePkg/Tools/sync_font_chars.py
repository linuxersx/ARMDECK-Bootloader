#!/usr/bin/env python3
"""Recompute the Armdeck font character sets from the menu sources.

SMALL_CJK  = every CJK character used by any string literal (30px cards,
             titles, footers: a safe superset of COMMON_FACTOR text).
LIST_CJK   = only the CJK characters that can reach a 42px list label
             (OPTION_ITEM rows in MENU_MSG_INFO arrays, and the strings passed
             to SetMenuMsgInfo(..., OPTION_ITEM, ...)), so the 42px package
             stays small instead of bundling all menu prose.

Comments are stripped first, so only text that can actually be drawn counts.
The big 84px (BIG_FACTOR) package was removed in b410: the GUI never draws at
84px, so there is no 84px character set any more.

This rewrites the generated constants inside build_armdeck_fonts.py. After
running it, regenerate the HII headers and force a recompile:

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

BEGIN = "# >>> 由 Tools/sync_font_chars.py 生成（勿手改） >>>"
END = "# <<< 由 Tools/sync_font_chars.py 生成 <<<"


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


def literal_values(text):
    """Unescaped content of every C string literal in text (adjacent literals
    are returned separately; callers that need a full string join them)."""
    values = []
    for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', text):
        values.append(m.group(1))
    return values


def cjk_of(values):
    chars = set()
    for v in values:
        for ch in v:
            if ord(ch) > 0x3000:
                chars.add(ch)
    return chars


def find_calls(text, name):
    """Yield the argument-list text of every `name ( ... )` call."""
    for m in re.finditer(r"\b" + name + r"\s*\(", text):
        i = m.end() - 1
        depth, j, in_str, esc = 0, i, False, False
        while j < len(text):
            c = text[j]
            if in_str:
                if esc:
                    esc = False
                elif c == "\\":
                    esc = True
                elif c == '"':
                    in_str = False
            else:
                if c == '"':
                    in_str = True
                elif c == "(":
                    depth += 1
                elif c == ")":
                    depth -= 1
                    if depth == 0:
                        break
            j += 1
        if j < len(text):
            yield text[i + 1:j]


def split_args(args):
    parts, depth, start, in_str, esc = [], 0, 0, False, False
    for idx, c in enumerate(args):
        if in_str:
            if esc:
                esc = False
            elif c == "\\":
                esc = True
            elif c == '"':
                in_str = False
            continue
        if c == '"':
            in_str = True
        elif c in "({[":
            depth += 1
        elif c in ")}]":
            depth -= 1
        elif (c == ",") and (depth == 0):
            parts.append(args[start:idx])
            start = idx + 1
    parts.append(args[start:])
    return parts


def array_decl(lit, ident):
    """String literals of `[...] NAME[] = { ... }` or a char buffer."""
    pat = (r"(?:STATIC\s+)?(?:CONST\s+)?CHAR8\s*\*?\s*" + re.escape(ident) +
           r"\s*\[[^\]]*\]\s*=\s*\{")
    out = []
    for m in re.finditer(pat, lit):
        i = m.end() - 1
        depth, j, in_str, esc = 0, i, False, False
        while j < len(lit):
            c = lit[j]
            if in_str:
                if esc:
                    esc = False
                elif c == "\\":
                    esc = True
                elif c == '"':
                    in_str = False
            else:
                if c == '"':
                    in_str = True
                elif c == "{":
                    depth += 1
                elif c == "}":
                    depth -= 1
                    if depth == 0:
                        break
            j += 1
        out += literal_values(lit[i:j])
    return out


def buffer_print_values(lit, ident):
    """Literal text of AsciiSPrint calls whose destination is ident."""
    out = []
    for call in find_calls(lit, "AsciiSPrint"):
        args = split_args(call)
        if args and re.search(r"\b" + re.escape(ident) + r"\b", args[0]):
            out += literal_values(call)
    return out


def ident_values(lit, expr):
    """Strings reachable through identifiers referenced by an argument."""
    out = []
    for ident in set(re.findall(r"[A-Za-z_]\w*", expr)):
        if ident in ("En", "English", "TRUE", "FALSE", "ARRAY_SIZE",
                     "ArmdeckMenuLangIsEnglish", "sizeof", "NULL"):
            continue
        out += array_decl(lit, ident)
        out += buffer_print_values(lit, ident)
    return out


def title_values(lit):
    """Strings rendered as a 42px page title (Cfg.Title / Title buffer /
    ArmdeckUiInfoShow / first row of static menus / BIG_FACTOR title rows)."""
    out = []
    # Cfg.Title = <rhs>;
    for m in re.finditer(r"Cfg\.Title\s*=\s*([^;]*);", lit, re.S):
        out += literal_values(m.group(1))
    # AsciiStrCpyS/StrnCpyS/SPrint (Title, ...)
    for fn in ("AsciiStrCpyS", "AsciiStrnCpyS", "AsciiSPrint"):
        for call in find_calls(lit, fn):
            args = split_args(call)
            if args and re.search(r"\bTitle\b", args[0]):
                out += literal_values(call)
    # ArmdeckUiInfoShow (Title, ...)
    for call in find_calls(lit, "ArmdeckUiInfoShow"):
        args = split_args(call)
        if args:
            out += literal_values(args[0])
    # First row of each static MENU_MSG_INFO array.
    for m in re.finditer(r"MENU_MSG_INFO\s+\w+\s*\[[^\]]*\]\s*=\s*\{", lit):
        j = lit.find("{{", m.end() - 1)
        if j < 0:
            continue
        k = lit.find("}", j + 2)
        if k > j:
            out += literal_values(lit[j:k])
    # BIG_FACTOR rows set at runtime (ESP/model/uninstall-list titles).
    for call in find_calls(lit, "SetMenuMsgInfo"):
        args = split_args(call)
        if len(args) >= 3 and "BIG_FACTOR" in args[2]:
            out += literal_values(args[1])
    return out


def collect():
    all_cjk, list_cjk, title_cjk, labels, titles = set(), set(), set(), [], []

    for path in source_files():
        lit = strip_comments(open(path, encoding="utf-8", errors="replace").read())

        # 30px: every string literal (safe superset of everything drawn small).
        all_cjk |= cjk_of(literal_values(lit))

        # 42px labels: static MENU_MSG_INFO rows whose attribute is OPTION_ITEM.
        # Exact shape: {{<label literal(s)>}, FACTOR, FG, BG, OPTION_ITEM, ...
        # (the label may be prefixed by the zero-width-space macro).
        row_pat = (r"\{\{\s*((?:[A-Za-z_]\w*\s*)?"
                   r"(?:\"(?:[^\"\\]|\\.)*\"\s*)+)\}\s*,\s*"
                   r"[^,{}]+,\s*[^,{}]+,\s*[^,{}]+,\s*OPTION_ITEM\b")
        for m in re.finditer(row_pat, lit):
            vals = literal_values(m.group(1))
            if not vals:
                continue
            joined = "".join(vals)
            labels.append(joined)
            list_cjk |= cjk_of(vals)

        # 42px labels built at runtime: SetMenuMsgInfo(..., OPTION_ITEM, ...).
        for call in find_calls(lit, "SetMenuMsgInfo"):
            args = split_args(call)
            if len(args) < 6 or "OPTION_ITEM" not in args[5]:
                continue
            expr = args[1]
            vals = literal_values(expr)
            if vals:
                labels.append("".join(vals))
                list_cjk |= cjk_of(vals)
            for value in ident_values(lit, expr):
                labels.append(value)
                list_cjk |= cjk_of([value])

        # Reboot picker labels are struct fields, formatted later with "> %a".
        for m in re.finditer(r"ARMDECK_REBOOT_ENTRY\s+\w+\s*\[[^\]]*\]\s*=\s*\{", lit):
            i, depth, j = m.end() - 1, 0, m.end() - 1
            while j < len(lit):
                c = lit[j]
                if c == "{":
                    depth += 1
                elif c == "}":
                    depth -= 1
                    if depth == 0:
                        break
                j += 1
            body = lit[i:j]
            for row in re.finditer(r"\{\s*((?:\"(?:[^\"\\\\]|\\\\.)*\"\s*)+)", body):
                vals = literal_values(row.group(1))
                labels.append("".join(vals))
                list_cjk |= cjk_of(vals)

        # b416: page titles stay 42px, list labels drop to 36px -> separate sets.
        for title in title_values(lit):
            if title:
                titles.append(title)
                title_cjk |= cjk_of([title])

    return all_cjk, list_cjk, title_cjk, labels, titles


def main():
    all_cjk, list_cjk, title_cjk, labels, titles = collect()

    block = (
        BEGIN + "\n"
        "# SMALL_CJK：源码里所有字符串字面量的汉字（30px 卡片/标题/页脚）。\n"
        "# LIST_CJK ：进入 36px 列表标签的汉字（OPTION_ITEM 的 Msg）。\n"
        "# TITLE_CJK：进入 42px 页面标题的汉字（Cfg.Title / Title 缓冲）。\n"
        'SMALL_CJK = ("%s")\n' % "".join(sorted(all_cjk)) +
        'LIST_CJK = ("%s")\n' % "".join(sorted(list_cjk)) +
        'TITLE_CJK = ("%s")\n' % "".join(sorted(title_cjk)) +
        END + "\n"
    )

    text = open(TARGET, encoding="utf-8").read()
    if BEGIN in text and END in text:
        new = re.sub(re.escape(BEGIN) + r".*?" + re.escape(END) + r"\n",
                     block, text, count=1, flags=re.S)
    else:
        # First run on an older file: replace the legacy BIG/SMALL block.
        new = re.sub(
            r'# 下面三个集合.*?SMALL_CJK = \(\".*?\"\)\n',
            block, text, count=1, flags=re.S)
        if new == text:
            raise SystemExit("could not locate the character-set block")
    while block + block in new:
        new = new.replace(block + block, block)
    open(TARGET, "w", encoding="utf-8").write(new)

    print("SMALL_CJK %3d" % len(all_cjk))
    print("LIST_CJK  %3d" % len(list_cjk))
    print("TITLE_CJK %3d" % len(title_cjk))
    print("list labels: %d strings, titles: %d strings"
          % (len(labels), len(titles)))
    # 自检：36px 标签字符在 LIST_CJK；42px 标题字符在 TITLE_CJK。
    miss_l = sorted(c for c in set("".join(labels)) - list_cjk
                    if ord(c) > 0x3000)
    miss_t = sorted(c for c in set("".join(titles)) - title_cjk
                    if ord(c) > 0x3000)
    print("LIST missing: %s" % (miss_l if miss_l else "[]"))
    print("TITLE missing: %s" % (miss_t if miss_t else "[]"))


if __name__ == "__main__":
    main()
