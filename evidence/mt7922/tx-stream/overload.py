# wifi-sdr evidence: more samples than 5 MS/s can take, through the Soapy transmit stream and GNU Radio, with nothing on air.
#   SDR mode up with SDR_TX=1, then debugfs tx_dry=Y (checked before every step);  sudo SOAPY_SDR_PLUGIN_PATH=build-soapy python3 overload.py
import os, re, subprocess, sys, time, numpy as np
D='/sys/kernel/debug/mt7921_sdr/tx_dry'
def dry():
    if open(D).read().strip()!='Y': sys.exit('NOT DRY, stopping')
open(D,'w').write('Y'); dry()
import SoapySDR; from SoapySDR import *
def kern(): l=[l for l in subprocess.run(['dmesg'],capture_output=True,text=True).stdout.splitlines() if 'tx stream stopped' in l][-1]; return list(map(int,re.search(r'end (\d+)\): (\d+) samples, (\d+) gaps',l).groups()))
bad=0
def check(n,ok,*m):
    global bad; bad+=not ok; print(time.strftime('%T'),'ok  ' if ok else 'FAIL',n,*m,flush=True)
dev=SoapySDR.Device('driver=wsdr,pid=0x0616'); dev.setSampleRate(SOAPY_SDR_TX,0,5e6)
x=(np.random.default_rng(1).integers(-8000,8000,2*131072)/32768).astype(np.float32); st=dev.setupStream(SOAPY_SDR_TX,SOAPY_SDR_CF32,[0])
for tmo in (500000,1000,0):
    dry(); rng=np.random.default_rng(2); dev.activateStream(st); tot=0; full=0; longest=0; t0=time.time()
    for _ in range(500):                                    # packets as fast as they can be written, 2 to 10 ms each
        n=int(rng.integers(10000,50000)); k=0
        while k<n:
            t=time.time(); r=dev.writeStream(st,[x[2*k:2*n]],n-k,SOAPY_SDR_END_BURST,timeoutUs=tmo).ret; longest=max(longest,time.time()-t)
            if r==SOAPY_SDR_TIMEOUT: full+=1
            elif r<=0: sys.exit(f'writeStream {r}')
            else: k+=r
        tot+=n
    w=time.time()-t0; d=dev.deactivateStream(st); t=time.time()-t0
    check(f'500 packets without a pause, timeout {tmo} us',d==0 and kern()==[1,tot,0] and abs(t-tot/5e6)<.1,f'{tot} samples = {tot/5e6:.3f} s, written in {w:.3f} s, sent after {t:.3f} s, {full} times no room, longest call {longest*1e3:.0f} ms, [end, samples, gaps] {kern()}')
dev.closeStream(st); del dev; dry()
code='''
import random, time, numpy as np, pmt
from gnuradio import gr, soapy, pdu
rnd=random.Random(4); tb=gr.top_block(); s=pdu.pdu_to_tagged_stream(gr.types.complex_t,"packet_len"); s.set_min_output_buffer(262144); s.set_blkd_input_timer_value(1)  # ms; without it GNU Radio itself looks at its waiting packets only now and then once its buffer was full
k=soapy.sink("driver=wsdr,pid=0x0616","fc32",1,"","",[""],[""]); k.set_sample_rate(0,5e6); k.set_frequency(0,5805e6); k.set_gain(0,0); tb.connect(s,k)
post=lambda p,m: s.to_basic_block()._post(pmt.intern(p),m); v={n:pmt.init_c32vector(n,[.1]*n) for n in (20000,50000,100000)}
a=time.time(); tb.start(); tot=0; n=0; late=0
while time.time()<a+3: m=rnd.choice(list(v)); post("pdus",pmt.cons(pmt.make_dict(),v[m])); tot+=m; n+=1; time.sleep(m/15e6)     # three times as much as fits
b=time.time()-a; time.sleep(max(0,tot/5e6-b)+.7); post("system",pmt.cons(pmt.intern("done"),pmt.from_long(1))); tb.wait(); print("SENT",n,tot,round(b,2))
'''
p=subprocess.run([sys.executable,'-c',code],capture_output=True,text=True,timeout=60,env=dict(os.environ,HOME='/tmp')); w=re.search(r'SENT (\d+) (\d+) (\S+)',p.stdout); dry()
if p.returncode or not w: check('GNU Radio',False,p.stderr[-400:])
else: n,tot=int(w[1]),int(w[2]); k=kern(); check('GNU Radio, packets 3 times too fast for 3 s',k[:2]==[1,tot],f'{n} packets, {tot} samples = {tot/5e6:.2f} s, posted in {w[3]} s, [end, samples, gaps] {k}')
print('all pass' if not bad else f'{bad} FAILED'); sys.exit(bool(bad))
