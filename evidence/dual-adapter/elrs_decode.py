#!/usr/bin/env python3
"""ExpressLRS 2.4 GHz LoRa packets from the bursts hopscan.py found: symbols, bytes, stick values.

  elrs_decode.py BURSTS.csv PREFIX [PREFIX ...] [--rate 50|250] [--phrase BINDING_PHRASE] [--csv FILE]

The prefixes are the recordings in hopscan's order. Two of the link's rates, both 812.5 kHz wide, 8 bytes, coding
rate "long interleaved 4/8" of the SX1280:
  50 Hz   SF8, 18 payload symbols, the first 8 without their 2 low bits
  250 Hz  SF6, 22 payload symbols, all whole, after 2 extra up-chirps of value 1 that follow the down-chirps
(150 Hz would be SF7 with 21 symbols by the data sheet's count; not tried. The F rates are not LoRa.)
What the bits go through, found on this link (FINDINGS "Two adapters at once"):
  symbol value - 1; Gray (v ^ v>>1); the bits of all symbols in a row, low bit first: bit b of codeword c is
  number 16*b + c; codeword = LoRa's Hamming(8,4), b0 its top bit; two codewords a byte, low half first; LoRa's
  whitening; then the ExpressLRS packet with its 14-bit CRC.
Without --phrase the CRC seed is the one most packets agree on; with it, the seed must also be the phrase's.
"""
import argparse, collections, hashlib, json
import numpy as np
from scipy.signal import resample_poly

BANK, BW, NBYTES = 8192, 812.5e3, 8
MODES = {50: (8, 18, 8, 0), 250: (6, 22, 0, 2)}  # rate: SF, payload symbols, leading symbols short of 2 bits, extra up-chirps
SF, NPAY, SHORT, FINE = MODES[50]
N = 1 << SF
ENTRY = np.dtype([("seq", "<u8"), ("t", "<f8"), ("gen", "<u4"), ("gain", "<f4"), ("flags", "<u4"), ("z", "<u4")])
WHITEN = [0xFF, 0xFE, 0xFC, 0xF8, 0xF0, 0xE1, 0xC2, 0x85]


def hamming(nib):  # as LoRa builds it
    d = [(nib >> k) & 1 for k in (3, 2, 1, 0)]
    p = (d[3] ^ d[2] ^ d[1], d[2] ^ d[1] ^ d[0], d[3] ^ d[2] ^ d[0], d[3] ^ d[1] ^ d[0])
    return d[3] << 7 | d[2] << 6 | d[1] << 5 | d[0] << 4 | p[0] << 3 | p[1] << 2 | p[2] << 1 | p[3]


def crc14(data, crc):  # ExpressLRS Crc2Byte, 14 bits, poly 0x2E57
    for d in data:
        crc ^= d << 6
        for _ in range(8):
            crc = (crc << 1) ^ (0x2E57 if crc & 0x2000 else 0)
        crc &= 0x3FFF
    return crc


def symbols(iq, idx, fc, t, dur, band):
    """The payload's symbol values of one burst, or None."""
    i = int(np.searchsorted(idx["t"], t, "right")) - 1
    s0 = i * BANK + int(round((t - idx["t"][i]) * 40e6)) - 4000
    if s0 < 0:
        return None
    x = iq[s0:s0 + int((dur + 1e-3) * 40e6)].astype(np.float32)
    x = (x[:, 0] + 1j * x[:, 1]) * np.exp(-2j * np.pi * ((np.floor(band) + 0.4) * 1e6 - fc) / 40e6 * np.arange(len(x)))
    y = resample_poly(x, 13, 320)  # 1.625 MS/s: 2 samples a chip
    k = np.arange(2 * N)
    down = np.exp(-1j * np.pi * (k * k / (4 * N) - k / 2))  # undoes an up-chirp

    def sym(off):
        f = np.abs(np.fft.fft(y[off:off + 2 * N] * down, 8 * N))
        f = f[:4 * N] + f[4 * N:]
        b = int(np.argmax(f))
        return b / 4, f[b] / np.median(f)

    score = lambda o: sum(sym(o + j * 2 * N)[1] for j in range(2, 8))
    best = max(range(0, 2 * N, 8), key=score)
    best = max(range(best - 8, best + 9), key=score) % (2 * N)
    pre = np.array([sym(best + j * 2 * N)[0] for j in range(1, 9)])
    p0 = np.angle(np.exp(2j * np.pi * pre / N).mean()) / (2 * np.pi) * N % N
    near = lambda v, want: abs((v - p0 - want + N / 2) % N - N / 2) < 2
    for j in range(6, 22):  # the sync word: 8 and 16 above the preamble; then 2.25 down-chirps; then the payload
        if near(sym(best + j * 2 * N)[0], 8) and near(sym(best + (j + 1) * 2 * N)[0], 16):
            st = best + (j + 2 + FINE) * 2 * N + (2 * N * 9) // 4
            if st + NPAY * 2 * N > len(y):
                return None
            return [int(round(sym(st + m * 2 * N)[0] - p0)) % N for m in range(NPAY)]
    return None


