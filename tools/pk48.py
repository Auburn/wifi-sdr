#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""pk48.py: reader for PREFIX.pk48, wsdr_probe stream --raw's lossless packing of the LA words
(src/pk48.h, README "Recording format"). Decodes with build/libpk48.so (or $WSDR_PK48_LIB) through
ctypes, else numpy (~1/15 the speed).

  f = Pk48File("captures/x.pk48")
  w = f.words(0, f.n)          # the LA words, uint64, exactly as shipped
  a, b = iq(w)                 # complex64 paths A and B (12-bit units)

  python3 tools/pk48.py PREFIX            # banks, size against the words, raw banks, rms per path
  python3 tools/pk48.py --selftest        # round trip through build/wsdr_probe pack (no hardware)
"""
import ctypes, json, os, struct, subprocess, sys, tempfile
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from la_analyze import field, sext, unpack

BLOCK, FIELDS, FILE_HEADER = 32, 4, 12


def load_lib():
    """build/libpk48.so (or $WSDR_PK48_LIB): the C++ index and decoder, ~15x numpy's speed; None -> numpy."""
    for p in (os.environ.get("WSDR_PK48_LIB"),
              os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "libpk48.so")):
        if p and os.path.exists(p):
            try:
                lib = ctypes.CDLL(p)
            except OSError:
                continue
            c = ctypes
            lib.pk48_index.restype = lib.pk48_decode_banks.restype = c.c_size_t
            lib.pk48_index.argtypes = [c.c_void_p, c.c_size_t, c.c_void_p, c.c_void_p, c.c_size_t]
            lib.pk48_decode_banks.argtypes = [c.c_void_p, c.c_size_t, c.c_void_p, c.c_size_t, c.c_size_t, c.c_void_p]
            return lib
    return None


LIB = load_lib()


def iq(w, dma=4):
    """Paths A and B of LA words (complex64, 12-bit units); B is None unless dma is 4 or 5."""
    a = unpack(w, "a")[0].astype(np.complex64)
    return a, (unpack(w, "b", dma)[0].astype(np.complex64) if dma in (4, 5) else None)


