#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Send one burst through the SoapySDR "wsdr" module (MT7922 with transmit allowed; 5805 MHz, at most 8 s:
owner-approved tests only).
Usage: SOAPY_SDR_PLUGIN_PATH=build-soapy tools/soapy_tx.py FILE.cs16 RATE [--gain DB] [--cf32] [--args driver=wsdr,pid=0x0616]
"""
import argparse
import sys

import numpy as np
import SoapySDR
from SoapySDR import SOAPY_SDR_CF32, SOAPY_SDR_CS16, SOAPY_SDR_END_BURST, SOAPY_SDR_TX

ap = argparse.ArgumentParser()
ap.add_argument("file")
ap.add_argument("rate", type=float)
ap.add_argument("--gain", type=float, default=0)  # 0: the lowest power
ap.add_argument("--cf32", action="store_true")
ap.add_argument("--args", default="driver=wsdr,pid=0x0616")
a = ap.parse_args()
x = np.fromfile(a.file, "<i2")
if a.cf32:
    x = x.astype(np.float32) / 32767
dev = SoapySDR.Device(a.args)
if not dev.getNumChannels(SOAPY_SDR_TX):
    sys.exit("this device does not transmit")
dev.setSampleRate(SOAPY_SDR_TX, 0, a.rate)
dev.setFrequency(SOAPY_SDR_TX, 0, 5805e6)
dev.setGain(SOAPY_SDR_TX, 0, a.gain)
st = dev.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32 if a.cf32 else SOAPY_SDR_CS16, [0])
dev.activateStream(st)
n, step, ok = len(x) // 2, 65536, True
for k in range(0, n, step):
    m = min(step, n - k)
    r = dev.writeStream(st, [x[2 * k:2 * (k + m)]], m, SOAPY_SDR_END_BURST if k + m == n else 0)
    if r.ret != m:
        ok = False
        print("writeStream:", r.ret)
        break
s = dev.readStreamStatus(st, timeoutUs=0)
print("burst status:", s.ret, "flags", s.flags)
dev.deactivateStream(st)
dev.closeStream(st)
sys.exit(not ok or s.ret != 0 or not s.flags & SOAPY_SDR_END_BURST)