def to_bytes(vals):
    stream = []
    for i, v in enumerate(vals):
        s = (v - 1) % N
        nb = SF - 2 if i < SHORT else SF
        if i < SHORT:
            s >>= 2
        g = s ^ (s >> 1)
        stream += [(g >> j) & 1 for j in range(nb)]
    nibs, fixed = [], 0
    for c in range(2 * NBYTES):
        w = sum(stream[16 * b + c] << (7 - b) for b in range(8))
        d = [bin(w ^ hamming(x)).count("1") for x in range(16)]
        if min(d) > 1:
            return None, 0
        fixed += min(d)
        nibs.append(int(np.argmin(d)))
    return [(nibs[2 * i] | nibs[2 * i + 1] << 4) ^ WHITEN[i] for i in range(NBYTES)], fixed


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("bursts"), ap.add_argument("prefix", nargs="+")
    ap.add_argument("--phrase"), ap.add_argument("--csv")
    ap.add_argument("--rate", type=int, choices=sorted(MODES), default=50)
    o = ap.parse_args()
    global SF, NPAY, SHORT, FINE, N
    SF, NPAY, SHORT, FINE = MODES[o.rate]
    N = 1 << SF
    recs = []
    for p in o.prefix:
        m = json.load(open(p + ".json"))
        recs.append((np.memmap(p + ".cs16", np.int16, "r").reshape(-1, 2), np.fromfile(p + ".banks", ENTRY), float(m["centre_hz"])))
    r = np.loadtxt(o.bursts, delimiter=",")
    undo = {crc14([0] * 7, i): i for i in range(1 << 14)}  # the CRC is linear: seed = undo[crc(data, 0) ^ crc sent]
    pk, nsym, fixed = [], 0, 0
    for t, dur, band, db, ad, slot, on in r:
        iq, idx, fc = recs[int(ad)]
        v = symbols(iq, idx, fc, t, dur, band)
        if v is None:
            continue
        nsym += 1
        b, f = to_bytes(v)
        if b is None:
            continue
        fixed += f
        seed = undo[crc14([b[0] & 3] + b[1:7], 0) ^ ((b[0] >> 2) << 8 | b[7])]
        pk.append((t, int(slot), band, b, seed))
    seeds = collections.Counter(p[4] for p in pk)
    seed, n = seeds.most_common(1)[0]
    print(f"bursts {len(r)}: symbols from {nsym}, valid codewords throughout in {len(pk)} ({fixed} single bits corrected), "
          f"CRC right with one seed in {n}")
    if o.phrase:
        uid = hashlib.md5(f'-DMY_BINDING_PHRASE="{o.phrase}"'.encode()).digest()[:6]
        want = (uid[4] << 8 | uid[5]) & 0x3FFF
        ver = [v for v in range(16) if want ^ v == seed]
        print("that seed is the binding phrase's" + (f", with OTA version {ver[0]}" if ver else ": NO"))
    ok = [p for p in pk if p[4] == seed]
    kind = collections.Counter(p[3][0] & 3 for p in ok)
    print(f"packet types: stick data {kind[0]}, telemetry {kind[3]}, sync {kind[2]}, other {kind[1]}")
    rows = []
    for t, slot, band, b, _ in ok:
        if b[0] & 3 == 0:  # four 10-bit channels in bytes 1..5, low bits first; byte 6 the switches
            w = int.from_bytes(bytes(b[1:6]), "little")
            rows.append((t, slot, band - 0.1, *[(w >> (10 * c)) & 1023 for c in range(4)], b[6]))
    a = np.array(rows)
    for c in range(4):
        x = a[:, 3 + c]
        print(f"  channel {c + 1}: median {np.median(x):.0f}  min {x.min():.0f}  max {x.max():.0f}   (0..1023)")
    # byte 6 as seen on this link: bit 7 channel 5, bits 5..3 which other switch this packet carries, bits 2..0 its
    # position (0 low, 5 high, 7 middle)
    sw = a[:, 7].astype(int)
    print(f"  channel 5 (bit 7): {' '.join(str(x) for x in np.unique(sw >> 7))}")
    print("  switches by index (index:positions seen): " + "  ".join(
        f"{i}:{','.join(str(x) for x in np.unique(sw[(sw >> 3) & 7 == i] & 7))}" for i in np.unique((sw >> 3) & 7)))
    if o.csv:
        np.savetxt(o.csv, a, delimiter=",", header="t_utc,slot,channel_mhz,ch1,ch2,ch3,ch4,switch_byte", fmt=["%.6f", "%d", "%.1f", "%d", "%d", "%d", "%d", "%d"])


if __name__ == "__main__":
    main()
