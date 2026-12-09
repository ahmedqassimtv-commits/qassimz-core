#!/usr/bin/env python3
"""Forges a 16x16 lossy WebP whose dequantised Y2 coefficients leave int16.

No encoder produces this stream: a real encoder keeps value * quantiser inside
the transform's range. The file is written with a small VP8 boolean encoder
(RFC 6386 section 7.3) and the default coefficient probabilities, read from
webp_vp8_tables.hpp so the script needs nothing else.

usage: forge_webp_overflow.py <webp_vp8_tables.hpp> <out.webp>
"""
import re
import struct
import sys


class BoolEncoder:
    def __init__(self):
        self.out = bytearray()
        self.range = 255
        self.bottom = 0
        self.bit_count = 24

    def _carry(self):
        i = len(self.out) - 1
        while i >= 0 and self.out[i] == 255:
            self.out[i] = 0
            i -= 1
        self.out[i] += 1

    def put(self, prob, bit):
        split = 1 + (((self.range - 1) * prob) >> 8)
        if bit:
            self.bottom += split
            self.range -= split
        else:
            self.range = split
        while self.range < 128:
            self.range <<= 1
            if self.bottom & (1 << 31):
                self._carry()
            self.bottom = (self.bottom << 1) & 0xFFFFFFFF
            self.bit_count -= 1
            if self.bit_count == 0:
                self.out.append(self.bottom >> 24)
                self.bottom &= (1 << 24) - 1
                self.bit_count = 8

    def literal(self, value, bits):
        for i in range(bits - 1, -1, -1):
            self.put(128, (value >> i) & 1)

    def flush(self):
        c = self.bit_count
        v = self.bottom
        if v & (1 << (32 - c)):
            self._carry()
        v = (v << (c & 7)) & 0xFFFFFFFF
        c >>= 3
        while c > 0:
            v = (v << 8) & 0xFFFFFFFF
            c -= 1
        for _ in range(4):
            self.out.append((v >> 24) & 255)
            v = (v << 8) & 0xFFFFFFFF
        return bytes(self.out)


def table(path, name):
    text = open(path).read()
    m = re.search(name + r"\s*=\s*\{(.*?)\};", text, re.S)
    nums = [int(x) for x in re.findall(r"\d+", re.sub(r"//.*", "", m.group(1)))]
    assert len(nums) == 1056, (name, len(nums))
    return nums


BANDS = [0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7]
CAT6 = [254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129]


def main(tables, out_path):
    probs = table(tables, "kDefaultCoeffProbs")
    update = table(tables, "kCoeffUpdateProbs")

    def p(t, band, ctx):
        i = ((t * 8 + band) * 3 + ctx) * 11
        return probs[i:i + 11]

    # First partition: frame header and the one macroblock's modes.
    h = BoolEncoder()
    h.put(128, 0)          # colour space
    h.put(128, 0)          # clamping type
    h.put(128, 0)          # segmentation off
    h.put(128, 0)          # filter type
    h.literal(0, 6)        # loop filter level: off, so only dequantisation is exercised
    h.literal(0, 3)        # sharpness
    h.put(128, 0)          # no loop filter deltas
    h.literal(0, 2)        # one token partition
    h.literal(127, 7)      # base quantiser index: the coarsest
    for _ in range(5):
        h.put(128, 0)      # no quantiser deltas
    h.put(128, 0)          # refresh_entropy_probs
    for u in update:
        h.put(u, 0)        # keep every default coefficient probability
    h.put(128, 0)          # no skip flag: the macroblock always carries tokens
    h.put(145, 1)          # luma mode DC_PRED (not B_PRED), so a Y2 block is coded
    h.put(156, 0)
    h.put(163, 0)
    h.put(142, 0)          # chroma mode DC_PRED
    first = h.flush()

    # Second partition: the tokens.
    t = BoolEncoder()

    def big(n, ctx, value, negative, band_type):
        pr = p(band_type, BANDS[n], ctx)
        t.put(pr[0], 1)    # not end of block
        t.put(pr[1], 1)    # not zero
        t.put(pr[2], 1)    # not one
        t.put(pr[3], 1)    # large token
        t.put(pr[6], 1)    # category 3..6
        t.put(pr[8], 1)    # category 5/6
        t.put(pr[10], 1)   # category 6
        extra = value - 67
        assert 0 <= extra < 2048
        for i in range(10, -1, -1):
            t.put(CAT6[10 - i], (extra >> i) & 1)
        t.put(128, 1 if negative else 0)

    def eob(n, ctx, band_type):
        t.put(p(band_type, BANDS[n], ctx)[0], 0)

    # Y2 block (type 1): +1500 at the DC position, -2114 at the next one.
    big(0, 0, 1500, False, 1)
    big(1, 2, 2114, True, 1)
    eob(2, 2, 1)
    for _ in range(16):    # sixteen Y blocks, first coefficient is index 1
        eob(1, 0, 0)
    for _ in range(8):     # four U and four V blocks
        eob(0, 0, 2)
    second = t.flush()

    tag = (len(first) << 5) | (1 << 4)  # key frame, version 0, shown
    frame = struct.pack("<I", tag)[:3] + b"\x9d\x01\x2a" + struct.pack("<HH", 16, 16)
    frame += first + second
    pad = b"\x00" if len(frame) & 1 else b""
    chunk = b"VP8 " + struct.pack("<I", len(frame)) + frame + pad
    riff = b"WEBP" + chunk
    open(out_path, "wb").write(b"RIFF" + struct.pack("<I", len(riff)) + riff)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
