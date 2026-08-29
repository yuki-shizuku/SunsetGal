#!/usr/bin/env python3
# Generate sample menu option-button images (rounded-rect, 9-slice friendly).
# Stdlib only: zlib + struct + math.
import zlib, struct, math, os

OUT_DIR = r"D:\项目\SunsetGal-code_example\assets\ui"
os.makedirs(OUT_DIR, exist_ok=True)

def make_png(path, w, h, fill, border, border_color, radius):
    raw = bytearray()
    for y in range(h):
        raw.append(0)  # filter type 0 (None) per row
        for x in range(w):
            cx = min(x, w - 1 - x)
            cy = min(y, h - 1 - y)
            alpha = 255
            if cx < radius and cy < radius:
                d = math.hypot(radius - cx, radius - cy)
                if d > radius:
                    alpha = 0
            if alpha == 0:
                raw += bytes((0, 0, 0, 0))
                continue
            edge = (x < border or x >= w - border or y < border or y >= h - border)
            r, g, b = border_color if edge else fill
            raw += bytes((r, g, b, 255))
    comp = zlib.compress(bytes(raw), 9)

    def chunk(typ, data):
        return struct.pack(">I", len(data)) + typ + data + \
               struct.pack(">I", zlib.crc32(typ + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", comp)
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)
    print("wrote", path)

# normal (unselected): dark translucent purple with a cool border
make_png(os.path.join(OUT_DIR, "menu_btn_normal.png"), 220, 64,
         (40, 38, 62), 3, (150, 140, 190), 16)
# selected: brighter violet with a gold border
make_png(os.path.join(OUT_DIR, "menu_btn_selected.png"), 220, 64,
         (95, 52, 150), 3, (255, 214, 140), 16)
