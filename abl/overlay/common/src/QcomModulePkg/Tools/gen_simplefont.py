#!/usr/bin/env python3
"""Generate an EDK2 Simple Font package carrying the CJK glyphs the ABL menus
need.

Produces an EFI_HII_PACKAGE_SIMPLE_FONTS (0x07) blob and optionally emits it as
a C header so it can be registered at runtime through
EFI_HII_DATABASE_PROTOCOL->NewPackageList().

Why only CJK: HiiDatabaseDxe's GetGlyphBuffer() reads the glyph from an HII
font package first and only falls back to the SimpleFont packages when that
fails. The prebuilt sysfontNx packages already cover ASCII at every screen
scale, so this blob just has to supply the wide glyphs they lack, and latin
text keeps its hand-tuned bitmaps.

On-disk layout (MdePkg/Include/Uefi/UefiInternalFormRepresentation.h, parser in
MdeModulePkg/Universal/HiiDatabaseDxe/Font.c):

    EFI_HII_SIMPLE_FONT_PACKAGE_HDR {   // 8 bytes
        EFI_HII_PACKAGE_HEADER Header;  // UINT32 Length:24, Type:8
        UINT16 NumberOfNarrowGlyphs;
        UINT16 NumberOfWideGlyphs;
    }
    EFI_NARROW_GLYPH NarrowGlyphs[NumberOfNarrowGlyphs];
    EFI_WIDE_GLYPH   WideGlyphs[NumberOfWideGlyphs];

    EFI_NARROW_GLYPH { UINT16 UnicodeWeight; UINT8 Attributes; UINT8 GlyphCol1[19]; }
    EFI_WIDE_GLYPH   { UINT16 UnicodeWeight; UINT8 Attributes;
                       UINT8 GlyphCol1[19]; UINT8 GlyphCol2[19]; UINT8 Pad[3]; }

Glyph bitmaps are row major, one byte per row, EFI_GLYPH_HEIGHT (19) rows, with
bit 7 of each byte the leftmost pixel (Font.c:319). A wide glyph keeps its left
8 columns in GlyphCol1 and the right 8 in GlyphCol2, so a CJK glyph is 16x19.
"""

import argparse
import struct
import sys

GLYPH_HEIGHT = 19
GLYPH_WIDTH = 8
WIDE_WIDTH = GLYPH_WIDTH * 2

PACKAGE_SIMPLE_FONTS = 0x07
PACKAGE_END = 0xDF

# ASCII is generated too when asked, but the default is to rely on sysfontNx.
ASCII_CHARS = [chr(c) for c in range(0x20, 0x7F)]

# "System Info" and friends; enough to prove the CJK path end to end.
DEFAULT_CJK = "系统信息内存"

# Rendering supersample factor: rasterise big, then downsample, so that the
# 1-bit output keeps stroke shapes that a direct 16px raster would smear away.
SUPERSAMPLE = 8

# Downsampled coverage above this (0-255) becomes a lit pixel.
THRESHOLD = 110


