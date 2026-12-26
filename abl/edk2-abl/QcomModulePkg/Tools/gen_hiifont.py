#!/usr/bin/env python3
"""Generate an EDK2 HII font package (EFI_HII_PACKAGE_FONTS, type 0x05) that
carries both ASCII and CJK glyphs at an arbitrary glyph scale.

Why this exists next to gen_simplefont.py: the SimpleFont format pins every
cell to 8x19 (narrow) or 16x19 (wide) -- Font.c:238-240 hardcodes
EFI_GLYPH_WIDTH/EFI_GLYPH_HEIGHT and ignores whatever the package's own cell
info says. At 1620x1080 the ABL menu draws with sysfont2x and sysfont4x, so a
19px CJK glyph looks tiny. An HII font package lets us declare the cell size
per glyph block, so CJK can be rendered at 16*N x 19*N and match the latin
text it sits next to.

Registered under a distinct font name (default "armdeck4x"), so it coexists
with the prebuilt sysfontNx packages. Callers select it with

    FontInfoMask = EFI_FONT_INFO_ANY_STYLE | EFI_FONT_INFO_ANY_SIZE

which is the branch of IsFontInfoExisted() that matches on FontName alone; the
name "armdeck4x" differs from "sysdefault", so IsSystemFontInfo() returns FALSE
and the SimpleFont fallback is never taken.

On-disk layout (MdePkg/Include/Uefi/UefiInternalFormRepresentation.h; parser in
MdeModulePkg/Universal/HiiDatabaseDxe/Database.c and Font.c):

    EFI_HII_FONT_PACKAGE_HDR {
        EFI_HII_PACKAGE_HEADER Header;   // UINT32 Length:24, Type:8  (0x05)
        UINT32                 HdrSize;  // total header bytes, incl. FontFamily
        UINT32                 GlyphBlockOffset;  // parsed but never read
        EFI_HII_GLYPH_INFO     Cell;     // FontInfo.FontSize := Cell.Height
        EFI_HII_FONT_STYLE     FontStyle;
        CHAR16                 FontFamily[];      // NUL terminated
    }
    // glyph block stream starts at HdrSize
    EFI_HII_GIBT_GLYPHS_BLOCK {
        UINT8              BlockType;   // 0x11
        EFI_HII_GLYPH_INFO Cell;        // starts at +1, no padding
        UINT16             Count;       // at +11
        UINT8              BitmapData[];// at +13
    }
    EFI_HII_GIBT_SKIP2_BLOCK {
        UINT8  BlockType;   // 0x21
        UINT16 SkipCount;   // at +1
        UINT8  Pad;         // the parser advances sizeof(...) == 4
    }
    UINT8 BlockType;        // 0x00, EFI_HII_GIBT_END

The glyph stream is a linear walk over Unicode code points starting at
U+0001, so sparse ranges are reached with SKIP2. Bitmaps are row major with
(WIDTH + 7) / 8 bytes per row and bit 7 of each row byte the leftmost pixel
(Font.c:415, "The glyph's upper left hand corner pixel is the most significant
bit of the first bitmap byte").

Cell geometry: height defaults to 21 * SCALE (cell_height overrides it, which
is how armdeck2x is a 30px line rather than 42) so CJK lines up with latin
text; ASCII cells are 8 * SCALE wide and CJK cells 16 * SCALE, which gives one
CJK advance equal to two latin advances unless cjk_width overrides it.
"""

import argparse
import struct
import sys

GLYPH_HEIGHT = 21
GLYPH_WIDTH = 8

PACKAGE_FONTS = 0x05
PACKAGE_END = 0xDF

GIBT_GLYPHS = 0x11
GIBT_SKIP1 = 0x22
GIBT_SKIP2 = 0x21
GIBT_END = 0x00

# Font.c reads the Cell from BlockPtr + 1, but steps by sizeof(struct) which
# includes the trailing padding byte.
GIBT_GLYPHS_DATA_OFFSET = 13
GIBT_SKIP1_SIZE = 2
GIBT_SKIP2_SIZE = 3

FONT_PKG_HDR_FIXED = 26  # header is #pragma pack(1): Cell (10) ends at 22, FontStyle at 26

