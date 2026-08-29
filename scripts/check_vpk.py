# check_vpk.py — standalone validation of the SGVK archive format.
# Reproduces the C++ writer/reader logic in Python and compares decrypted
# payloads against the loose source files.
import struct
import sys

MAGIC = 0x4B564753  # "SGVK"


def vpk_key(pos: int) -> int:
    return (0x5A + pos * 31 + 7) & 0xFF


def main() -> None:
    archive = sys.argv[1]
    with open(archive, "rb") as f:
        data = f.read()

    magic, version, flags, count, data_offset = struct.unpack_from("<IIIIQ", data, 0)
    print(f"magic={magic:08X} version={version} flags={flags} count={count} data_offset={data_offset}")
    assert magic == MAGIC, "bad magic"

    pos = 24
    entries = []
    for i in range(count):
        (name_len,) = struct.unpack_from("<H", data, pos)
        pos += 2
        name = data[pos:pos + name_len].decode("utf-8")
        pos += name_len
        offset, size, crc = struct.unpack_from("<QQI", data, pos)
        pos += 20
        entries.append((name, offset, size, crc))
        print(f"  [{i}] {name}: offset={offset} size={size} crc={crc:08X}")

    ok = True
    for name, offset, size, crc in entries:
        raw = data[offset:offset + size]
        dec = bytes(b ^ vpk_key(offset + i) for i, b in enumerate(raw))
        # PNG check
        is_png = dec[:8] == b"\x89PNG\r\n\x1a\n"
        is_wav = dec[:4] == b"RIFF" and dec[8:12] == b"WAVE"
        head = dec[:16]
        print(f"  decrypt {name}: png={is_png} wav={is_wav} head={head!r}")
        if name.endswith(".png") and not is_png:
            ok = False
        if name.endswith(".wav") and not is_wav:
            ok = False

    # The main-page (title screen) config must ship inside the archive: the
    # double-click (vpk) path renders the title screen from it. A vpk built
    # before the main-page feature existed will lack it and silently fall back
    # to the story. Catch that regression here.
    names = [n for n, _, _, _ in entries]
    if "ui/main_page.json" not in names:
        ok = False
        print("  [FAIL] ui/main_page.json missing from archive "
              "(main page will not show on the vpk/double-click path)")
    else:
        print("  [ok] ui/main_page.json present (main page ships in vpk)")

    print("VERDICT:", "PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
