#!/usr/bin/env python3
"""Make components/tft/src/ui_fonts.c from the Ubuntu Sans font. Needs Pillow.

Glyphs are 4 bits per pixel and four times as wide as they are drawn, so text
can sit on quarter pixels and is spaced evenly even at these sizes. Heights are
stretched slightly to make lower case letters a whole number of pixels tall.
"""
import sys

from PIL import Image, ImageDraw, ImageFont

BIG = 16  # drawn this much larger, then averaged down
ALL = "".join(map(chr, range(32, 127)))
# name, size, weight, characters, height of an x or a digit in pixels
FONTS = (("small", 9.5, 480, ALL, "x", 5), ("normal", 11, 520, ALL, "x", 6),
         ("bold", 11.5, 680, ALL, "x", 6), ("huge", 32, 640, "0123456789:", "0", 22))


def make(path, name, size, weight, chars, ref, ref_height):
    font = ImageFont.truetype(path, round(size * BIG))
    font.set_variation_by_axes([{b"Weight": weight, b"Width": 100}[axis["name"]] for axis in font.get_variation_axes()])
    box = font.getbbox(ref, anchor="ls")
    stretch = ref_height * BIG / -box[1]
    glyphs, data = [], bytearray()
    for char in map(chr, range(ord(chars[0]), ord(chars[-1]) + 1)):
        left, top, right, bottom = font.getbbox(char, anchor="ls")
        x0, y0 = left * 4 // BIG, int(top * stretch // BIG)
        w = max(0, -(-right * 4 // BIG) - x0)
        h = max(0, int(-(-bottom * stretch // BIG)) - y0)
        advance = round(font.getlength(char) * 4 / BIG)
        offset = len(data)
        if right > left and bottom > top:
            image = Image.new("L", (w * BIG // 4, round(h * BIG / stretch) + 1))
            ImageDraw.Draw(image).text((-x0 * BIG // 4, -y0 * BIG / stretch), char, font=font, fill=255, anchor="ls")
            image = image.transform((w * BIG // 4, h * BIG), Image.AFFINE, (1, 0, 0, 0, 1 / stretch, 0), Image.BILINEAR)
            values = [round(v / 17) for v in image.resize((w, h), Image.BOX).getdata()]
            values += [0] * (len(values) % 2)
            data += bytes(a << 4 | b for a, b in zip(values[::2], values[1::2]))
        else:
            w = h = 0
        glyphs.append((offset, w, h, x0, y0, advance))
    out = [f"static const uint8_t {name}_data[] = {{"]
    out += ["\t" + " ".join(f"0x{b:02x}," for b in data[i:i + 16]) for i in range(0, len(data), 16)]
    out += ["};", f"static const ui_glyph_t {name}_glyphs[] = {{"]
    out += ["\t{%d, %d, %d, %d, %d, %d}," % g for g in glyphs]
    out += ["};", f"const ui_font_t ui_font_{name} = {{{name}_data, {name}_glyphs, {ord(chars[0])}, {ord(chars[-1])}, {ref_height}}};", ""]
    print(name, len(data), "bytes", file=sys.stderr)
    return out


lines = ["/* Made by tools/mkfonts.py, do not edit.", " *",
         " * Glyph shapes from Ubuntu Sans, Copyright Canonical Ltd, under the Ubuntu Font",
         " * Licence 1.0, see UFL.txt. */", '#include "ui.h"', ""]
for spec in FONTS:
    lines += make(sys.argv[1], *spec)
open(sys.argv[2], "w").write("\n".join(lines))