ASCII_CHARS = [chr(c) for c in range(0x20, 0x7F)]

SUPERSAMPLE = 8
THRESHOLD = 110

DEFAULT_FONT_CANDIDATES = [
    "/System/Library/Fonts/Hiragino Sans GB.ttc",
    "/System/Library/Fonts/STHeiti Light.ttc",
    "/System/Library/Fonts/STHeiti Medium.ttc",
    "/System/Library/Fonts/Songti.ttc",
]


def pick_font(explicit):
    import os
    if explicit:
        return explicit
    for path in DEFAULT_FONT_CANDIDATES:
        if os.path.exists(path):
            return path
    raise SystemExit("no CJK font found; pass --font")


def pack_rows(img, width, height):
    """Pack a greyscale image into rows of (width+7)//8 bytes, MSB = left."""
    rows = []
    row_bytes = (width + GLYPH_WIDTH - 1) // GLYPH_WIDTH
    for y in range(height):
        row = []
        for chunk in range(row_bytes):
            byte = 0
            for bit in range(GLYPH_WIDTH):
                x = chunk * GLYPH_WIDTH + bit
                if x < width and img.getpixel((x, y)) >= THRESHOLD:
                    byte |= 1 << (GLYPH_WIDTH - 1 - bit)
            row.append(byte)
        rows.append(row)
    return rows


def render_rows(font, ch, width, height, x_offset, y_offset, warn=None):
    """Rasterise one character into `height` rows of `width // 8` bytes each."""
    from PIL import Image, ImageDraw

    ss = SUPERSAMPLE
    img = Image.new("L", (width * ss, height * ss), 0)
    draw = ImageDraw.Draw(img)
    draw.text((x_offset * ss, y_offset * ss), ch, font=font, fill=255)
    img = img.resize((width, height), Image.LANCZOS)

    if warn is not None and not ch.isspace() and not img.getbbox():
        warn("glyph for %r rasterised to nothing (missing from font?)" % ch)

    return pack_rows(img, width, height)


def render_centered(font_path, size, ch, width, height, stroke=0, index=0,
                    warn=None, baseline=None):
    """Rasterise one character into a width x height cell.

    Horizontally the ink box is centred, because proportional latin glyphs vary
    in width and drawing them from the cell's left edge would clip the wider
    ones.

    Vertically the glyph either shares an explicit `baseline` (in final pixels)
    or is centred on its own ink box. Sharing one baseline is what keeps a run
    of latin, and latin mixed with CJK, sitting on a single line: centring every
    glyph on its own ink box instead makes g/p/q/y sink and b/d/f/h/k/l rise by
    whatever their ascender and descender happen to be.

    The glyph is drawn in the supersampled coordinate system, so both the font
    and the canvas are scaled by SUPERSAMPLE and the result is shrunk back
    down; that is why the point size is multiplied here. `stroke` thickens the
    glyph by outlining it, in final (not supersampled) pixels.
    """
    from PIL import Image, ImageChops, ImageDraw, ImageFont

    ss = SUPERSAMPLE
    img = Image.new("L", (width * ss, height * ss), 0)
    if not ch.isspace():
        font = ImageFont.truetype(font_path, size=size * ss, index=index)
        draw = ImageDraw.Draw(img)
        left, top, right, bottom = font.getbbox(ch)
        if baseline is None:
            x = (width * ss - (right - left)) / 2.0 - left
            y = (height * ss - (bottom - top)) / 2.0 - top
            shared = False
        else:
            # Monospace ("terminal") layout: the glyph starts at the cell's left
            # edge and the face's own side bearings space it, so every cell
            # advances by exactly its width. Centring each glyph on its own ink
            # box would instead make the columns jitter around the 2:1 grid that
            # the wide CJK cells rely on.
            x = 0.0
            y = baseline * ss - font.getmetrics()[0]
            shared = True
        draw.text((x, y), ch, font=font, fill=255,
                  stroke_width=stroke * ss, stroke_fill=255)
        # A stroke grows the ink outwards, so re-centre horizontally on what was
        # actually drawn; a vertical nudge would undo the shared baseline. In
        # the shared (monospace) case the left edge is already authoritative.
        box = img.getbbox()
        if box is not None and not shared:
            dx = int(round(width * ss / 2.0 - (box[0] + box[2]) / 2.0))
            dy = int(round(height * ss / 2.0 - (box[1] + box[3]) / 2.0))
            if dx or dy:
                img = ImageChops.offset(img, dx, dy)
    img = img.resize((width, height), Image.LANCZOS)

    if warn is not None and not ch.isspace() and not img.getbbox():
        warn("glyph for %r rasterised to nothing (missing from font?)" % ch)

    return pack_rows(img, width, height)


