"""gen_font.py - Sinh font bitmap 8x16 (ASCII 32..126) cho LCD từ DejaVu Sans Mono."""
import sys
from PIL import Image, ImageDraw, ImageFont
F = ImageFont.truetype(sys.argv[1] if len(sys.argv) > 1 else '/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf', 14)
out = ['/* font8x16.h - sinh tự động bởi tools/gen_font.py (DejaVu Sans Mono Bold 14px) */',
       '#ifndef FONT8X16_H', '#define FONT8X16_H', '#include <stdint.h>',
       '/* ký tự 32..126, mỗi ký tự 16 dòng, bit 7 = điểm bên trái */',
       'static const uint8_t font8x16[95][16] = {']
for c in range(32, 127):
    im = Image.new('1', (8, 16), 0)
    d = ImageDraw.Draw(im)
    d.text((0, -1), chr(c), font=F, fill=1)
    rows = []
    for y in range(16):
        v = 0
        for x in range(8):
            if im.getpixel((x, y)):
                v |= 0x80 >> x
        rows.append('0x%02X' % v)
    out.append('\t{%s}, /* %r */' % (','.join(rows), chr(c)))
out += ['};', '#endif', '']
open(sys.argv[2] if len(sys.argv) > 2 else 'font8x16.h', 'w').write('\n'.join(out))
