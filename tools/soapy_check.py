#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Headless check of the SoapySDR "wsdr" module on hardware.

Opens driver=wsdr, prints the advertised capabilities, streams CS16 at --freq while it exercises a
retune (20 MHz up and back) and a gain change, then closes and re-opens to test teardown. Writes the
uninterrupted first segment as PREFIX.cs16 + PREFIX.json for tools/stream_check.py.
Usage: SOAPY_SDR_PLUGIN_PATH=build-soapy tools/soapy_check.py [--seconds 20] [--rate 2.5e6] [--out PREFIX]
       [--args driver=wsdr,pid=0xc812] [--channels 0,1]   (two channels: ch 1 goes to PREFIX-b.cs16)
       [--freq 5180e6]   (the retune goes 20 MHz up and back)
"""
import argparse
import json
import time

import numpy as np
import SoapySDR
from SoapySDR import SOAPY_SDR_CS16, SOAPY_SDR_OVERFLOW, SOAPY_SDR_RX, SOAPY_SDR_TIMEOUT

ap = argparse.ArgumentParser()
ap.add_argument("--seconds", type=float, default=20)
ap.add_argument("--rate", type=float, default=2.5e6)
ap.add_argument("--out")
ap.add_argument("--args", default="driver=wsdr")
ap.add_argument("--channels", default="0")
ap.add_argument("--freq", type=float, default=5180e6)
a = ap.parse_args()
CH = [int(c) for c in a.channels.split(",")]


def stream(dev, seconds, events=(), keep=None):
    st = dev.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, CH)
    dev.activateStream(st)
    bufs = [np.empty(2 * 65536, np.int16) for _ in CH]
    n = over = timeouts = errors = 0
    t0 = time.monotonic()
    first = None
    ev = sorted(events)
    while time.monotonic() - t0 < seconds:
        el = time.monotonic() - t0
        while ev and el >= ev[0][0]:
            _, fn, label = ev.pop(0)
            fn()
            print(f"  t={el:5.2f}s {label} (samples so far {n})")
        r = dev.readStream(st, bufs, 65536, timeoutUs=500000)
        if r.ret > 0:
            if first is None:
                first = time.monotonic() - t0
            if keep is not None:
                keep.append([b[: 2 * r.ret].copy() for b in bufs])
            n += r.ret
            if r.flags & SOAPY_SDR_OVERFLOW:
                over += 1
        elif r.ret == SOAPY_SDR_OVERFLOW:
            over += 1
        elif r.ret == SOAPY_SDR_TIMEOUT:
            timeouts += 1
        else:
            errors += 1
            if errors > 20:
                break
    el = time.monotonic() - t0
    dev.deactivateStream(st)
    dev.closeStream(st)
    return {"samples": n, "seconds": round(el, 3), "first_sample_s": round(first or -1, 3),
            "rate_avg": round(n / (el - (first or 0))) if el > (first or 0) else 0,
            "overflows": over, "timeouts": timeouts, "errors": errors}


res = {}
dev = SoapySDR.Device(a.args)  # a string: a plain dict hits a python3-soapysdr 0.8.1 overload quirk
res["info"] = {
    "hw": dev.getHardwareKey(), "rates": list(dev.listSampleRates(SOAPY_SDR_RX, 0)),
    "freq_ranges": [str(r) for r in dev.getFrequencyRange(SOAPY_SDR_RX, 0)],
    "gains": list(dev.listGains(SOAPY_SDR_RX, 0)), "gain_range": str(dev.getGainRange(SOAPY_SDR_RX, 0)),
    "has_agc": dev.hasGainMode(SOAPY_SDR_RX, 0), "formats": list(dev.getStreamFormats(SOAPY_SDR_RX, 0)),
    "channels": dev.getNumChannels(SOAPY_SDR_RX), "hw_info": dict(dev.getHardwareInfo()),
}
print(json.dumps(res["info"]))
dev.setSampleRate(SOAPY_SDR_RX, 0, a.rate)
dev.setFrequency(SOAPY_SDR_RX, 0, a.freq)
dev.setGainMode(SOAPY_SDR_RX, 0, False)
dev.setGain(SOAPY_SDR_RX, 0, 30)
print("read back:", dev.getFrequency(SOAPY_SDR_RX, 0), dev.getSampleRate(SOAPY_SDR_RX, 0), dev.getGain(SOAPY_SDR_RX, 0))

keep = []
print("segment 1: uninterrupted capture")
res["clean"] = stream(dev, a.seconds, keep=keep)
print(json.dumps(res["clean"]))
print("segment 2: retune + gain change while streaming")
res["changes"] = stream(dev, 8, events=[
    (2, lambda: dev.setFrequency(SOAPY_SDR_RX, 0, a.freq + 20e6), "freq +20 MHz"),
    (4, lambda: dev.setFrequency(SOAPY_SDR_RX, 0, a.freq), "freq back"),
    (6, lambda: dev.setGain(SOAPY_SDR_RX, 0, 20), "gain 20 dB")])
print(json.dumps(res["changes"]))
del dev
print("segment 3: re-open after teardown")
dev = SoapySDR.Device(a.args)  # a string: a plain dict hits a python3-soapysdr 0.8.1 overload quirk
dev.setSampleRate(SOAPY_SDR_RX, 0, a.rate)
dev.setFrequency(SOAPY_SDR_RX, 0, a.freq)
res["reopen"] = stream(dev, 3)
print(json.dumps(res["reopen"]))
del dev

if a.out and keep:
    for k in range(len(CH)):
        np.concatenate([b[k] for b in keep]).astype("<i2").tofile(a.out + ("-b" if k else "") + ".cs16")
    json.dump({"sample_rate": a.rate, "source": "soapy wsdr", "result": res}, open(a.out + ".json", "w"))
print(json.dumps(res))
