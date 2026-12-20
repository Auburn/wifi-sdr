# wifi-sdr evidence: the TX channel of the Soapy module at 2422 to 2452 and 5745 to 5825 MHz, with NOTHING ON AIR: SDR mode up with SDR_TX=1 (else there is no TX channel), then debugfs tx_dry=Y,
# checked before every stream.   sudo SOAPY_SDR_PLUGIN_PATH=build-soapy python3 soapych.py new|old      old: an mt-wifi-sdr module without the 2.4 GHz channels (c331acb)
import os, re, subprocess, sys, time, numpy as np
D = '/sys/kernel/debug/mt7921_sdr/'; OLD = sys.argv[1] == 'old'; ALL = [2422e6, 2437e6, 2452e6, 5745e6, 5765e6, 5785e6, 5805e6, 5825e6]
def dry():
    if open(D + 'tx_dry').read().strip() != 'Y': sys.exit('NOT DRY, stopping')
open(D + 'tx_dry', 'w').write('Y'); dry()
import SoapySDR; from SoapySDR import *
bad = 0
def check(n, ok, *m): global bad; bad += not ok; print(time.strftime('%T'), 'ok  ' if ok else 'FAIL', n, *m, flush=True)
def tuned():                                                     # kHz, from the A-die
    with open(D + 'rf', 'w') as f: f.write('1 184')
    return int(open(D + 'rf').read().split()[-1], 16)
def kern(): l = [l for l in subprocess.run(['dmesg'], capture_output=True, text=True).stdout.splitlines() if 'tx stream stopped' in l][-1]; return list(map(int, re.search(r'end (\d+)\): (\d+) samples, (\d+) gaps', l).groups()))
dev = SoapySDR.Device('driver=wsdr,pid=0x0616'); x = np.zeros(2 * 131072, np.float32) + .1
check('default 5805 MHz, eight offered', dev.getFrequency(SOAPY_SDR_TX, 0) == 5805e6 and [(r.minimum(), r.maximum()) for r in dev.getFrequencyRange(SOAPY_SDR_TX, 0)] == [(f, f) for f in ALL])
def stream(n=20):
    """samples taken, or the error of the first writeStream"""
    dry(); st = dev.setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32, [0], {}); dev.activateStream(st); tot = 0
    while tot < n * 131072:
        r = dev.writeStream(st, [x], 131072, 0, timeoutUs=500000).ret
        if r < 0 and r != SOAPY_SDR_TIMEOUT: break
        tot += max(0, r)
    d = dev.deactivateStream(st); dev.closeStream(st); return tot, r, d
n, r, d = stream(); check('default: stream', kern() == [1, n, 0] and d == 0 and tuned() == 5805000, n, 'samples,', tuned(), 'kHz')
for f in ALL + ALL[::-1]:
    dev.setFrequency(SOAPY_SDR_TX, 0, f); n, r, d = stream()
    if OLD and f < 3e9: check(f'{f / 1e6:.0f} MHz refused by the old module', n == 0 and r == SOAPY_SDR_STREAM_ERROR, 'errno', r); continue
    check(f'{f / 1e6:.0f} MHz: stream', kern() == [1, n, 0] and n == 20 * 131072 and d == 0 and tuned() == f / 1e3 and dev.getFrequency(SOAPY_SDR_TX, 0) == f, n, 'samples,', tuned(), 'kHz')
dev.setFrequency(SOAPY_SDR_TX, 0, 5765e6)
for f in (5180e6, 5744e6, 5765.1e6, 5800e6, 5845e6, 2412e6, 0, float('nan')):
    try: dev.setFrequency(SOAPY_SDR_TX, 0, f); check(f'{f / 1e6:g} MHz refused', False)
    except Exception as e: check(f'{f / 1e6:g} MHz refused, still 5765', dev.getFrequency(SOAPY_SDR_TX, 0) == 5765e6, e)
dev.setFrequency(SOAPY_SDR_RX, 0, 5500e6); st = dev.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32, [0], {}); dev.activateStream(st); y = np.zeros(2 * 65536, np.float32); n = 0; t = time.time()
while time.time() < t + 1: n += max(0, dev.readStream(st, [y], 65536, timeoutUs=200000).ret)
dev.deactivateStream(st); dev.closeStream(st); check('receiving at 5500 MHz afterwards; TX frequency kept', n > 1e7 and y.any() and dev.getFrequency(SOAPY_SDR_TX, 0) == 5765e6, n, 'samples')
del dev; dry()
code = '''
from gnuradio import gr, analog, soapy, blocks
tb=gr.top_block(); s=analog.sig_source_c(5e6,analog.GR_COS_WAVE,5e5,.2,0); h=blocks.head(gr.sizeof_gr_complex,10000000)
k=soapy.sink("driver=wsdr,pid=0x0616","fc32",1,"","",[""],[""]); k.set_sample_rate(0,5e6); k.set_frequency(0,5785e6); k.set_gain(0,0); tb.connect(s,h,k); tb.run(); print("ran")
'''
if not OLD: p = subprocess.run([sys.executable, '-c', code], capture_output=True, text=True, timeout=40, env=dict(os.environ, HOME='/tmp')); dry(); check('GNU Radio at 5785 MHz', 'ran' in p.stdout and kern()[:2] == [1, 10000000] and tuned() == 5785000, kern(), tuned(), 'kHz', '' if 'ran' in p.stdout else p.stderr[-300:])
print('all pass' if not bad else f'{bad} FAILED'); sys.exit(bool(bad))
