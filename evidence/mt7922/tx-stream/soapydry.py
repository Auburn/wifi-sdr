# wifi-sdr evidence: the Soapy transmit stream on the MT7922 with nothing on air. SDR mode up with SDR_TX=1, then debugfs tx_dry=Y (checked before every step).
#   sudo SOAPY_SDR_PLUGIN_PATH=build-soapy python3 soapydry.py WIFI_SDR_DIR
import os, subprocess, sys, time, numpy as np
D='/sys/kernel/debug/mt7921_sdr/tx_dry'; W=sys.argv[1]; sys.path.insert(0,W)
def dry():
    if open(D).read().strip()!='Y': sys.exit('NOT DRY, stopping')
open(D,'w').write('Y'); dry()
import SoapySDR; from SoapySDR import *
def kern(): return [l.split('sdr: ')[1] for l in subprocess.run(['dmesg'],capture_output=True,text=True).stdout.splitlines() if 'tx stream stopped' in l][-1]
bad=0
def check(n,ok,*m):
    global bad; bad+=not ok; print(time.strftime('%T'),'ok  ' if ok else 'FAIL',n,*m,flush=True)
dev=SoapySDR.Device('driver=wsdr,pid=0x0616'); check('one TX channel',dev.getNumChannels(SOAPY_SDR_TX)==1)
rng=np.random.default_rng(1); x=rng.integers(-8000,8000,2*65536,dtype=np.int16); xf=(x/32768).astype(np.float32)
def put(st,buf,n,f=0):
    k=0
    while k<n:
        r=dev.writeStream(st,[buf[2*k:]],n-k,f,timeoutUs=500000)
        if r.ret<=0: return r.ret
        k+=r.ret
    return k
for rate in (5e6,1e6):
    for fmt,buf in ((SOAPY_SDR_CS16,x),(SOAPY_SDR_CF32,xf)):
        dry(); dev.setSampleRate(SOAPY_SDR_TX,0,rate); st=dev.setupStream(SOAPY_SDR_TX,fmt,[0]); a=dev.activateStream(st); n=int(rate*5/65536); t=time.time(); bad_w=sum(put(st,buf,65536)!=65536 for _ in range(n)); d=dev.deactivateStream(st); t=time.time()-t; dev.closeStream(st)
        check(f'continuous 5 s {fmt} {rate:.0f}/s',a==0 and d==0 and bad_w==0 and f'{n*65536} samples, 0 gaps' in kern(),f'{t:.2f} s,',kern())
dry(); dev.setSampleRate(SOAPY_SDR_TX,0,5e6); st=dev.setupStream(SOAPY_SDR_TX,SOAPY_SDR_CF32,[0]); dev.activateStream(st); tot=0
for k in range(60): n=int(rng.integers(1,40000)); tot+=n; put(st,xf,n,SOAPY_SDR_END_BURST); time.sleep(.02+n/5e6)
d=dev.deactivateStream(st); check('60 packets with END_BURST',d==0 and f'{tot} samples, 59 gaps' in kern(),kern())
dry(); dev.activateStream(st); d=dev.deactivateStream(st); check('activated, nothing written',d==0)
dry(); dev.activateStream(st); put(st,xf,65536); time.sleep(10.5); dry(); r=put(st,xf,65536); k1=kern(); d=dev.deactivateStream(st); check('10.5 s of nothing: starts again',r==65536 and d==0 and 'end 6' in k1,k1)
dry(); dev.activateStream(st); [put(st,xf,65536) for _ in range(40)]
tid=subprocess.run(['pgrep','-x','sdr_tx'],capture_output=True,text=True).stdout.split()[0]; subprocess.run(['taskset','-pc','11',tid],capture_output=True)
subprocess.run(['taskset','-c','11','chrt','-f','90',sys.executable,'-I','-c','import time\nt=time.monotonic()+.04\nwhile time.monotonic()<t: pass'])
dry(); r=[put(st,xf,65536) for _ in range(20)]; k1=kern(); d=dev.deactivateStream(st); check('feeder held up: UNDERFLOW once, goes on',sum(v==SOAPY_SDR_UNDERFLOW for v in r)==1 and sum(v==65536 for v in r)==19 and d==0 and 'end 4' in k1,sorted(set(r)),d,k1)
import threading
for k in range(5):                                          # deactivate while another thread writes: must stay off
    dry(); dev.activateStream(st); res=[]; th=threading.Thread(target=lambda: [res.append(put(st,xf,65536)) for _ in range(60)]); th.start(); time.sleep(.3); d=dev.deactivateStream(st); n1=subprocess.run(['dmesg'],capture_output=True,text=True).stdout.count('tx stream started'); th.join(); n2=subprocess.run(['dmesg'],capture_output=True,text=True).stdout.count('tx stream started')
    check('deactivated from another thread, stays off',d==0 and n1==n2 and SOAPY_SDR_STREAM_ERROR in res and not subprocess.run(['pgrep','-x','sdr_tx'],capture_output=True).stdout)
rx=dev.setupStream(SOAPY_SDR_RX,SOAPY_SDR_CF32,[0]); dev.activateStream(st); a=dev.activateStream(rx); dev.deactivateStream(st); check('RX refused while TX is active',a<0,a)
dev.setFrequency(SOAPY_SDR_RX,0,5805e6); dev.setSampleRate(SOAPY_SDR_RX,0,40e6); a=dev.activateStream(rx); b=np.zeros(2*65536,np.float32); got=0; t=time.time()
while got<40e6 and time.time()<t+8:
    r=dev.readStream(rx,[b],65536,timeoutUs=500000); got+=max(0,r.ret)
c=dev.activateStream(st); dev.deactivateStream(rx); dev.closeStream(rx); check('receives after that, TX refused meanwhile',a==0 and got>=40e6 and c<0 and np.abs(b).mean()>0,got,c)
s2=dev.activateStream(st); put(st,xf,65536); dev.closeStream(st); st=dev.setupStream(SOAPY_SDR_RX,SOAPY_SDR_CF32,[0]); a=dev.activateStream(st); dev.deactivateStream(st); check('closed without deactivate, RX works',a==0,a)
dev.closeStream(st); del dev; dry()
code='''
from gnuradio import gr, analog, soapy, blocks
import time
tb=gr.top_block(); s=analog.sig_source_c(5e6,analog.GR_COS_WAVE,5e5,.2,0); h=blocks.head(gr.sizeof_gr_complex,50000000)
k=soapy.sink("driver=wsdr,pid=0x0616","fc32",1,"","",[""],[""]); k.set_sample_rate(0,5e6); k.set_frequency(0,5805e6); k.set_gain(0,0); tb.connect(s,h,k); t=time.time(); tb.run(); print("flowgraph",round(time.time()-t,2),"s")
'''
p=subprocess.run([sys.executable,'-c',code],capture_output=True,text=True,timeout=60,env=dict(os.environ,HOME='/tmp')); check('GNU Radio soapy.sink, 10 s',p.returncode==0 and '50000000 samples, 0 gaps' in kern(),p.stdout.strip()[-200:],p.stderr.strip()[-300:],kern()); dry()
print('all pass' if not bad else f'{bad} FAILED'); sys.exit(bool(bad))
