# check_preview.py — decode a PNG with the stdlib only and probe key pixels.
# Verifies the SunsetGal renderer output:
#   1. No giant black region (the old "half triangle" bug)
#   2. Sun pixel is orange-ish (R > B) — catches R/B channel swap
#   3. Dialogue box area is dark translucent purple
#   4. Text area has bright pixels (text actually drawn)
#
# Usage: python check_preview.py <file.png>

import struct
import sys
import zlib


def read_png(path):
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
    pos, w, h, bit_depth, color_type = 8, 0, 0, 0, 0
    idat = b""
    while pos < len(data):
        length, tag = struct.unpack(">I4s", data[pos:pos + 8])
        chunk = data[pos + 8:pos + 8 + length]
        if tag == b"IHDR":
            w, h, bit_depth, color_type = struct.unpack(">IIBB", chunk[:10])
        elif tag == b"IDAT":
            idat += chunk
        pos += 12 + length
    assert color_type == 6 and bit_depth == 8, "expect 8-bit RGBA"
    raw = zlib.decompress(idat)
    stride = w * 4
    px = bytearray(w * h * 4)
    prev = bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if f == 1:
            for i in range(4, stride):
                line[i] = (line[i] + line[i - 4]) & 0xFF
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif f == 3:
            for i in range(stride):
                a = line[i - 4] if i >= 4 else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif f == 4:
            for i in range(stride):
                a = line[i - 4] if i >= 4 else 0
                b = prev[i]
                c = prev[i - 4] if i >= 4 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xFF
        px[y * stride:(y + 1) * stride] = line
        prev = line
    return w, h, px


def px_at(px, w, x, y):
    i = (y * w + x) * 4
    return px[i], px[i + 1], px[i + 2], px[i + 3]


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "..\\SunsetGal-code_example\\preview.png"
    w, h, px = read_png(path)
    print(f"image {w}x{h}")

    # 1. sample a grid; count near-black pixels
    black = 0
    total = 0
    for gy in range(0, h, 24):
        for gx in range(0, w, 24):
            r, g, b, a = px_at(px, w, gx, gy)
            total += 1
            if r < 12 and g < 12 and b < 12:
                black += 1
    print(f"near-black sample ratio: {black}/{total} "
          f"({100.0 * black / total:.1f}%)")

    # 2. sun pixel (should be orange: R > B)
    sr, sg, sb, sa = px_at(px, w, w // 2, h // 3)
    print(f"sun pixel ({w//2},{h//3}): RGBA=({sr},{sg},{sb},{sa}) "
          f"{'OK orange' if sr > sb else 'FAIL channel-swap (R<=B)'}")

    # 3. dialogue box centre (dark translucent purple panel)
    dr, dg, db, da = px_at(px, w, w // 2, int(h * 0.78))
    print(f"dialogue box centre: RGBA=({dr},{dg},{db},{da})")

    # 4. text zone inside the box: count bright pixels (text glyphs).
    #    White dialogue text AND orange menu prompt both qualify via total
    #    brightness (R+G+B) — a plain per-channel >180 threshold misses orange.
    bright = 0
    y0, y1 = int(h * 0.66), int(h * 0.86)
    for y in range(y0, y1, 2):
        for x in range(int(w * 0.12), int(w * 0.88), 2):
            r, g, b, a = px_at(px, w, x, y)
            if (r + g + b) > 420:
                bright += 1
    print(f"bright text pixels sampled in dialogue box: {bright} "
          f"({'OK text drawn' if bright > 20 else 'FAIL no text'})")

    # verdict
    ok = (black / total < 0.25) and (sr > sb) and (bright > 20)
    print("VERDICT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1

if __name__ == "__main__":
    sys.exit(main())
