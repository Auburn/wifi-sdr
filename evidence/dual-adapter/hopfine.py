#!/usr/bin/env python3
"""The link's bursts from hopscan.py --csv, measured finely: centre frequency, start edge, level.

  hopfine.py BURSTS.csv PREFIX [PREFIX ...]      (the prefixes in hopscan's order)

Prints the channel grid, the level against the offset from each adapter's centre, the start times of the two
adapters' bursts against the link's one slot grid, and what the empty slots were.
"""
import json, sys
import numpy as np

BANK = 8192
ENTRY = np.dtype([("seq", "<u8"), ("t", "<f8"), ("gen", "<u4"), ("gain", "<f4"), ("flags", "<u4"), ("z", "<u4")])
r = np.loadtxt(sys.argv[1], delimiter=",")
recs = []
for p in sys.argv[2:]:
    m = json.load(open(p + ".json"))
    recs.append((np.fromfile(p + ".banks", ENTRY), np.memmap(p + ".cs16", np.int16, "r").reshape(-1, 2),
                 float(m["sample_rate"]), float(m.get("hw_centre_hz", m["centre_hz"]))))
out = []
for t, dur, band, db, ad, slot, on in r:
    idx, iq, fs, fc = recs[int(ad)]
    i = int(np.searchsorted(idx["t"], t, "right")) - 1
    s0 = i * BANK + int(round((t - idx["t"][i]) * fs))
    pre, n = int(200e-6 * fs), int(600e-6 * fs)
    if s0 - pre < 0 or s0 + int(dur * fs) > len(iq):
        continue
    x = iq[s0 - pre:s0 - pre + n].astype(np.float32)
    x = x[:, 0] + 1j * x[:, 1]
    # centre: where the power within 1.2 MHz of the band's middle balances, over the middle of the burst
    y = iq[s0 + int(0.2 * dur * fs):s0 + int(0.2 * dur * fs) + 32 * 4096].astype(np.float32)
    S = (np.abs(np.fft.fft((y[:, 0] + 1j * y[:, 1]).reshape(-1, 4096) * np.hanning(4096))) ** 2).sum(0)
    f = np.fft.fftfreq(4096, 1 / fs) + fc
    w = np.abs(f - band * 1e6) < 1.2e6
    floor = np.median(S)
    cf = (f[w] * (S[w] - floor).clip(0)).sum() / (S[w] - floor).clip(0).sum()
    lvl = 10 * np.log10((S[np.abs(f - cf) < 0.45e6] - floor).clip(1e-9).sum())
    # start: the power in the channel, 1 us at a time, first passes half of what the burst then holds
    e = np.abs(np.convolve(x * np.exp(-2j * np.pi * (cf - fc) / fs * np.arange(n)), np.ones(40) / 40, "same")) ** 2
    top = np.median(e[pre + int(150e-6 * fs):])
    k = np.flatnonzero(e > top / 2)
    k = k[k > 60]
    start = t + (k[0] - pre) / fs if len(k) else np.nan
    out.append((start, cf, lvl, ad, slot, on, cf - fc))
o = np.array(out)
ch = o[:, 1] / 1e6
print(f"{len(o)} bursts measured. Centre frequency minus the nearest 1 MHz grid point x.4: median {np.median((ch - 0.4 + 0.5) % 1 - 0.5) * 1e3:+.0f} kHz, "
      f"sd {np.std((ch - 0.4 + 0.5) % 1 - 0.5) * 1e3:.0f} kHz; lowest {ch.min():.2f}, highest {ch.max():.2f} MHz, "
      f"{len(np.unique(np.round(ch - 0.4)))} different channels")
print("level against the offset from the adapter's centre (dB, relative to that adapter's median within +-12 MHz):")
for ad in np.unique(o[:, 3]):
    w = o[:, 3] == ad
    ref = np.median(o[w & (np.abs(o[:, 6]) < 12e6), 2])
    line = []
    for lo in range(-20, 20, 2):
        v = o[w & (o[:, 6] >= lo * 1e6) & (o[:, 6] < (lo + 2) * 1e6), 2]
        line.append(f"{lo:+d}:{np.median(v) - ref:+.0f}" if len(v) else f"{lo:+d}:--")
    print(f"  adapter {int(ad)}: " + "  ".join(line))
# One slot grid through the on-slot bursts of all the adapters; then each adapter's starts against it
w = (o[:, 5] == 1) & np.isfinite(o[:, 0])
T, t0 = np.polyfit(o[w, 4], o[w, 0], 1)
res = (o[:, 0] - (t0 + T * o[:, 4])) * 1e6
w &= np.abs(res - np.median(res[w])) < 100
T, t0 = np.polyfit(o[w, 4], o[w, 0], 1)
res = (o[:, 0] - (t0 + T * o[:, 4])) * 1e6
print(f"slot grid through {w.sum()} starts: interval {T * 1e3:.6f} ms")
for ad in np.unique(o[:, 3]):
    v = res[w & (o[:, 3] == ad)]
    print(f"  adapter {int(ad)}: start minus slot time: mean {v.mean():+.2f} us, sd {v.std():.2f} us, min {v.min():+.1f}, max {v.max():+.1f}  ({len(v)} bursts)")
# Empty slots: a channel is used for hop slots in a row, so a seen neighbour on it tells where the empty one was
slots = {int(s): c for s, c in zip(o[:, 4], ch) if s >= 0}
lo, hi = min(slots), max(slots)
hop = None
for h in (1, 2, 3, 4, 6, 8):
    for ph in range(h):
        same = [abs(slots[s] - slots[s + 1]) < 0.3 for s in range(lo, hi) if s in slots and s + 1 in slots and (s - ph) % h != h - 1]
        diff = [abs(slots[s] - slots[s + 1]) < 0.3 for s in range(lo, hi) if s in slots and s + 1 in slots and (s - ph) % h == h - 1]
        if h > 1 and same and np.mean(same) > 0.95 and (not diff or np.mean(diff) < 0.2):
            hop = hop or (h, ph)
print(f"a hop every {hop[0]} slots" if hop else "hop length not found")
if hop:
    h, ph = hop
    groups = {}
    for s in range(lo, hi + 1):
        groups.setdefault((s - ph) // h, []).append(s)
    part = [g for g in groups.values() if len(g) == h and any(s in slots for s in g) and not all(s in slots for s in g)]
    none = [g for g in groups.values() if len(g) == h and not any(s in slots for s in g)]
    full = [g for g in groups.values() if len(g) == h and all(s in slots for s in g)]
    print(f"hops {len(full) + len(part) + len(none)}: every slot seen {len(full)}, some {len(part)}, none {len(none)} "
          f"({100 * len(none) / (len(full) + len(part) + len(none)):.1f}% of hops not seen at all)")
    print("  partly seen, on channel MHz: " + " ".join(f"{np.mean([slots[s] for s in g if s in slots]):.1f}" for g in part))
    print(f"channels seen: {' '.join(f'{c:.0f}' for c in sorted(set(np.round(ch - 0.4))))}")
