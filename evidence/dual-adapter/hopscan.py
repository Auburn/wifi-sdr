#!/usr/bin/env python3
"""Narrowband bursts (a hopping link) in recordings from adapters on adjacent spans, on one timeline.

  hopscan.py PREFIX [PREFIX ...] [--csv FILE] [--min-db 10] [--dur-ms MS]

Each PREFIX is a cs16 recording with a bank index (wsdr_rxtest --rec PREFIX --rec-format cs16), all made at the
same time. Finds bursts up to 3 MHz wide and at least 100 us long, in 1 MHz bands and 25.6 us steps, timed by the
index's t_utc; then takes the bursts of the link's length, finds their packet interval and counts how many of its
slots hold a burst.
"""
import argparse, json, sys
import numpy as np

BANK, NFFT = 8192, 1024
ENTRY = np.dtype([("seq", "<u8"), ("t", "<f8"), ("gen", "<u4"), ("gain", "<f4"), ("flags", "<u4"), ("z", "<u4")])


def bursts(prefix, min_db):
    meta = json.load(open(prefix + ".json"))
    idx = np.fromfile(prefix + ".banks", ENTRY)
    iq = np.memmap(prefix + ".cs16", np.int16, "r").reshape(-1, 2)
    fs, fc = float(meta["sample_rate"]), float(meta.get("hw_centre_hz", meta["centre_hz"]))
    per = BANK // NFFT
    nb = int(round(fs / 1e6))  # 1 MHz bands, on the absolute MHz grid when the centre is
    binband = ((np.fft.fftfreq(NFFT, 1 / fs) + fs / 2) // 1e6).astype(int).clip(0, nb - 1)
    win = np.hanning(NFFT).astype(np.float32)
    P = np.empty((len(idx) * per, nb), np.float32)
    for i in range(0, len(idx), 512):
        x = iq[i * BANK:(i + 512) * BANK].astype(np.float32)
        x = (x[:, 0] + 1j * x[:, 1]).reshape(-1, NFFT)
        s = np.abs(np.fft.fft((x - x.mean(1, keepdims=True)) * win)) ** 2
        for b in range(nb):
            P[i * per:i * per + len(s), b] = s[:, binband == b].sum(1)
    t = (idx["t"][:, None] + np.arange(per) * NFFT / fs).ravel()  # each step by its own bank's t_utc
    db = 10 * np.log10(P / np.median(P, 0) + 1e-9)
    # hot: over the band's own floor, and standing out of whatever is wide at that moment (a Wi-Fi frame)
    hot = (db > min_db) & (db > np.percentile(db, 75, axis=1)[:, None] + 8)
    hot &= (hot.sum(1) <= 3)[:, None]  # wider than 3 MHz: not a hop
    out = []
    for b in range(nb):
        h = hot[:, b]
        for g in (1, 2, 3):  # a dip of up to three steps does not end a burst
            h[g:-g] |= np.roll(h, g)[g:-g] & np.roll(h, -g)[g:-g]
        e = np.flatnonzero(np.diff(np.r_[0, h.view(np.int8), 0]))
        for a, z in zip(e[::2], e[1::2]):
            if z - a >= 4 and t[z - 1] - t[a] < (z - a) * NFFT / fs * 1.5:  # 100 us or more, and no hole inside
                out.append((t[a], (z - a) * NFFT / fs, (fc - fs / 2) / 1e6 + b + 0.5, float(db[a:z, b].mean())))
    out.sort()
    keep = []  # one burst seen in two neighbouring bands: keep the stronger
    for r in out:
        if keep and r[0] - keep[-1][0] < 60e-6 and abs(r[2] - keep[-1][2]) <= 1:
            if r[3] > keep[-1][3]:
                keep[-1] = r
        else:
            keep.append(r)
    span = (t[0], t[-1])
    print(f"{prefix}: {meta.get('mac', '?')}  {fc / 1e6:g} MHz  {len(idx)} banks  {len(keep)} bursts")
    return np.array(keep).reshape(-1, 4), span


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("prefix", nargs="+")
    ap.add_argument("--csv")
    ap.add_argument("--min-db", type=float, default=10)
    ap.add_argument("--dur-ms", type=float, help="the link's burst length, if the guess is wrong")
    o = ap.parse_args()
    rows, lo, hi = [], -np.inf, np.inf
    for n, p in enumerate(o.prefix):
        b, span = bursts(p, o.min_db)
        rows.append(np.c_[b, np.full(len(b), n)])
        lo, hi = max(lo, span[0]), min(hi, span[1])
    r = np.vstack(rows)
    r = r[(r[:, 0] >= lo) & (r[:, 0] <= hi)]  # the time all the adapters were recording
    r = r[np.argsort(r[:, 0])]
    d = r[:, 1] * 1e3
    print(f"common time {hi - lo:.2f} s, {len(r)} bursts")
    # The link: the burst length that holds the most air time (--dur-ms to say it), within 10%
    if o.dur_ms:
        dur = o.dur_ms
    else:
        e = np.geomspace(0.1, 50, 90)
        h = np.histogram(d, e, weights=d)[0]
        k = int(np.argmax(h))
        dur = np.median(d[(d >= e[k]) & (d < e[k + 1])])
    other = r[np.abs(d / dur - 1) > 0.1]
    r = r[np.abs(d / dur - 1) <= 0.1]
    print(f"link: {len(r)} bursts of {dur:.2f} ms; the other {len(other)}: median {np.median(other[:, 1]) * 1e3 if len(other) else 0:.2f} ms")
    if len(r) < 30:
        sys.exit("too few for a packet interval")
    # The packet interval: the commonest spacing of neighbouring bursts, then the period the starts keep phase with
    gaps = np.diff(r[:, 0])
    gaps = gaps[(gaps > 0.3e-3) & (gaps < 50e-3)]
    h, edges = np.histogram(gaps, np.arange(0.3e-3, 50e-3, 20e-6))
    T0 = edges[np.argmax(h)] + 10e-6
    ts = r[:, 0] - r[0, 0]
    best = (0, T0)
    for rel, step in ((0.03, 5e-5), (1.5e-4, 1e-6)):
        for T in best[1] * (1 + np.arange(-rel, rel, step)):
            best = max(best, (abs(np.exp(2j * np.pi * ts / T).sum()) / len(ts), T))
    R, T = best
    ph = np.angle(np.exp(2j * np.pi * ts / T).sum()) / (2 * np.pi) * T
    slot = np.round((ts - ph) / T).astype(int)
    res = ts - ph - slot * T
    on = np.abs(res) < 0.1 * T
    print(f"packet interval {T * 1e3:.5f} ms ({1 / T:.3f} Hz); {on.sum()} bursts start on a slot")
    if on.sum() < 0.3 * len(r):
        sys.exit("no steady packet interval")
    # The other end answers between two slots and its answer runs into the next slot, which then has no packet
    back = ~on
    if back.sum() >= 5:
        off = np.median((ts[back] - ph) % T)
        back &= np.abs((ts - ph) % T - off) < 0.05 * T
        slot[back] = np.floor((ts[back] - ph) / T).astype(int) + 1
        print(f"                {back.sum()} more start {off * 1e3:.2f} ms after a slot (the other end's answers), "
              f"one in {np.median(np.diff(slot[back])):.0f} slots")
    use = on | back
    first, last = slot[use].min(), slot[use].max()
    nslots = last - first + 1
    got = np.unique(slot[use])
    print(f"slots {nslots}: with a burst {len(got)} ({100 * len(got) / nslots:.1f}%)")
    for n, p in enumerate(o.prefix):
        w = on & (r[:, 4] == n)
        if w.any():
            print(f"  adapter {n}: {len(np.unique(slot[use & (r[:, 4] == n)]))} slots, start minus slot time: mean {res[w].mean() * 1e6:+.1f} us, "
                  f"sd {res[w].std() * 1e6:.1f} us, level median {np.median(r[w, 3]):.0f} dB")
    bands, counts = np.unique(r[use, 2], return_counts=True)
    print("bursts per band (MHz: count): " + "  ".join(f"{b:.0f}:{c}" for b, c in zip(bands - 0.5, counts)))
    miss = np.setdiff1d(np.arange(first, last + 1), got)
    if len(miss):
        runs = np.split(miss, np.flatnonzero(np.diff(miss) != 1) + 1)
        print(f"empty slots {len(miss)} in {len(runs)} stretches of " + " ".join(str(len(x)) for x in runs))
    if o.csv:
        np.savetxt(o.csv, np.c_[r, np.where(use, slot, -1), on], delimiter=",",
                   header="t_utc,duration_s,band_mhz,db_over_floor,adapter,slot,on_slot", fmt="%.17g")


if __name__ == "__main__":
    main()
