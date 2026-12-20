#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Send a file through the SoapySDR "wsdr" module (MT7922 with transmit allowed: owner-approved tests only).
Usage: SOAPY_SDR_PLUGIN_PATH=build-soapy tools/soapy_tx.py FILE.cs16 RATE [--mhz 5805] [--gain DB] [--cf32] [--args driver=wsdr,pid=0x0616]
"""
import argparse
import sys

import numpy as np
import SoapySDR
from SoapySDR import SOAPY_SDR_CF32, SOAPY_SDR_CS16, SOAPY_SDR_TX, SOAPY_SDR_UNDERFLOW

ap = argparse.ArgumentParser()
ap.add_argument("file")
ap.add_argument("rate", type=float)
ap.add_argument("--mhz", type=float, default=5805)  # or 2422, 2437, 2452, 5745, 5765, 5785, 5825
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
dev.setFrequency(SOAPY_SDR_TX, 0, a.mhz * 1e6)
dev.setGain(SOAPY_SDR_TX, 0, a.gain)
st = dev.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32 if a.cf32 else SOAPY_SDR_CS16, [0])
dev.activateStream(st)
n, k, bad = len(x) // 2, 0, 0
while k < n:
    r = dev.writeStream(st, [x[2 * k:2 * (k + 65536)]], min(65536, n - k), timeoutUs=3000000)
    if r.ret == SOAPY_SDR_UNDERFLOW:
        print("samples lost before", k)
        bad = 1
    elif r.ret <= 0:
        print("writeStream:", r.ret)
        bad = 1
        break
    else:
        k += r.ret
r = dev.deactivateStream(st)  # (sends what is left first)
print("sent" if r == 0 and not bad else f"not all sent ({r})")
dev.closeStream(st)
sys.exit(bool(bad or r))
