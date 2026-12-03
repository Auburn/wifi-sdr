#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# pk48.py: reader for PREFIX.pk48, wsdr_probe stream --raw's lossless packing of the LA words (src/pk48.h,
# README "Recording format"). Decodes with build/libpk48.so (or $WSDR_PK48_LIB) through ctypes, else numpy
# (~1/15 the speed).
#
#   f = Pk48File("captures/x.pk48")
#   w = f.words(0, f.n)          # the LA words, uint64, exactly as shipped
#   a, b = iq(w)                 # complex64 paths A and B (12-bit units)
#
#   python3 tools/pk48.py PREFIX            # banks, size against the words, raw banks, rms per path
#   python3 tools/pk48.py --selftest        # round trip through build/wsdr_probe pack (no hardware)
import ctypes, json, os, subprocess, sys, tempfile
import numpy as np


def load_lib():
    """build/libpk48.so (or $WSDR_PK48_LIB): the C++ decoder, ~10x numpy's speed; None -> numpy."""
    for p in (os.environ.get("WSDR_PK48_LIB"),
              os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "libpk48.so")):
        if p and os.path.exists(p):
            try:
                lib = ctypes.CDLL(p)
            except OSError:
                continue
            f = lib.pk48_decode_banks
            f.restype = ctypes.c_size_t
            f.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_size_t, ctypes.c_void_p]
            return f
    return None


LIB = load_lib()




def _sx12(v):
    v = (v & 0xFFF).astype(np.int32)
    return np.where(v & 0x800, v - 0x1000, v)


def iq(w):
    """Paths A and B of LA words (complex64, 12-bit units); B is only real with dma 4/5."""
    a = (_sx12(w) + 1j * _sx12(w >> np.uint64(12))).astype(np.complex64)
    b = (_sx12(w >> np.uint64(24)) + 1j * _sx12(w >> np.uint64(36))).astype(np.complex64)
    return a, b


