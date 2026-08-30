#!/usr/bin/env python3
# make_templates.py — regenerate dawn_trio.bin (SGBI) and dawn_trio.xor (SGTP).
# Mirrors the exact wire format implemented in engine/src/script/template_io.cpp
# so the binary / encrypted examples are byte-compatible with sg.apply_template().
import struct, zlib, os

HERE = os.path.dirname(os.path.abspath(__file__))

NAME = "Dawn Trio"
BG = "assets/bg/morning.png"
CHARS = [
    ("alice",  "assets/char/alice.png",  0.20, 1.00, 0.90),
    ("bob",    "assets/char/bob.png",    0.50, 1.00, 0.95),
    ("carol",  "assets/char/carol.png",  0.80, 1.00, 0.90),
]
MUSIC = [
    ("assets/bgm/calm.ogg",   0.80),
    ("assets/bgm/battle.ogg",  0.70),
    ("assets/bgm/tension.ogg", 0.90),
]


def put_u16(b, v):
    b += struct.pack("<H", v)


def put_u32(b, v):
    b += struct.pack("<I", v)


def put_f32(b, v):
    b += struct.pack("<f", v)


def put_str(b, s):
    put_u16(b, len(s))
    b += s.encode("utf-8")


def serialize_binary():
    b = bytearray()
    b += b"SGBI"
    put_u32(b, 1)            # version
    put_str(b, NAME)
    put_str(b, BG)
    put_u32(b, len(CHARS))
    for (name, path, x, y, scale) in CHARS:
        put_str(b, name)
        put_str(b, path)
        put_f32(b, x)
        put_f32(b, y)
        put_f32(b, scale)
    put_u32(b, len(MUSIC))
    for (path, vol) in MUSIC:
        put_str(b, path)
        put_f32(b, vol)
    return bytes(b)


def xor_key(pos):
    return (0x5A + pos * 31 + 7) & 0xFF


def encrypt(raw):
    out = bytearray()
    out += b"SGTP"
    put_u32(out, 1)                 # version
    put_u32(out, zlib.crc32(raw) & 0xFFFFFFFF)
    out += raw
    for i in range(12, len(out)):
        out[i] ^= xor_key(i - 12)
    return bytes(out)


def main():
    raw = serialize_binary()
    with open(os.path.join(HERE, "dawn_trio.bin"), "wb") as f:
        f.write(raw)
    with open(os.path.join(HERE, "dawn_trio.xor"), "wb") as f:
        f.write(encrypt(raw))
    print("wrote dawn_trio.bin (%d bytes) and dawn_trio.xor (%d bytes)" %
          (len(raw), len(encrypt(raw))))


if __name__ == "__main__":
    main()
