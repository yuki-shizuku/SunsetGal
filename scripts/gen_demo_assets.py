# gen_demo_assets.py — generate SunsetGal demo assets as PNGs using only the
# Python standard library (hand-rolled PNG encoder: zlib + struct).
#
# Usage:  python gen_demo_assets.py [output_dir]
# Output: <out>/assets/bg/sunset.png, assets/character/mei.png,
#         assets/ui/dialogue_box.png

import math
import os
import struct
import sys
import wave
import zlib

# ---------------------------------------------------------------------------
# Minimal PNG encoder (RGBA8, filter 0 per row)
# ---------------------------------------------------------------------------
def write_png(path, w, h, get_pixel):
    rows = []
    for y in range(h):
        row = bytearray()
        for x in range(w):
            r, g, b, a = get_pixel(x, y)
            row += bytes((r, g, b, a))
        rows.append(b"\x00" + bytes(row))  # filter type 0
    raw = b"".join(rows)

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)  # 8-bit RGBA
    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", ihdr) +
           chunk(b"IDAT", zlib.compress(raw, 9)) +
           chunk(b"IEND", b""))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(png)

# ---------------------------------------------------------------------------
# Canvas helpers
# ---------------------------------------------------------------------------
class Canvas:
    def __init__(self, w, h, bg=(0, 0, 0, 0)):
        self.w, self.h = w, h
        self.px = [[bg] * w for _ in range(h)]

    def set(self, x, y, c):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y][x] = c

    def get(self, x, y):
        if 0 <= x < self.w and 0 <= y < self.h:
            return self.px[y][x]
        return (0, 0, 0, 0)

    def blend(self, x, y, c):
        """Alpha-over composite (straight alpha)."""
        if not (0 <= x < self.w and 0 <= y < self.h):
            return
        r, g, b, a = c
        if a == 0:
            return
        br, bg, bb, ba = self.px[y][x]
        out_a = a + ba * (255 - a) / 255.0
        if out_a <= 0:
            self.px[y][x] = (0, 0, 0, 0)
            return
        out_r = (r * a + br * ba * (255 - a) / 255.0) / out_a
        out_g = (g * a + bg * ba * (255 - a) / 255.0) / out_a
        out_b = (b * a + bb * ba * (255 - a) / 255.0) / out_a
        self.px[y][x] = (int(out_r), int(out_g), int(out_b), int(out_a))

    def fill_ellipse(self, cx, cy, rx, ry, c, rot=0.0):
        cos_t, sin_t = math.cos(rot), math.sin(rot)
        for y in range(int(cy - ry) - 1, int(cy + ry) + 2):
            for x in range(int(cx - rx) - 1, int(cx + rx) + 2):
                dx, dy = x - cx, y - cy
                lx = dx * cos_t + dy * sin_t
                ly = -dx * sin_t + dy * cos_t
                if (lx / rx) ** 2 + (ly / ry) ** 2 <= 1.0:
                    self.blend(x, y, c)

    def fill_rect(self, x0, y0, x1, y1, c):
        for y in range(y0, y1):
            for x in range(x0, x1):
                self.blend(x, y, c)

    def fill_triangle(self, p0, p1, p2, c):
        xs = sorted((p0[0], p1[0], p2[0]))
        ys = sorted((p0[1], p1[1], p2[1]))
        for y in range(ys[0], ys[2] + 1):
            for x in range(xs[0], xs[2] + 1):
                if point_in_tri(x, y, p0, p1, p2):
                    self.blend(x, y, c)

def point_in_tri(x, y, a, b, c):
    def sign(p, q, r):
        return (p[0] - r[0]) * (q[1] - r[1]) - (q[0] - r[0]) * (p[1] - r[1])
    d1 = sign((x, y), a, b)
    d2 = sign((x, y), b, c)
    d3 = sign((x, y), c, a)
    has_neg = d1 < 0 or d2 < 0 or d3 < 0
    has_pos = d1 > 0 or d2 > 0 or d3 > 0
    return not (has_neg and has_pos)

# ---------------------------------------------------------------------------
# 1. Background: sunset gradient + sun + distant ridge (1280x720)
# ---------------------------------------------------------------------------
def gen_bg(path):
    W, H = 1280, 720
    def px(x, y):
        t = y / H
        # sky: deep violet -> warm orange -> dusk purple
        r = int((70 + 180 * (1 - t)) * (1 - t * 0.4))
        g = int((30 + 120 * (1 - t * t)))
        b = int((110 + 110 * (1 - t)))
        r, g, b = max(0, min(255, r)), max(0, min(255, g)), max(0, min(255, b))
        c = (r, g, b, 255)
        # sun disc
        dx, dy = x - W // 2, y - H // 3
        if dx * dx + dy * dy <= 78 * 78:
            c = (255, 226, 150, 255)
        elif dx * dx + dy * dy <= 88 * 88:
            c = (255, 190, 110, 110)  # soft halo
        # distant ridge
        if y >= H * 2 // 3:
            c = (46, 22, 66, 255)
        if y >= H * 3 // 4:
            c = (30, 14, 48, 255)
        return c
    write_png(path, W, H, px)
    print("wrote", path)

