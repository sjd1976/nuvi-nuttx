#!/usr/bin/env python3
"""Spare bytes of a flash page the way the nuvi 350's boot block expects them in the main software (region 0x0e).

  0..2   page number in the chip (block * 64 + page)
  3      1
  4..19  one parity bit for every 16 bytes of the page, first group = bit 0 of byte 4
  60..63 Hamming code over the 2048 data bytes and spare bytes 0..59: XOR of the positions of all set bits, bit 0 = parity
Checked against 72 pages of a unit."""
import struct

PAGE, SPARE = 2048, 64
PARITY = [bin(b).count("1") & 1 for b in range(256)]


def _bits(b):
    x = 0
    for i in range(8):
        if b >> i & 1:
            x ^= i << 1
    return x | PARITY[b]


BITS = [_bits(b) for b in range(256)]


def hamming(data, spare):
    c = 0
    for base, buf in ((3 << 25, spare), (3 << 26, data)):
        for i, b in enumerate(buf, base):
            c ^= BITS[b]
            if PARITY[b]:
                c ^= i << 4 & 0xFFFFFFFF
    return c ^ bin(c >> 1).count("1") & 1


def spare(row, data):
    assert len(data) == PAGE
    s = bytearray(60)
    s[:4] = struct.pack("<I", row | 1 << 24)
    for g in range(PAGE // 16):
        x = 0
        for b in data[g * 16:g * 16 + 16]:
            x ^= b
        s[4 + g // 8] |= PARITY[x] << g % 8
    return bytes(s) + struct.pack("<I", hamming(data, s))
