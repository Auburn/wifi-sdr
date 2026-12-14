#!/usr/bin/env python3
"""Summarise a series.py directory: per recording the dt statistics, eps both ways, and the adapters' faults."""
import glob, json, re, sys
import numpy as np

d = sys.argv[1]
alldt, rows = [], []
for f in sorted(glob.glob(d + "/[0-9][0-9].txt")):
    k = f[-6:-4]
    txt = open(f).read()
    t = int(re.search(r"# t (\d+)", txt).group(1))
    runs = re.findall(r"runs (\d+)/(\d+)\s+(\d+) windows, ([\d.]+) s:\s+eps ([-+\d.]+) ppm \(residual ([\d.]+) samples\)\s+df ([-+\d]+) Hz "
                      r"\(sd (\d+), (\d+) windows\) = ([-+\d.]+) ppm", txt)
    try:
        r = np.loadtxt(f"{d}/{k}.csv", delimiter=",", ndmin=2)
    except Exception:
        r = np.zeros((0, 8))
    m = re.search(r"dt  us\s+mean ([-+\d.]+)\s+sd ([\d.]+)\s+min ([-+\d.]+).*max ([-+\d.]+)", txt)
    fl = {}
    for n in "ab":
        for l in open(f"{d}/{k}-{n}.log"):
            if '"ev":"rxtest"' in l:
                j = json.loads(l)
                fl[n] = f"{j['restarts']}r/{j['gap_banks']}g/{j['stale']}s"
    best = max(runs, key=lambda x: float(x[3])) if runs else None
    rows.append((t, m.groups() if m else None, best, fl))
    if m:
        alldt.append((float(m.group(1)), float(m.group(2)), float(m.group(3)), float(m.group(4))))
print("  t s   dt mean / sd / min / max (us)       eps clock ppm   eps carrier ppm   df Hz    faults A, B (restarts/gap banks/stale)")
for t, m, b, fl in rows:
    dts = f"{float(m[0]):+6.1f} {float(m[1]):5.1f} {float(m[2]):+6.1f} {float(m[3]):+6.1f}" if m else "   no match              "
    eps = f"{float(b[4]):+8.3f}        {float(b[9]):+8.3f}      {int(b[6]):+6d}" if b else " " * 40
    print(f"{t:5d}   {dts}          {eps}    {fl.get('a', '?')}, {fl.get('b', '?')}")
a = np.array(alldt)
if len(a):
    print(f"\n{len(a)} recordings: mean of dt between {a[:, 0].min():+.1f} and {a[:, 0].max():+.1f} us; sd {a[:, 1].min():.1f}..{a[:, 1].max():.1f}; "
          f"extremes {a[:, 2].min():+.1f} / {a[:, 3].max():+.1f} us")