def fit_ascii_size(font_path, cell_w, cell_h, stroke=0, index=0, margin=2):
    """Largest point size at which the widest printable ASCII char fits."""
    from PIL import ImageFont

    limit_w = cell_w - margin - 2 * stroke
    limit_h = cell_h - margin
    best = 1
    for size in range(1, cell_h + 8):
        font = ImageFont.truetype(font_path, size=size, index=index)
        widest = max(font.getlength(c) for c in ASCII_CHARS if c != " ")
        if widest + 2 * stroke > limit_w or size > limit_h:
            break
        best = size
    return best


def pack_bitmap(rows):
    return bytes(byte for row in rows for byte in row)


def emit_skip(out, count):
    """Advance the parser's code point cursor by `count`."""
    while count > 0:
        if count <= 0xFF:
            out.append(GIBT_SKIP1)
            out.append(count)
            count = 0
        else:
            chunk = min(count, 0xFFFF)
            out.append(GIBT_SKIP2)
            out += struct.pack("<H", chunk)
            count -= chunk


def split_runs(entries, cell):
    """Split sorted (codepoint, bitmap) entries into contiguous code point runs.

    A GLYPHS block always describes `Count` *consecutive* code points: the
    parser matches against CharCurrent + Index, not against the code point
    stored in the block. CJK code points are hundreds apart, so each
    contiguous run needs its own block, with a SKIP bridging the gaps.
    """
    runs = []
    seg = []
    for entry in entries:
        if seg and entry[0] != seg[-1][0] + 1:
            runs.append((cell, seg))
            seg = []
        seg.append(entry)
    if seg:
        runs.append((cell, seg))
    return runs


