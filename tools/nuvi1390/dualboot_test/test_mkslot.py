#!/usr/bin/env python3
"""Tests of mkslot1390.py with a synthetic image (no vendor firmware needed)."""
import importlib.util, os, struct
HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("mkslot1390", os.path.join(HERE, "..", "mkslot1390.py"))
mk = importlib.util.module_from_spec(spec); spec.loader.exec_module(mk)


def fake(n=70000):
    b = bytearray((i * 7 + (i >> 8)) & 0xFF for i in range(n))
    struct.pack_into("<4I", b, 0, 0xEA000002, 0x60000 + n - 200, 0x60040, 0x60042)
    struct.pack_into("<2H", b, 0x40, 972, 630)
    struct.pack_into("<H", b, n - 200, 0xA55A)
    return bytes(b)


def refused(f, *a):
    try: f(*a)
    except ValueError: return True
    return False


if __name__ == "__main__":
    img = fake(); slot = mk.build(img)
    assert mk.check(slot) == img and len(slot) % 512 == 0
    for o in (0, 8, 16, 20, 100, 508, 512, 600, 512 + len(img) - 1):
        bad = bytearray(slot); bad[o] ^= 1
        assert refused(mk.check, bytes(bad)), o
    assert refused(mk.check, slot[:-512]) and refused(mk.check, slot + bytes(512))
    for o, v in ((0, 0), (4, 0), (4, 0x60000 + len(img)), (8, 0x5FFFE), (8, 0x60042)):
        bad = bytearray(img); struct.pack_into("<I", bad, o, v)
        assert refused(mk.build, bytes(bad)), (o, v)
    assert refused(mk.image_copy_len, bytes(mk.slot_max() + 4))
    l = mk.layout()
    t = b"xx" * 8 + struct.pack("<24I", 0x2B, 0x20, 5, 0x40, 0x65, 0x20, 0x22, 0x20, 0x29, 0x400, 0x2D, 0x20,
                                0x0E, 0x1000, 0x5B, 0x80, 0x10, 0x100, 0x0F, 0x3C0, 0x7F, 0x2000, 0x30, 0)
    assert mk.check_layout(t)[0x0E] == (l["REGION_FIRST"], l["REGION_END"])
    assert refused(mk.check_layout, t.replace(struct.pack("<2I", 0x0E, 0x1000), struct.pack("<2I", 0x0E, 0x800)))
    print("mkslot1390.py: all ok")