def render_glyph(font, ch, width, height, x_offset, y_offset):
    """Rasterise one character into `height` rows of `width // 8` bytes each.

    Bit 7 of each row byte is its leftmost pixel (Font.c:319).
    """
    from PIL import Image, ImageDraw

    ss = SUPERSAMPLE
    img = Image.new("L", (width * ss, height * ss), 0)
    draw = ImageDraw.Draw(img)
    draw.text((x_offset * ss, y_offset * ss), ch, font=font, fill=255)
    img = img.resize((width, height), Image.LANCZOS)

    rows = []
    for y in range(height):
        row = []
        for chunk in range(width // GLYPH_WIDTH):
            byte = 0
            for bit in range(GLYPH_WIDTH):
                x = chunk * GLYPH_WIDTH + bit
                if img.getpixel((x, y)) >= THRESHOLD:
                    byte |= 1 << (GLYPH_WIDTH - 1 - bit)
            row.append(byte)
        rows.append(row)
    return rows


def build_package(font_path, size, cjk, x_offset, y_offset, with_ascii, warn):
    from PIL import ImageFont

    # Fonts are created at the supersampled size so the raster matches the
    # scaled-up canvas.
    font = ImageFont.truetype(font_path, size=size * SUPERSAMPLE)

    narrow = []
    if with_ascii:
        for ch in ASCII_CHARS:
            rows = render_glyph(font, ch, GLYPH_WIDTH, GLYPH_HEIGHT,
                                x_offset, y_offset)
            narrow.append((ord(ch), rows))

    wide = []
    for ch in cjk:
        rows = render_glyph(font, ch, WIDE_WIDTH, GLYPH_HEIGHT, x_offset, y_offset)
        if not any(any(r) for r in rows):
            warn("glyph for %r rasterised to nothing (missing from font?)" % ch)
        wide.append((ord(ch), rows))

    # Header is the 4 byte package header (UINT32 Length:24, Type:8) plus two
    # UINT16 counts.
    header_len = 4 + 2 + 2
    total = header_len + len(narrow) * 22 + len(wide) * 44

    blob = bytearray()
    blob += struct.pack("<I", (PACKAGE_SIMPLE_FONTS << 24) | (total & 0xFFFFFF))
    blob += struct.pack("<HH", len(narrow), len(wide))

    for weight, rows in narrow:
        blob += struct.pack("<HB", weight, 0)
        blob += bytes(r[0] for r in rows)

    for weight, rows in wide:
        blob += struct.pack("<HB", weight, 0)
        blob += bytes(r[0] for r in rows)  # left 8 columns
        blob += bytes(r[1] for r in rows)  # right 8 columns
        blob += b"\x00\x00\x00"            # Pad[3]

    assert len(blob) == total, (len(blob), total)
    return blob, len(narrow), len(wide)


def preview(blob, chars):
    """Dump glyphs as ASCII art so the rasteriser can be eyeballed."""
    header_len = 8
    count_narrow, count_wide = struct.unpack_from("<HH", blob, 4)
    narrow_off = header_len
    wide_off = narrow_off + count_narrow * 22

    def dump(row_bytes):
        for y in range(GLYPH_HEIGHT):
            line = ""
            for byte in row_bytes[y]:
                for bit in range(GLYPH_WIDTH):
                    line += "#" if byte & (1 << (GLYPH_WIDTH - 1 - bit)) else "."
            print("    " + line)

    wanted = {ord(c) for c in chars}
    for i in range(count_narrow):
        off = narrow_off + i * 22
        weight = struct.unpack_from("<H", blob, off)[0]
        if weight in wanted:
            print("  narrow %r (U+%04X)" % (chr(weight), weight))
            dump([blob[off + 3 + y : off + 4 + y] for y in range(GLYPH_HEIGHT)])
    for i in range(count_wide):
        off = wide_off + i * 44
        weight = struct.unpack_from("<H", blob, off)[0]
        if weight in wanted:
            print("  wide %r (U+%04X)" % (chr(weight), weight))
            left = [blob[off + 3 + y : off + 4 + y] for y in range(GLYPH_HEIGHT)]
            right = [
                blob[off + 3 + GLYPH_HEIGHT + y : off + 4 + GLYPH_HEIGHT + y]
                for y in range(GLYPH_HEIGHT)
            ]
            dump([l + r for l, r in zip(left, right)])


def emit_header(blob, path, array_name):
    lines = [
        "/*",
        " * Generated by QcomModulePkg/Tools/gen_simplefont.py. Do not edit.",
        " *",
        " * EFI_HII_PACKAGE_SIMPLE_FONTS blob holding the CJK glyphs the ABL menus",
        " * use. Register it with EFI_HII_DATABASE_PROTOCOL->NewPackageList before",
        " * asking the HII font protocol to draw. ASCII is deliberately absent:",
        " * HiiDatabaseDxe falls back to SimpleFont packages only for characters",
        " * the sysfontNx HII packages do not provide.",
        " */",
        "#ifndef ARMDECK_CJK_FONT_H_",
        "#define ARMDECK_CJK_FONT_H_",
        "",
        "#define ARMDECK_CJK_FONT_PACKAGE_SIZE  %d" % len(blob),
        "",
        "STATIC CONST UINT8 %s[] = {" % array_name,
    ]
    for i in range(0, len(blob), 12):
        chunk = blob[i : i + 12]
        lines.append("    " + " ".join("0x%02x," % b for b in chunk))
    lines += ["};", "", "#endif", ""]
    with open(path, "w") as fh:
        fh.write("\n".join(lines))


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--font", default="/System/Library/Fonts/Hiragino Sans GB.ttc",
                    help="TTF/TTC used to rasterise the glyphs")
    ap.add_argument("--size", type=int, default=16, help="glyph pixel size")
    ap.add_argument("--cjk", default=DEFAULT_CJK,
                    help="characters to include as wide glyphs")
    ap.add_argument("--x-offset", type=int, default=0)
    ap.add_argument("--y-offset", type=int, default=1)
    ap.add_argument("--ascii", action="store_true",
                    help="also embed printable ASCII (off by default)")
    ap.add_argument("--out-bin", help="write the raw package blob here")
    ap.add_argument("--out-header", help="write a C header here")
    ap.add_argument("--array-name", default="mArmdeckCjkFontPkg")
    ap.add_argument("--preview", action="store_true",
                    help="print glyphs as ASCII art and exit")
    ap.add_argument("--preview-ascii", default="A",
                    help="with --ascii, also preview this character")
    args = ap.parse_args()

    def warn(msg):
        print("warning: " + msg, file=sys.stderr)

    blob, n_narrow, n_wide = build_package(
        args.font, args.size, args.cjk, args.x_offset, args.y_offset,
        args.ascii, warn,
    )
    print("package: %d bytes, %d narrow, %d wide glyphs"
          % (len(blob), n_narrow, n_wide), file=sys.stderr)

    if args.preview:
        preview(blob, args.cjk + (args.preview_ascii if args.ascii else ""))
        return

    if args.out_bin:
        with open(args.out_bin, "wb") as fh:
            fh.write(blob)
        print("wrote " + args.out_bin, file=sys.stderr)
    if args.out_header:
        emit_header(blob, args.out_header, args.array_name)
        print("wrote " + args.out_header, file=sys.stderr)


if __name__ == "__main__":
    main()
