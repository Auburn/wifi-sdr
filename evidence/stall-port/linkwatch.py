#!/usr/bin/env python3
# linkwatch.py <pci> <xhc_port> <seconds>: log every stretch the link is not in U0 (CLOCK_MONOTONIC, us long)
# and every change of the port's link error count (PORTLI).
import sys, os, mmap, struct, time
pci, port, secs = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
fd = os.open(f"/sys/bus/pci/devices/{pci}/resource0", os.O_RDONLY)
m = mmap.mmap(fd, 0x2000, mmap.MAP_SHARED, mmap.PROT_READ)
off = m[0] + 0x400 + 0x10 * (port - 1)
PLS = {0:"U0",1:"U1",2:"U2",3:"U3",4:"Disabled",5:"RxDetect",6:"Inactive",7:"Polling",8:"Recovery",9:"HotReset"}
un = struct.Struct("<I").unpack_from
mono = time.monotonic
end = mono() + secs; cur = 0; ts = 0.0; lec = un(m, off + 8)[0] & 0xffff; n = 0
print(f"start t={mono():.6f} lec={lec}", flush=True)
while True:
    s = (un(m, off)[0] >> 5) & 15
    if s != cur:
        t = mono()
        if cur != 0:
            print(f"t={ts:.6f} {PLS.get(cur,cur)} {(t-ts)*1e6:.0f}us -> {PLS.get(s,s)}", flush=True)
        cur = s; ts = t
    n += 1
    if n & 1023 == 0:
        l = un(m, off + 8)[0] & 0xffff
        t = mono()
        if l != lec:
            print(f"t={t:.6f} lec {lec} -> {l}", flush=True); lec = l
        if t >= end: break
print(f"end t={mono():.6f} lec={lec} reads={n}", flush=True)