class Pk48File:
    """A .pk48 file: the 12-byte file header ("PK48", u16 version 1, u16 0, u32 words per bank), then per
    bank a u32 header (bit 31 raw, [30:0] payload bytes) and the raw words or the packed payload: 4 x n/32
    block widths as nibbles, then each block's 32 zigzagged 12-bit values at that width, LSB first, 4w
    bytes per block. `lib` None decodes with numpy."""
    CHUNK = 32  # banks per numpy pass

    def __init__(self, path, lib=LIB):
        self.buf = np.memmap(path, dtype=np.uint8, mode="r")
        self.lib = lib
        hdr = bytes(self.buf[:FILE_HEADER])
        magic, ver, _, self.ns = struct.unpack("<4sHHI", hdr) if len(hdr) == FILE_HEADER else (b"", 0, 0, 0)
        if magic != b"PK48" or ver != 1 or not self.ns or self.ns % BLOCK:
            raise ValueError(f"{path}: not a pk48 file (version 1)")
        most = (self.buf.size - FILE_HEADER) // (4 + self.ns // 16) + 1  # (a packed bank is at least its widths)
        if lib is not None:
            offs, raw = np.empty(most, np.int64), np.empty(most, np.uint8)
            k = lib.pk48_index(self.buf.ctypes.data, self.buf.size, offs.ctypes.data, raw.ctypes.data, most)
            self.offs, self.raw = offs[:k], raw[:k].astype(bool)
        else:
            offs, raw, o = [], [], FILE_HEADER
            while o + 4 <= self.buf.size:
                (h,) = struct.unpack_from("<I", self.buf, o)
                if o + 4 + (h & 0x7FFFFFFF) > self.buf.size:
                    break  # a truncated last bank (an interrupted run) is not read
                offs.append(o)
                raw.append(bool(h >> 31))
                o += 4 + (h & 0x7FFFFFFF)
            self.offs, self.raw = np.array(offs, np.int64), np.array(raw, bool)
        self.n = len(self.offs) * self.ns  # (offs: each bank's header)

    def words(self, start, count):
        if start < 0 or count < 0 or start + count > self.n:
            raise IndexError(f"pk48: words [{start}, {start + count}) outside [0, {self.n})")
        b0, b1 = start // self.ns, -(-(start + count) // self.ns)
        out = np.empty((b1 - b0, self.ns), np.uint64)
        if self.lib is not None:
            if self.lib.pk48_decode_banks(self.buf.ctypes.data, self.buf.size, np.ascontiguousarray(self.offs[b0:b1]).ctypes.data,
                                          b1 - b0, self.ns, out.ctypes.data) != b1 - b0:
                raise ValueError("pk48: a malformed bank")
        else:
            for c in range(b0, b1, self.CHUNK):
                out[c - b0:min(c + self.CHUNK, b1) - b0] = self._banks(c, min(c + self.CHUNK, b1))
        return out.reshape(-1)[start - b0 * self.ns:start - b0 * self.ns + count]

    def _banks(self, b0, b1):
        """numpy decoder, with the C++ decoder's checks."""
        ns, nb = self.ns, FIELDS * self.ns // BLOCK
        res = np.empty((b1 - b0, ns), np.uint64)
        offs, raw = self.offs[b0:b1], self.raw[b0:b1]
        lens = np.array([struct.unpack_from("<I", self.buf, int(o))[0] & 0x7FFFFFFF for o in offs], np.int64)
        for k in np.nonzero(raw)[0]:
            if lens[k] != 8 * ns:
                raise ValueError("pk48: a malformed bank")
            res[k] = self.buf[offs[k] + 4:offs[k] + 4 + 8 * ns].view("<u8")
        pk = np.nonzero(~raw)[0]
        if not len(pk):
            return res
        o = offs[pk] + 4
        if np.any(lens[pk] < nb // 2):
            raise ValueError("pk48: a malformed bank")
        lo, hi = int(o[0]), int(o[-1]) + 8 * ns  # (one slice covering these banks; a payload is under 8n bytes)
        buf = np.zeros(hi - lo + 4, np.uint8)  # (+ the 3-byte window past a block's end)
        seg = self.buf[lo:min(hi, self.buf.size)]
        buf[:len(seg)] = seg
        o = (o - lo).astype(np.int32)[:, None]
        hdr = buf[o + np.arange(nb // 2, dtype=np.int32)[None, :]]
        w = np.empty((len(pk), nb), np.int32)
        w[:, 0::2], w[:, 1::2] = hdr & 15, hdr >> 4
        if np.any(w > 12) or np.any(nb // 2 + 4 * w.sum(1) != lens[pk]):
            raise ValueError("pk48: a malformed bank")
        start = o + nb // 2 + np.cumsum(4 * w, 1, dtype=np.int32) - 4 * w
        # every byte's 24-bit window, once per byte of the chunk: one gather per value instead of three
        b32 = buf.astype(np.uint32)
        win = b32[:-2] | b32[1:-1] << 8 | b32[2:] << 16
        bit = np.arange(BLOCK, dtype=np.int32)[None, None, :] * w[:, :, None]
        v = win[start[:, :, None] + (bit >> 3)] >> (bit & 7).astype(np.uint32)
        z = v & ((np.uint32(1) << w.astype(np.uint32)) - np.uint32(1))[:, :, None]
        f = ((z >> 1) ^ (z & 1) * np.uint32(0xFFF)).reshape(len(pk), FIELDS, ns).astype(np.uint64)
        res[pk] = f[:, 0] | f[:, 1] << np.uint64(12) | f[:, 2] << np.uint64(24) | f[:, 3] << np.uint64(36)
        return res


def selftest():
    """Noise, the 12-bit extremes, all-zero blocks and a bank with bits [63:48] set (stored raw), packed by
    build/wsdr_probe and read back by both decoders."""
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
        ok = []
        for lib in (LIB, None):
            p = Pk48File(os.path.join(d, "t.pk48"), lib)
            ok.append(p.n == 6 * NS and p.raw.tolist() == [0, 0, 0, 1, 0, 0] and
                      np.array_equal(p.words(0, p.n), w.reshape(-1)) and
                      np.array_equal(p.words(NS - 3, 70), w.reshape(-1)[NS - 3:NS + 67]))
    good = all(ok)
    print(f"{'ok  ' if good else 'FAIL'} pk48 round trip: {json.loads(out)['ratio']:.2f}x, "
          f"decoders (libpk48 {'present' if LIB else 'absent'}, numpy) {ok}")
    return good


def main():
    if sys.argv[1:] == ["--selftest"]:
        sys.exit(0 if selftest() else 1)
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    prefix = sys.argv[1].removesuffix(".pk48")
    with open(prefix + ".json") as fp:
        has_b = json.load(fp).get("dma") in (4, 5)
    p = Pk48File(prefix + ".pk48")
    e2 = np.zeros(4)
    for s in range(0, p.n, 1 << 22):
        w = p.words(s, min(1 << 22, p.n - s))
        for k in range(4 if has_b else 2):
            e2[k] += np.sum(sext(field(w, 12 * k, 12), 12) ** 2)
    rms = np.sqrt((e2[0::2] + e2[1::2]) / max(p.n, 1))
    print(json.dumps({"banks": len(p.offs), "samples": p.n, "bytes": int(p.buf.size),
                      "ratio": round(8 * p.n / max(p.buf.size, 1), 3), "raw_banks": int(p.raw.sum()),
                      "rms_a": round(float(rms[0]), 1), "rms_b": round(float(rms[1]), 1) if has_b else None,
                      "decoder": "libpk48" if p.lib else "numpy"}))


if __name__ == "__main__":
    main()