class Pk48File:
    """PREFIX.pk48 (src/pk48.h): per bank a u32 header (bit 31 raw, [30:0] payload bytes), then the raw
    words or the packed payload: 4 x n/32 block widths as nibbles, then each block's 32 zigzagged
    12-bit values at that width, LSB first, 4w bytes per block."""
    BLOCK, FIELDS, CHUNK = 32, 4, 32  # (CHUNK: banks decoded per numpy pass)

    def __init__(self, path, bank_samples=8192):
        self.buf = np.memmap(path, dtype=np.uint8, mode="r")
        self.ns = bank_samples
        offs, raw, o = [], [], 0
        hdr = self.buf.size
        while o + 4 <= hdr:
            h = int(self.buf[o]) | int(self.buf[o + 1]) << 8 | int(self.buf[o + 2]) << 16 | int(self.buf[o + 3]) << 24
            ln = h & 0x7FFFFFFF
            if o + 4 + ln > hdr:
                break  # a truncated last bank (an interrupted run) is not read
            offs.append(o + 4)
            raw.append(bool(h >> 31))
            o += 4 + ln
        self.offs, self.raw = np.array(offs, np.int64), np.array(raw, bool)
        self.n = len(offs) * bank_samples
        nb = self.FIELDS * bank_samples // self.BLOCK
        j = np.arange(self.BLOCK, dtype=np.int32)
        self._nb, self._j = nb, j

    def words(self, start, count):
        b0, b1 = start // self.ns, -(-(start + count) // self.ns)
        out = np.empty((b1 - b0, self.ns), np.uint64)
        for c in range(b0, b1, self.CHUNK):
            out[c - b0:min(c + self.CHUNK, b1) - b0] = self._banks(c, min(c + self.CHUNK, b1))
        return out.reshape(-1)[start - b0 * self.ns:start - b0 * self.ns + count]

    def _banks(self, b0, b1):
        if LIB is not None:
            res = np.empty((b1 - b0, self.ns), np.uint64)
            hdr = np.ascontiguousarray(self.offs[b0:b1] - 4)
            if LIB(self.buf.ctypes.data, self.buf.size, hdr.ctypes.data, b1 - b0, self.ns, res.ctypes.data) != b1 - b0:
                raise ValueError("pk48: a malformed bank")
            return res
        ns, nb, B = self.ns, self._nb, self.BLOCK
        res = np.empty((b1 - b0, ns), np.uint64)
        offs, raw = self.offs[b0:b1], self.raw[b0:b1]
        for k in np.nonzero(raw)[0]:
            res[k] = self.buf[offs[k]:offs[k] + 8 * ns].view("<u8")
        pk = np.nonzero(~raw)[0]
        if not len(pk):
            return res
        o = offs[pk]
        lo, hi = int(o[0]), int(o[-1]) + 4 + 8 * ns  # (one slice covering these banks, +4 for the 3-byte reads)
        buf = np.zeros(hi - lo + 4, np.uint8)
        seg = self.buf[lo:min(hi, self.buf.size)]
        buf[:len(seg)] = seg
        o = (o - lo).astype(np.int32)[:, None]
        hdr = buf[o + np.arange(nb // 2, dtype=np.int32)[None, :]]
        w = np.empty((len(pk), nb), np.int32)
        w[:, 0::2], w[:, 1::2] = hdr & 15, hdr >> 4
        start = o + nb // 2 + np.cumsum(4 * w, 1, dtype=np.int32) - 4 * w
        # every byte's 24-bit window, once per byte of the chunk: one gather per value instead of three
        b32 = buf.astype(np.uint32)
        win = b32[:-2] | b32[1:-1] << 8 | b32[2:] << 16
        bit = self._j[None, None, :] * w[:, :, None]
        v = win[start[:, :, None] + (bit >> 3)] >> (bit & 7).astype(np.uint32)
        z = v & ((np.uint32(1) << w.astype(np.uint32)) - np.uint32(1))[:, :, None]
        f = ((z >> 1) ^ (z & 1) * np.uint32(0xFFF)).reshape(len(pk), self.FIELDS, ns).astype(np.uint64)
        res[pk] = f[:, 0] | f[:, 1] << np.uint64(12) | f[:, 2] << np.uint64(24) | f[:, 3] << np.uint64(36)
        return res


def selftest():
    """Noise, the 12-bit extremes, all-zero blocks and a bank with bits [63:48] set (stored raw), packed by
    build/wsdr_probe and read back by both decoders."""
    global LIB
    probe = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "wsdr_probe")
    rng, NS = np.random.default_rng(1), 8192
    f = rng.normal(0, 20, (6, NS, 4)).round().clip(-2048, 2047).astype(np.int64)
    f[1, :100] = rng.choice([-2048, 2047], (100, 4))
    f[2, 32:96] = 0
    w = np.zeros((6, NS), np.uint64)
    for k in range(4):
        w |= (f[..., k] & 0xFFF).astype(np.uint64) << np.uint64(12 * k)
    w[3, 7] |= np.uint64(1) << np.uint64(60)
    with tempfile.TemporaryDirectory() as d:
        w.astype("<u8").tofile(os.path.join(d, "t.u64"))
        out = subprocess.run([probe, "pack", os.path.join(d, "t.u64"), os.path.join(d, "t.pk48")],
                             capture_output=True, text=True, check=True).stdout
        p, ok = Pk48File(os.path.join(d, "t.pk48")), []
        lib = LIB
        for LIB in (lib, None):
            ok.append(np.array_equal(p.words(0, p.n), w.reshape(-1)) and
                      np.array_equal(p.words(NS - 3, 70), w.reshape(-1)[NS - 3:NS + 67]))
        LIB = lib
    good = p.n == 6 * NS and all(ok) and p.raw.tolist() == [0, 0, 0, 1, 0, 0]
    print(f"{'ok  ' if good else 'FAIL'} pk48 round trip: {json.loads(out)['ratio']:.2f}x, "
          f"decoders (libpk48 {'present' if lib else 'absent'}, numpy) {ok}, raw banks {p.raw.nonzero()[0].tolist()}")
    return good


def main():
    if sys.argv[1:] == ["--selftest"]:
        sys.exit(0 if selftest() else 1)
    if len(sys.argv) != 2:
        sys.exit(__doc__ or "usage: pk48.py PREFIX | --selftest")
    prefix = sys.argv[1].removesuffix(".pk48")
    with open(prefix + ".json") as fp:
        m = json.load(fp)
    p = Pk48File(prefix + ".pk48", int(m.get("bank_samples", 8192)))
    rms = np.zeros(2)
    for s in range(0, p.n, 1 << 22):
        a, b = iq(p.words(s, min(1 << 22, p.n - s)))
        rms += [np.sum(np.abs(a) ** 2), np.sum(np.abs(b) ** 2)]
    rms = np.sqrt(rms / max(p.n, 1))
    print(json.dumps({"banks": len(p.offs), "samples": p.n, "bytes": int(p.buf.size),
                      "ratio": round(8 * p.n / max(p.buf.size, 1), 3), "raw_banks": int(p.raw.sum()),
                      "rms_a": round(float(rms[0]), 1), "rms_b": round(float(rms[1]), 1) if m.get("dma") in (4, 5) else None,
                      "decoder": "libpk48" if LIB else "numpy"}))


if __name__ == "__main__":
    main()
