#!/usr/bin/env python3
# lpm.py get|set <pci> <xhc_port> [<bus> <rh_port> <u1> <u2>] [--hold SECONDS]
#   get: print PORTSC / PORTPMSC / PORTLI of xHC port <xhc_port> (1-based), read-only MMIO.
#   set: SetPortFeature(PORT_U1_TIMEOUT / PORT_U2_TIMEOUT) on root hub <bus>, port <rh_port>
#        (the kernel's own xhci_hub_control path); with --hold, repeat every 100 ms (a port reset clears them).
import sys, os, mmap, struct, fcntl, time, ctypes

def regs(pci, port):
    fd = os.open(f"/sys/bus/pci/devices/{pci}/resource0", os.O_RDONLY)
    m = mmap.mmap(fd, 0x2000, mmap.MAP_SHARED, mmap.PROT_READ)
    caplen = m[0]
    base = caplen + 0x400 + 0x10 * (port - 1)
    sc, pmsc, li = struct.unpack_from("<III", m, base)
    m.close(); os.close(fd)
    return sc, pmsc, li

PLS = {0:"U0",1:"U1",2:"U2",3:"U3",4:"Disabled",5:"RxDetect",6:"Inactive",7:"Polling",8:"Recovery",9:"HotReset",10:"Compliance",11:"Test",15:"Resume"}
def show(pci, port):
    sc, pmsc, li = regs(pci, port)
    return f"portsc={sc:08x} link={PLS.get((sc>>5)&15,'?')} pmsc={pmsc:08x} u1={pmsc&0xff} u2={(pmsc>>8)&0xff} fla={(pmsc>>16)&1} lec={li&0xffff}"

class Ctrl(ctypes.Structure):
    _fields_ = [("bRequestType", ctypes.c_uint8), ("bRequest", ctypes.c_uint8), ("wValue", ctypes.c_uint16),
                ("wIndex", ctypes.c_uint16), ("wLength", ctypes.c_uint16), ("timeout", ctypes.c_uint32),
                ("data", ctypes.c_void_p)]
USBDEVFS_CONTROL = 0xC0185500
def set_feat(bus, rh_port, feat, val):
    fd = os.open(f"/dev/bus/usb/{bus:03d}/001", os.O_RDWR)
    c = Ctrl(0x23, 3, feat, (val << 8) | rh_port, 0, 1000, None)
    try:
        fcntl.ioctl(fd, USBDEVFS_CONTROL, c)
    finally:
        os.close(fd)

a = sys.argv[1:]
hold = 0.0
if "--hold" in a:
    i = a.index("--hold"); hold = float(a[i+1]); del a[i:i+2]
if a[0] == "get":
    print(show(a[1], int(a[2])))
elif a[0] == "set":
    pci, port, bus, rhp, u1, u2 = a[1], int(a[2]), int(a[3]), int(a[4]), int(a[5]), int(a[6])
    end = time.time() + hold
    while True:
        set_feat(bus, rhp, 23, u1); set_feat(bus, rhp, 24, u2)
        if time.time() >= end: break
        time.sleep(0.1)
    print(show(pci, port))
elif a[0] == "watch":  # sample the link state: watch <pci> <port> <seconds>
    n = {}; end = time.time() + float(a[3])
    while time.time() < end:
        sc, pmsc, li = regs(a[1], int(a[2]))
        k = PLS.get((sc>>5)&15,'?'); n[k] = n.get(k, 0) + 1
    print(n, show(a[1], int(a[2])))