def build_package(name, scale, cjk, font_path, x_offset, y_offset,
                  with_ascii=True, tracking=0, ascii_width=GLYPH_WIDTH,
                  ascii_stroke=0, ascii_font=None, ascii_index=0, warn=None,
                  ascii_chars=None, cjk_size=None, cjk_index=0,
                  cell_height=None, cjk_width=None):
    """Return (blob, stats dict).

    `cell_height` overrides the 19*scale cell height (and thus the line
    height) without touching the cell *widths*; `cjk_width` overrides the
    2*8*scale CJK advance. Both exist so a package can be a "half step" between
    the integer scales -- e.g. a 30px line out of the scale-2 widths.

    `cjk_size` is the CJK em size in final pixels; it defaults to the cell
    height. Making it smaller than the cell leaves room below the shared
    baseline for latin descenders, which sit on the CJK ascent and would
    otherwise be clipped by the bottom of the cell.
    """
    from PIL import ImageFont

    if warn is None:
        warn = lambda msg: print("warning: " + msg, file=sys.stderr)

    cell_h = cell_height or (GLYPH_HEIGHT * scale)
    # Latin cells are allowed to be wider than GLYPH_WIDTH: a proportional face
    # rendered at cell_h is far wider than 8 * scale and gets clipped.
    ascii_w = ascii_width * scale
    # Tracking widens the CJK cell without changing the glyph, so AdvanceX
    # grows and the glyphs sit further apart. The glyph is centred inside the
    # widened cell, leaving tracking/2 of padding on each side.
    cjk_w = cjk_width or (GLYPH_WIDTH * 2 * scale + tracking)
    cjk_x = x_offset + tracking // 2

    # Everything is rasterised at the supersampled size and shrunk back down.
    # The CJK face may be drawn at less than the cell height so latin
    # descenders, which hang below the shared baseline, stay inside the cell.
    font = ImageFont.truetype(font_path,
                              size=(cjk_size or cell_h) * SUPERSAMPLE,
                              index=cjk_index)

    # Group characters by the cell they need, so each GLYPHS block is a run of
    # consecutive code points sharing one cell.
    runs = []  # list of (cell, [(codepoint, bitmap_bytes)])
    if with_ascii:
        ascii_path = ascii_font or font_path
        ascii_size = fit_ascii_size(ascii_path, ascii_w, cell_h,
                                    stroke=ascii_stroke, index=ascii_index)
        # Put the latin glyphs on the same baseline the CJK face draws on, so a
        # row mixing the two scripts does not visibly drift.
        baseline = y_offset + font.getmetrics()[0] / float(SUPERSAMPLE)
        # ASCII_CHARS by default; a caller may pass a subset to keep a large
        # package (wide latin cells) from ballooning.
        ascii_set = (ASCII_CHARS if ascii_chars is None
                     else list(dict.fromkeys(ascii_chars)))
        ascii_entries = [
            (ord(c), pack_bitmap(render_centered(ascii_path, ascii_size, c,
                                                 ascii_w, cell_h,
                                                 stroke=ascii_stroke,
                                                 index=ascii_index, warn=warn,
                                                 baseline=baseline)))
            for c in ascii_set
        ]
        ascii_entries.sort()
        runs.extend(split_runs(ascii_entries, (ascii_w, cell_h, 0, 0, ascii_w)))

    seen = set()
    cjk_entries = []
    for c in cjk:
        if c in seen:
            continue
        seen.add(c)
        cjk_entries.append(
            (ord(c), pack_bitmap(render_rows(font, c, cjk_w, cell_h,
                                             cjk_x, y_offset, warn)))
        )
    cjk_entries.sort()
    runs.extend(split_runs(cjk_entries, (cjk_w, cell_h, 0, 0, cjk_w)))

    runs.sort(key=lambda r: r[1][0][0])

    # ---- header -----------------------------------------------------------
    family = name + "\x00"
    hdr_size = FONT_PKG_HDR_FIXED + 2 * len(family)
    default_cell = (ascii_w if with_ascii else cjk_w, cell_h, 0, 0,
                    ascii_w if with_ascii else cjk_w)

    # ---- glyph block stream ----------------------------------------------
    stream = bytearray()
    current = 1  # the parser starts counting at U+0001
    for cell, entries in runs:
        first = entries[0][0]
        if first < current:
            raise SystemExit(
                "code points out of order: U+%04X already consumed" % first)
        emit_skip(stream, first - current)
        current = first

        width, height, ox, oy, adv = cell
        stream.append(GIBT_GLYPHS)
        stream += struct.pack("<HHhhh", width, height, ox, oy, adv)
        stream += struct.pack("<H", len(entries))
        for _, bitmap in entries:
            stream += bitmap
        current += len(entries)
    stream.append(GIBT_END)

    total = hdr_size + len(stream)

    blob = bytearray()
    blob += struct.pack("<I", (PACKAGE_FONTS << 24) | (total & 0xFFFFFF))
    blob += struct.pack("<I", hdr_size)
    blob += struct.pack("<I", hdr_size)  # GlyphBlockOffset, unused by the parser
    blob += struct.pack("<HHhhh", *default_cell)
    # UefiInternalFormRepresentation.h wraps these structs in #pragma pack(1),
    # so there is NO alignment padding: FontStyle follows Cell directly at
    # offset 22 and FontFamily at 26.
    blob += struct.pack("<I", 0)  # FontStyle @22
    blob += family.encode("utf-16-le")
    assert len(blob) == hdr_size, (len(blob), hdr_size)
    blob += stream
    assert len(blob) == total, (len(blob), total)

    stats = {
        "name": name,
        "scale": scale,
        "cell": (ascii_w, cell_h),
        "cjk_cell": (cjk_w, cell_h),
        "runs": len(runs),
        "ascii": sum(len(e) for c, e in runs if c[0] == ascii_w) if with_ascii else 0,
        "cjk": len(cjk_entries),
        "header": hdr_size,
        "stream": len(stream),
        "total": total,
    }
    return blob, stats