# ---------------------------------------------------------------------------
# 2. Character: simple girl sprite, transparent background (500x900)
# ---------------------------------------------------------------------------
def gen_mei(path):
    W, H = 500, 900
    cv = Canvas(W, H)
    skin = (255, 224, 205, 255)
    hair = (94, 60, 112, 255)
    hair_dk = (70, 44, 88, 255)
    eye = (70, 50, 90, 255)
    dress = (190, 120, 210, 255)
    dress_dk = (150, 90, 180, 255)
    blush = (255, 170, 170, 120)

    # back hair (large mass behind head)
    cv.fill_ellipse(250, 230, 120, 150, hair)
    # neck
    cv.fill_rect(222, 320, 278, 370, skin)
    # face
    cv.fill_ellipse(250, 220, 82, 100, skin)
    # bangs
    cv.fill_ellipse(250, 150, 86, 70, hair)
    cv.fill_rect(164, 170, 336, 195, hair)
    # side hair strands
    cv.fill_ellipse(160, 260, 40, 110, hair)
    cv.fill_ellipse(340, 260, 40, 110, hair)
    # eyes
    cv.fill_ellipse(214, 225, 14, 18, eye)
    cv.fill_ellipse(286, 225, 14, 18, eye)
    cv.fill_ellipse(217, 220, 4, 5, (255, 255, 255, 255))
    cv.fill_ellipse(289, 220, 4, 5, (255, 255, 255, 255))
    # blush + mouth
    cv.fill_ellipse(205, 262, 16, 7, blush)
    cv.fill_ellipse(295, 262, 16, 7, blush)
    cv.fill_ellipse(250, 278, 10, 5, (190, 90, 110, 255))
    # torso (dress)
    cv.fill_ellipse(250, 420, 85, 90, dress)
    cv.fill_rect(165, 420, 335, 520, dress)
    cv.fill_ellipse(250, 530, 130, 60, dress)
    # collar / ribbon
    cv.fill_ellipse(250, 372, 26, 16, (255, 120, 160, 255))
    cv.fill_triangle((230, 360), (250, 400), (270, 360), (255, 120, 160, 255))
    # sleeves + hands
    cv.fill_ellipse(158, 400, 34, 60, dress_dk)
    cv.fill_ellipse(342, 400, 34, 60, dress_dk)
    cv.fill_ellipse(150, 450, 20, 22, skin)
    cv.fill_ellipse(350, 450, 20, 22, skin)
    # skirt pleats
    cv.fill_triangle((140, 500), (250, 610), (180, 620), dress_dk)
    cv.fill_triangle((360, 500), (250, 610), (320, 620), dress_dk)

    def px(x, y):
        return cv.get(x, y)
    write_png(path, W, H, px)
    print("wrote", path)

# ---------------------------------------------------------------------------
# 3. Dialogue box: rounded translucent panel (320x180, corner 24)
# ---------------------------------------------------------------------------
def gen_dialogue_box(path):
    W, H, R = 320, 180, 24
    cv = Canvas(W, H)
    def in_round_rect(x, y):
        if R <= x < W - R or R <= y < H - R:
            return True
        corners = [(R, R), (W - R - 1, R), (R, H - R - 1), (W - R - 1, H - R - 1)]
        for cx, cy in corners:
            if (x - cx) ** 2 + (y - cy) ** 2 <= R * R:
                return True
        return False
    for y in range(H):
        for x in range(W):
            if not in_round_rect(x, y):
                continue
            if y == 0 or x == 0 or y == H - 1 or x == W - 1:
                cv.set(x, y, (130, 110, 180, 110))  # subtle border
            else:
                cv.set(x, y, (22, 20, 36, 225))     # translucent dark fill
    def px(x, y):
        return cv.get(x, y)
    write_png(path, W, H, px)
    print("wrote", path)

# ---------------------------------------------------------------------------
# 4. BGM: a short looping melody (16-bit PCM WAV, 22050 Hz mono)
# ---------------------------------------------------------------------------
def gen_bgm(path):
    RATE = 22050
    # gentle loop: C-E-G-C' arpeggio with a sine + soft octave overtone
    notes = [261.63, 329.63, 392.00, 523.25, 392.00, 329.63]
    dur = 0.55
    frames = bytearray()
    for freq in notes:
        n = int(RATE * dur)
        for i in range(n):
            t = i / RATE
            amp = 0.35 * (1.0 - i / n)  # fade-out per note
            v = math.sin(2 * math.pi * freq * t) * amp
            v += 0.10 * math.sin(2 * math.pi * freq * 2 * t) * amp
            sample = int(max(-1.0, min(1.0, v)) * 32000)
            frames += struct.pack("<h", sample)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(bytes(frames))
    print("wrote", path)

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "..\\SunsetGal-code_example"
    assets = os.path.join(out, "assets")
    gen_bg(os.path.join(assets, "bg", "sunset.png"))
    gen_mei(os.path.join(assets, "character", "mei.png"))
    gen_dialogue_box(os.path.join(assets, "ui", "dialogue_box.png"))
    gen_bgm(os.path.join(assets, "audio", "bgm", "theme.wav"))
    print("done.")

if __name__ == "__main__":
    main()
