#!/usr/bin/env python3
"""
Generate the subset bitmap font used by the lk boot menu.

Why generate one: the fb console only has an 8x16 ascii bitmap font, and mixing
that with a rasterised CJK face looks wrong (one is blocky, the other smooth).
Shipping a whole CJK face is out of the question for a bootloader, and
OpenABL's .oablf faces are vector outlines that would drag a floating point
rasteriser into lk.

So: rasterise every character the menu can draw -- ascii plus the han/full width
characters found in the menu sources -- with one proportional face at a few
sizes, and keep only the ink of each glyph. lk then blends them with
video_blend_glyph(), which gives one consistent look for Chinese and English.

    python3 tools/ayaneo/gen_menu_font.py              # regenerate
    python3 tools/ayaneo/gen_menu_font.py --preview    # + ascii art of a few glyphs
"""
import argparse
import os
import sys

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError:
    sys.exit("python3 -m pip install pillow")

# A clean sans face; the first one that exists wins.
# Linux builds prefer the font bundled with the sibling ABL tree so glyph
# output stays identical across hosts; system CJK fonts are fallbacks.
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))  # repo root
FACES = [
    "/System/Library/Fonts/Hiragino Sans GB.ttc",
    "/System/Library/Fonts/STHeiti Medium.ttc",
    "/System/Library/Fonts/PingFang.ttc",
    "/System/Library/Fonts/Songti.ttc",
    os.path.join(ROOT, "..", "abl", "edk2-abl", "QcomModulePkg",
                 "Tools", "fonts", "Hiragino Sans GB.ttc"),
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
]

# Sizes the menu draws with (px). Keep this in sync with boot_menu_ui.c.
SIZES = [28, 20]

ASCII_FIRST, ASCII_LAST = 0x20, 0x7E
SOURCES = [
    "platform/mt6785/boot_mode_menu.c",
    "platform/mt6785/armdeck_gui.c",
    "platform/mt6785/armdeck_menu_port.c",
    "platform/mt6785/sd_loader.c",
    "platform/mt6785/boot_mode.c",
]
OUT = "platform/mt6785/boot_menu_font.c"


def is_cjk(cp):
    return (0x2E80 <= cp <= 0x9FFF) or (0xFF00 <= cp <= 0xFFEF) or (0x3000 <= cp <= 0x303F)


def collect_chars():
    chars = set(chr(c) for c in range(ASCII_FIRST, ASCII_LAST + 1))
    for rel in SOURCES:
        with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
            for ch in f.read():
                if is_cjk(ord(ch)):
                    chars.add(ch)
    return sorted(chars, key=ord)


def pick_face():
    for face in FACES:
        if os.path.exists(face):
            return face
    sys.exit("no CJK face found; edit FACES in this script")


def render_glyph(font, size, ch):
    """Return (ink image, x offset, y offset) relative to the pen's baseline."""
    m = size * 2
    img = Image.new("L", (m * 4, m * 4), 0)
    ImageDraw.Draw(img).text((m, m * 2), ch, font=font, fill=255, anchor="ls")
    bbox = img.getbbox()
    if bbox is None:
        return None, 0, 0
    x0, y0, _, _ = bbox
    return img.crop(bbox), x0 - m, y0 - m * 2


