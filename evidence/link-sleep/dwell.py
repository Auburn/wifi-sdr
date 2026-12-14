#!/usr/bin/env python3
# dwell.py <pci> <xhc_port> <seconds>: sample PORTSC.PLS as fast as possible, report per-state dwell times (us)
import sys, os, mmap, struct, time
pci, port, secs = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
fd = os.open(f"/sys/bus/pci/devices/{pci}/resource0", os.O_RDONLY)
m = mmap.mmap(fd, 0x2000, mmap.MAP_SHARED, mmap.PROT_READ)
off = m[0] + 0x400 + 0x10 * (port - 1)
PLS = {0:"U0",1:"U1",2:"U2",3:"U3",4:"Disabled",5:"RxDetect",6:"Inactive",7:"Polling",8:"Recovery",9:"HotReset"}
un = struct.Struct("<I").unpack_from
pc = time.perf_counter
runs = {}; seq = []
t0 = pc(); end = t0 + secs; cur = None; ts = t0; n = 0
while True:
    t = pc()
    if t >= end: break
    s = (un(m, off)[0] >> 5) & 15; n += 1
    if s != cur:
        if cur is not None:
            runs.setdefault(cur, []).append((t - ts) * 1e6)
            if len(seq) < 40: seq.append(f"{PLS.get(cur,cur)}:{(t-ts)*1e6:.0f}")
        cur = s; ts = t
print(f"samples={n} ({secs*1e6/n:.1f} us each)")
for s, d in sorted(runs.items()):
    d.sort(); tot = sum(d)
    print(f"  {PLS.get(s,s):9s} n={len(d):6d} total={tot/1e3:8.1f} ms  min/p50/p90/max = {d[0]:.0f}/{d[len(d)//2]:.0f}/{d[int(len(d)*0.9)]:.0f}/{d[-1]:.0f} us")
print("  first:", " ".join(seq))
