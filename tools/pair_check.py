#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Two adapters, one signal: how far apart are their capture times, carriers and sample clocks?

  pair_check.py PREFIX_A PREFIX_B [--every-ms 10] [--margin-ms 3.3] [--csv FILE]

Reads two cs16 recordings made at the same time with their bank indexes (wsdr_rxtest --rec PREFIX --rec-format
cs16, one process per adapter; README "Recording format"), tuned alike on a channel with traffic. Every
--every-ms it takes 1.6 ms of A, where A has a frame, finds the same signal within --margin-ms either way in B (by a
correlation that the carrier offset between two crystals does not disturb), and prints for the pair:

  dt     t_utc of the same sample in A minus in B: what a consumer pairing frames by t_utc sees
  eps    (fs_A - fs_B) / fs, from how the sample positions drift apart, per pair of stream runs (ppm)
  df     carrier offset A - B at the best lag, and -df / centre in ppm: equal to eps if LO and ADC share a crystal

Holes and restarts are skipped: a window is used only where both recordings are contiguous.
"""
import argparse, json, sys
import numpy as np

BANK = 8192
D = 4         # samples between the two factors of the delay product (below)
MINPEAK = 10  # correlation peak over the median of the other lags
ENTRY = np.dtype([("seq", "<u8"), ("t", "<f8"), ("gen", "<u4"), ("gain", "<f4"), ("flags", "<u4"), ("z", "<u4")])


class Rec:
    def __init__(self, prefix):
        self.meta = json.load(open(prefix + ".json"))
        if self.meta["format"] != "cs16" or self.meta["bank_samples"] != BANK or "index" not in self.meta:
            sys.exit(f"{prefix}: need a cs16 recording with a bank index")
        self.idx = np.fromfile(prefix + ".banks", ENTRY)
        self.iq = np.memmap(prefix + ".cs16", np.int16, "r").reshape(-1, 2)
        self.fs = float(self.meta["sample_rate"])
        s, g = self.idx["seq"].astype(np.int64), self.idx["gen"].astype(np.int64)
        # follows[i]: bank i follows bank i-1 with no hole
        self.follows = np.r_[False, (np.diff(s) == 1) & (np.diff(g) == 0)]

    def contiguous(self, i, n):
        return 0 <= i and i + n <= len(self.idx) and self.follows[i + 1:i + n].all()

    def samples(self, i, n):  # n banks from bank i, complex
        x = self.iq[i * BANK:(i + n) * BANK].astype(np.float32)
        return x[:, 0] + 1j * x[:, 1]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a"), ap.add_argument("b")
    ap.add_argument("--every-ms", type=float, default=10)
    ap.add_argument("--margin-ms", type=float, default=3.3, help="how far from A's t_utc to search in B")
    ap.add_argument("--csv")
    o = ap.parse_args()
    A, B = Rec(o.a), Rec(o.b)
    fs, fc = A.fs, float(A.meta.get("hw_centre_hz", A.meta["centre_hz"]))
    W = 8  # A's window in banks (1.6 ms at 40 MS/s)
    M = max(1, int(round(o.margin_ms * 1e-3 * fs / BANK)))  # the margin in B on each side, in banks
    n = W * BANK
    step = max(1, int(o.every_ms * 1e-3 * fs / BANK))
    rows = []
    for i in range(0, len(A.idx) - W, step):
        if not A.contiguous(i, W):
            continue
        j = int(np.searchsorted(B.idx["t"], A.idx["t"][i])) - M  # B's bank at the same t_utc, less the margin
        if not B.contiguous(j, W + 2 * M):
            continue
        a, b = A.samples(i, W), B.samples(j, W + 2 * M)
        a -= a.mean()  # (the DC offsets would give a line of their own in a * conj(b))
        b -= b.mean()
        pw = (np.abs(a) ** 2).reshape(-1, 64).mean(1)
        if pw.max() < 8 * np.median(pw):  # no frame in A's window
            continue
        # x[n] * conj(x[n - D]) is the same in both adapters but for a constant phase, whatever their carrier
        # offset, so the two can be correlated coherently over the whole window
        ua, ub = a[D:] * np.conj(a[:-D]), b[D:] * np.conj(b[:-D])
        ua -= ua.mean()  # (a steady carrier or DC gives a constant: not a match)
        ub -= ub.mean()
        nf = 1 << int(np.ceil(np.log2(len(ub) + len(ua))))
        c = np.abs(np.fft.ifft(np.fft.fft(ub, nf) * np.conj(np.fft.fft(ua, nf))))[:len(ub) - len(ua) + 1]
        k = int(np.argmax(c))
        peak = c[k] / np.median(c)  # ~4 where there is no match
        if peak < MINPEAK or k == 0 or k == len(c) - 1:
            continue
        frac = 0.5 * (c[k - 1] - c[k + 1]) / (c[k - 1] - 2 * c[k] + c[k + 1])
        # A's first sample is B's sample k + frac of the span from bank j
        jb, off = j + k // BANK, k % BANK + frac
        dt = A.idx["t"][i] - (B.idx["t"][jb] + off / fs)
        pos = float(A.idx["seq"][i]) * BANK - (float(B.idx["seq"][jb]) * BANK + off)  # A's sample number minus B's
        # The carrier offset: the line in a * conj(b) where A has a frame. Without the +-1 MHz around DC: bursts
        # there (seen in both adapters at once, with no offset between them: not a signal through the mixers)
        # would give a line at 0 Hz.
        frame = np.repeat(pw > 4 * np.median(pw), 64)
        fa, fb = np.fft.fft(a), np.fft.fft(b[k:k + n])
        fa[:n // 40 + 1] = fa[-(n // 40):] = fb[:n // 40 + 1] = fb[-(n // 40):] = 0
        sp = np.abs(np.fft.fft(np.fft.ifft(fa) * np.conj(np.fft.ifft(fb)) * frame))
        m = int(np.argmax(sp))
        d = 0.5 * (sp[m - 1] - sp[(m + 1) % n]) / (sp[m - 1] - 2 * sp[m] + sp[(m + 1) % n])
        df = ((m + d + n / 2) % n - n / 2) * fs / n
        tone = sp[m] / np.median(sp)  # ~4 where there is no line
        rows.append((A.idx["t"][i], int(A.idx["gen"][i]), int(B.idx["gen"][jb]), dt, pos, df, peak, int(A.idx["seq"][i]), tone))
    if not rows:
        sys.exit("no window matched: no common signal, or the recordings do not overlap")
    r = np.array(rows)
    if o.csv:
        np.savetxt(o.csv, r, delimiter=",", header="t_utc,gen_a,gen_b,dt_s,pos_a_minus_b,df_hz,peak,seq_a,tone", fmt="%.17g")
    # A match is checked against the others without using t_utc: within a pair of runs the two sample counters
    # drift apart along a line (eps). A window matched to another copy of its frame (control frames repeat) is off it.
    keep, fits = np.zeros(len(r), bool), []
    for ga, gb in sorted({(int(x[1]), int(x[2])) for x in r}):
        w = np.nonzero((r[:, 1] == ga) & (r[:, 2] == gb))[0]
        if len(w) < 8:
            continue
        x, y = r[w, 7] * BANK / fs, r[w, 4]
        ii, jj = np.triu_indices(len(w), 1)
        far = x[jj] - x[ii] > (x[-1] - x[0]) / 4
        slope = np.median((y[jj] - y[ii])[far] / (x[jj] - x[ii])[far])  # Theil-Sen: half the matches may be wrong
        ok = np.abs(y - slope * x - np.median(y - slope * x)) < 40
        if ok.sum() < 8:
            continue
        slope, icpt = np.polyfit(x[ok], y[ok], 1)
        keep[w[ok]] = True
        fits.append((ga, gb, w[ok], slope, (y[ok] - slope * x[ok] - icpt).std(), x[ok][-1] - x[ok][0]))
    print(f"adapters  A {A.meta.get('mac', '?')}  B {B.meta.get('mac', '?')}   {fs / 1e6:g} MS/s at {fc / 1e6:g} MHz")
    print(f"windows   {len(r)} with a correlation peak, {keep.sum()} of them on one line (the rest: another copy of a repeated frame, or a false match)")
    if not keep.any():
        sys.exit("too few matches")
    dt = r[keep, 3] * 1e6
    q = lambda v, p: float(np.percentile(v, p))
    print(f"dt  us    mean {dt.mean():+.1f}  sd {dt.std():.1f}  min {dt.min():+.1f}  p5 {q(dt, 5):+.1f}  "
          f"median {q(dt, 50):+.1f}  p95 {q(dt, 95):+.1f}  max {dt.max():+.1f}")
    early = r[keep, 7] * BANK / fs < 0.1  # A's run was under 100 ms old
    if early.any():
        print(f"          in the first 100 ms of a run of A: {early.sum()} windows, |dt| max {np.abs(dt[early]).max():.1f} us")
    for ga, gb, w, slope, res, span in fits:  # per pair of runs: the sample positions share one origin
        df = r[w, 5][r[w, 8] >= 20]  # the windows with a clear line
        if len(df) < 5:
            print(f"runs {ga}/{gb}  {len(w)} windows, {span:.1f} s:  eps {slope / fs * 1e6:+.3f} ppm (residual {res:.2f} samples)   "
                  f"df: too few windows with a clear line")
            continue
        df = df[np.abs(df - np.median(df)) < 3e3]
        eps = slope / fs * 1e6
        print(f"runs {ga}/{gb}  {len(w)} windows, {span:.1f} s:  eps {eps:+.3f} ppm (residual {res:.2f} samples)   "
              f"df {np.median(df):+.0f} Hz (sd {df.std():.0f}, {len(df)} windows) = {-np.median(df) / fc * 1e6:+.3f} ppm   "
              f"difference {eps + np.median(df) / fc * 1e6:+.3f} ppm")


if __name__ == "__main__":
    main()