def ascii_preview(ch, img):
    print("  %s  U+%04X  %dx%d" % (ch, ord(ch), img.width, img.height))
    for y in range(img.height):
        row = ""
        for x in range(img.width):
            v = img.getpixel((x, y))
            row += " " if v == 0 else (".:-=+*#%@"[min(8, v * 9 // 256)])
        print("    |" + row + "|")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preview", action="store_true")
    args = ap.parse_args()

    face = pick_face()
    chars = collect_chars()
    han = [c for c in chars if is_cjk(ord(c))]
    print("face:   %s" % os.path.basename(face))
    print("glyphs: %d (%d ascii + %d han)" % (len(chars), len(chars) - len(han), len(han)))

    sets = []
    for size in SIZES:
        font = ImageFont.truetype(face, size)
        ascent, descent = font.getmetrics()
        glyphs = []
        data = bytearray()
        for ch in chars:
            ink, xo, yo = render_glyph(font, size, ch)
            adv = int(round(font.getlength(ch)))
            off = len(data)
            w = h = 0
            if ink is not None:
                w, h = ink.size
                data.extend(ink.tobytes())
            glyphs.append(dict(cp=ord(ch), ch=ch, adv=adv, xo=xo, yo=yo,
                               w=w, h=h, off=off))
        sets.append(dict(px=size, ascent=ascent, descent=descent,
                         glyphs=glyphs, data=bytes(data)))
        print("  %d px: ascent=%d descent=%d, %d bytes of ink"
              % (size, ascent, descent, len(data)))

    if args.preview:
        g = sets[0]["glyphs"]
        want = ["A", "g"] + han[:2]
        for ch in want:
            rec = g[[x["ch"] for x in g].index(ch)]
            if rec["w"] == 0:
                continue
            print("\npreview %s (size %d):" % (ch, sets[0]["px"]))
            img = Image.frombytes("L", (rec["w"], rec["h"]),
                                  sets[0]["data"][rec["off"]:rec["off"] + rec["w"] * rec["h"]])
            ascii_preview(ch, img)

    out = os.path.join(ROOT, OUT)
    with open(out, "w", encoding="utf-8") as f:
        f.write("""/*
 * Generated by tools/ayaneo/gen_menu_font.py -- do not edit.
 *
 * Subset bitmap font for the boot menu: printable ascii plus the han/full width
 * characters that appear in the menu sources, rasterised from %s at %s px with
 * 8 bit coverage. Per glyph the advance, the ink box and its offset from the
 * pen's baseline are stored, so lk lays out proportional text and blends the
 * ink with video_blend_glyph().
 */
#include <string.h>
#include <boot_menu_font.h>

""" % (os.path.basename(face), " / ".join(str(s) for s in SIZES)))

        for s in sets:
            px = s["px"]
            f.write("/* ---- %d px ---- */\n" % px)
            f.write("static const unsigned char bm_bits_%d[] = {\n" % px)
            data = s["data"]
            for i in range(0, len(data), 16):
                f.write("\t" + " ".join("0x%02x," % b for b in data[i:i + 16]) + "\n")
            f.write("};\n\n")
            f.write("static const struct bm_glyph bm_glyphs_%d[] = {\n" % px)
            for g in s["glyphs"]:
                f.write("\t{ 0x%04x, %3d, %3d, %4d, %4d, %3d, %3d }, /* %s */\n"
                        % (g["cp"], g["w"], g["h"], g["xo"], g["yo"],
                           g["adv"], g["off"], g["ch"] if g["ch"] != " " else "space"))
            f.write("};\n\n")

        f.write("static const struct bm_font bm_fonts[] = {\n")
        for s in sets:
            px = s["px"]
            f.write("\t{ %d, %d, %d, bm_bits_%d, bm_glyphs_%d, %d },\n"
                    % (px, s["ascent"], s["descent"], px, px, len(s["glyphs"])))
        f.write("};\n\n")
        f.write("""/* Nearest available size (the menu only asks for the sizes above). */
const struct bm_font *bm_font_pick(int px)
{
	const struct bm_font *f = &bm_fonts[0];
	int i, d, b;

	for (i = 1; i < (int)(sizeof(bm_fonts) / sizeof(bm_fonts[0])); i++) {
		d = bm_fonts[i].px - px;
		b = f->px - px;
		if (d < 0)
			d = -d;
		if (b < 0)
			b = -b;
		if (d < b)
			f = &bm_fonts[i];
	}
	return f;
}

/* Binary search; NULL when the character was not built into this font. */
const struct bm_glyph *bm_font_glyph(const struct bm_font *f, unsigned int cp,
				     const unsigned char **bits)
{
	int lo = 0, hi = f->count - 1;

	while (lo <= hi) {
		int mid = (lo + hi) / 2;

		if (f->glyphs[mid].cp == cp) {
			if (bits)
				*bits = f->data + f->glyphs[mid].off;
			return &f->glyphs[mid];
		}
		if (f->glyphs[mid].cp < cp)
			lo = mid + 1;
		else
			hi = mid - 1;
	}
	if (bits)
		*bits = NULL;
	return NULL;
}
""")
    print("wrote %s (%d bytes)" % (OUT, os.path.getsize(out)))


if __name__ == "__main__":
    main()