def parse_blob(blob):
    """Walk the blob back out, mirroring FindGlyphBlock()."""
    length = struct.unpack_from("<I", blob, 0)[0] & 0xFFFFFF
    ptype = blob[3]
    hdr_size = struct.unpack_from("<I", blob, 4)[0]
    cell = struct.unpack_from("<HHhhh", blob, 12)
    style = struct.unpack_from("<I", blob, 22)[0]
    name = blob[26:hdr_size].decode("utf-16-le").rstrip("\x00")

    blocks = []
    off = hdr_size
    current = 1
    while blob[off] != GIBT_END:
        btype = blob[off]
        if btype == GIBT_GLYPHS:
            w, h, ox, oy, adv = struct.unpack_from("<HHhhh", blob, off + 1)
            count = struct.unpack_from("<H", blob, off + 11)[0]
            per = ((w + 7) // 8) * h
            bitmap = blob[off + GIBT_GLYPHS_DATA_OFFSET:
                          off + GIBT_GLYPHS_DATA_OFFSET + count * per]
            blocks.append((current, (w, h, ox, oy, adv), count, bitmap))
            off += GIBT_GLYPHS_DATA_OFFSET + count * per
            current += count
        elif btype == GIBT_SKIP1:
            current += blob[off + 1]
            off += GIBT_SKIP1_SIZE
        elif btype == GIBT_SKIP2:
            current += struct.unpack_from("<H", blob, off + 1)[0]
            off += GIBT_SKIP2_SIZE
        else:
            raise SystemExit("unknown block 0x%02X at %d" % (btype, off))

    return {
        "length": length, "type": ptype, "name": name, "style": style,
        "cell": cell, "hdr_size": hdr_size, "blocks": blocks,
        "end_offset": off + 1,  # one past the GIBT_END byte
    }


def preview(blob, chars):
    info = parse_blob(blob)
    wanted = {ord(c) for c in chars}
    for start, cell, count, bitmap in info["blocks"]:
        w, h, ox, oy, adv = cell
        per = ((w + 7) // 8) * h
        for i in range(count):
            cp = start + i
            if cp not in wanted:
                continue
            print("  %r U+%04X cell=%dx%d adv=%d" % (chr(cp), cp, w, h, adv))
            glyph = bitmap[i * per:(i + 1) * per]
            for y in range(h):
                if h > 40 and y % 2:
                    continue  # halve tall glyphs so they still fit a terminal
                line = ""
                for x in range(w):
                    byte = glyph[y * ((w + 7) // 8) + x // 8]
                    line += "#" if byte & (1 << (7 - (x % 8))) else "."
                print("    " + line)


def emit_header(blob, stats, path, array_name, prefix, macro):
    lines = [
        "/*",
        " * Generated by QcomModulePkg/Tools/gen_hiifont.py. Do not edit.",
        " *",
        " * EFI_HII_PACKAGE_FONTS blob: %d ASCII + %d CJK glyphs at scale %d"
        % (stats["ascii"], stats["cjk"], stats["scale"]),
        " * (latin %dx%d, CJK %dx%d), registered as font family \"%s\"."
        % (stats["cell"][0], stats["cell"][1],
           stats["cjk_cell"][0], stats["cjk_cell"][1], stats["name"]),
        " *",
        " * Select it with FontInfo.FontName = L\"%s\" and" % stats["name"],
        " * FontInfoMask = EFI_FONT_INFO_ANY_STYLE, which is the",
        " * IsFontInfoExisted() branch that compares FontName and FontSize. The name",
        " * is not \"sysdefault\", so the SimpleFont fallback is bypassed.",
        " */",
        "#ifndef %s_PACKAGE_H_" % prefix,
        "#define %s_PACKAGE_H_" % prefix,
        "",
        "#define %s  %d" % (macro, len(blob)),
        "#define %s_NAME         L\"%s\"" % (prefix, stats["name"]),
        "#define %s_NAME_BYTES   %d  /* sizeof(%s_NAME) */"
        % (prefix, 2 * (len(stats["name"]) + 1), prefix),
        "#define %s_HEIGHT       %d  /* cell height, = FontInfo.FontSize */"
        % (prefix, stats["cell"][1]),
        "#define %s_ASCII_W      %d  /* latin advance, px */"
        % (prefix, stats["cell"][0]),
        "#define %s_CJK_W        %d  /* CJK advance, px */"
        % (prefix, stats["cjk_cell"][0]),
        "",
        "STATIC CONST UINT8 %s[] = {" % array_name,
    ]
    for i in range(0, len(blob), 12):
        chunk = blob[i:i + 12]
        lines.append("    " + " ".join("0x%02x," % b for b in chunk))
    lines += ["};", "", "#endif", ""]
    with open(path, "w") as fh:
        fh.write("\n".join(lines))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", default="armdeck4x",
                    help="font family name registered with HII")
    ap.add_argument("--scale", type=int, default=4,
                    help="glyph scale; cell height is 19*scale")
    ap.add_argument("--cjk", default="",
                    help="CJK characters to include")
    ap.add_argument("--font", help="path to a CJK capable font")
    ap.add_argument("--x-offset", type=int, default=0)
    ap.add_argument("--y-offset", type=int, default=0)
    ap.add_argument("--tracking", type=int, default=0,
                    help="extra px between CJK glyphs (widens the cell/AdvanceX)")
    ap.add_argument("--ascii-width", type=int, default=GLYPH_WIDTH,
                    help="latin cell width in units of GLYPH_WIDTH (default %d)"
                    % GLYPH_WIDTH)
    ap.add_argument("--ascii-stroke", type=int, default=0,
                    help="outline width added to latin glyphs, in px")
    ap.add_argument("--ascii-font", default=None,
                    help="separate font for latin (default: same as --font)")
    ap.add_argument("--ascii-font-index", type=int, default=0,
                    help="face index inside --ascii-font collection")
    ap.add_argument("--ascii-chars", default=None,
                    help="latin characters to include (default: all printable)")
    ap.add_argument("--no-ascii", action="store_true",
                    help="omit the latin range (debugging)")
    ap.add_argument("--preview", action="store_true")
    ap.add_argument("--out-header", metavar="PATH")
    ap.add_argument("--array-name", default="mArmdeckFontPkg")
    ap.add_argument("--prefix", default="ARMDECK_FONT",
                    help="macro prefix: NAME/NAME_BYTES/HEIGHT/PACKAGE_SIZE")
    ap.add_argument("--macro", default=None,
                    help="override the package-size macro name")
    args = ap.parse_args()

    if args.scale < 1:
        raise SystemExit("--scale must be >= 1")

    cjk = args.cjk
    if not cjk and not args.no_ascii:
        raise SystemExit("--cjk is empty; pass --cjk, or --no-ascii for a test")

    blob, stats = build_package(
        args.name, args.scale, cjk, pick_font(args.font),
        args.x_offset, args.y_offset, with_ascii=not args.no_ascii,
        tracking=args.tracking, ascii_width=args.ascii_width,
        ascii_stroke=args.ascii_stroke, ascii_font=pick_font(args.ascii_font),
        ascii_index=args.ascii_font_index, ascii_chars=args.ascii_chars,
    )

    print("font family : %s" % stats["name"])
    print("scale       : %d  (latin %dx%d, CJK %dx%d)"
          % (stats["scale"], stats["cell"][0], stats["cell"][1],
             stats["cjk_cell"][0], stats["cjk_cell"][1]))
    print("glyphs      : %d ASCII + %d CJK in %d block(s)"
          % (stats["ascii"], stats["cjk"], stats["runs"]))
    print("sizes       : header %d, glyph stream %d, package %d bytes"
          % (stats["header"], stats["stream"], stats["total"]))

    info = parse_blob(blob)
    assert info["length"] == stats["total"], (info["length"], stats["total"])
    assert info["type"] == PACKAGE_FONTS
    assert info["end_offset"] == stats["total"], (info["end_offset"], stats["total"])
    print("verify      : type 0x%02X, name %r, header %d, end at %d -- ok"
          % (info["type"], info["name"], info["hdr_size"], info["end_offset"]))

    if args.preview:
        preview(blob, cjk or "".join(ASCII_CHARS))
    if args.out_header:
        macro = args.macro or (args.prefix + "_PACKAGE_SIZE")
        emit_header(blob, stats, args.out_header, args.array_name,
                    args.prefix, macro)
        print("wrote       : %s" % args.out_header)


if __name__ == "__main__":
    main()
