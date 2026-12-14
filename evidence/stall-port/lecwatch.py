#!/usr/bin/env python3
# lecwatch.py <pci> <xhc_port> <seconds>: the port's link error count (PORTLI), read every 0.5 ms; logs each change
import sys, os, mmap, struct, time
pci, port, secs = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
fd = os.open(f"/sys/bus/pci/devices/{pci}/resource0", os.O_RDONLY)
m = mmap.mmap(fd, 0x2000, mmap.MAP_SHARED, mmap.PROT_READ)
off = m[0] + 0x400 + 0x10 * (port - 1)
un = struct.Struct("<I").unpack_from
end = time.monotonic() + secs; lec = un(m, off + 8)[0] & 0xffff
print(f"start t={time.monotonic():.6f} lec={lec}", flush=True)
while time.monotonic() < end:
    time.sleep(0.0005)
    l = un(m, off + 8)[0] & 0xffff
    if l != lec:
        print(f"t={time.monotonic():.6f} lec {lec} -> {l}", flush=True); lec = l
print(f"end t={time.monotonic():.6f} lec={lec}", flush=True)
