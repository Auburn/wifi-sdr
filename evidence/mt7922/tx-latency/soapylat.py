# wifi-sdr evidence: stream argument tx_ahead, the delay from writeStream to the air, with NOTHING ON AIR: SDR mode up with SDR_TX=1 (else there is no TX channel),
# then debugfs tx_dry=Y, checked before every step.  sudo SOAPY_SDR_PLUGIN_PATH=build-soapy python3 soapylat.py MT_WIFI_SDR_DIR
# Packets of 2 ms as fast as writeStream takes them. Without gaps a sample goes out (samples after it) / rate before the end, and the end is at most 6150 samples + the switch-off before
# deactivateStream returns, so the delays printed are too long by that.
import importlib.util, os, re, subprocess, sys, time, numpy as np
D='/sys/kernel/debug/mt7921_sdr/tx_dry'
def dry():
    if open(D).read().strip()!='Y': sys.exit('NOT DRY, stopping')
open(D,'w').write('Y'); dry()
m=importlib.util.spec_from_file_location('t',sys.argv[1]+'/tools/sdr_tx.py'); T=importlib.util.module_from_spec(m); m.loader.exec_module(T)
import SoapySDR; from SoapySDR import *
def kern(): l=[l for l in subprocess.run(['dmesg'],capture_output=True,text=True).stdout.splitlines() if 'tx stream stopped' in l][-1]; return list(map(int,re.search(r'end (\d+)\): (\d+) samples, (\d+) gaps',l).groups()))
bad=0
def check(n,ok,*m):
    global bad; bad+=not ok; print(time.strftime('%T'),'ok  ' if ok else 'FAIL',n,*m,flush=True)
good=T.quiet_cpus(); os.sched_setaffinity(0,good); print('CPUs',good,'load',open('/proc/loadavg').read().split()[0])
dev=SoapySDR.Device('driver=wsdr,pid=0x0616'); N=10000; x=np.zeros(2*N,np.float32)+.1
os.sched_setscheduler(0,os.SCHED_FIFO,os.sched_param(40))
check('2.5 MS/s listed',2.5e6 in dev.listSampleRates(SOAPY_SDR_TX,0))
for rate,ahead,ring in ((5e6,None,24576),(5e6,10000,24576),(5e6,4096,24576),(2.5e6,4096,18432),(1e6,4096,16384)):
    dry(); dev.setSampleRate(SOAPY_SDR_TX,0,rate); st=dev.setupStream(SOAPY_SDR_TX,SOAPY_SDR_CF32,[0],{} if ahead is None else {'tx_ahead':str(ahead)}); dev.activateStream(st); t=[]; tot=0
    while tot<3*rate:
        k=0
        while k<N:
            r=dev.writeStream(st,[x[2*k:]],N-k,0,timeoutUs=500000).ret
            if r<0 and r!=SOAPY_SDR_TIMEOUT: sys.exit(f'writeStream {r}')
            k+=max(0,r)
        tot+=N; t.append((time.monotonic(),tot))
    d=dev.deactivateStream(st); e=time.monotonic(); dev.closeStream(st); L=np.array([(e-(tot-c)/rate-u)*1e3 for u,c in t[len(t)//4:]]); most=((131072 if ahead is None else ahead)+N+ring)/rate*1e3; k=kern()
    check(f'{rate/1e6:g} MS/s, tx_ahead {ahead or "not set"}',d==0 and k==[1,tot,0] and L.max()<most+1+6.2e6/rate,f'delay median {np.median(L):.1f}, worst {L.max():.1f} ms (at most {most:.1f} + {1+6.2e6/rate:.1f}), [end, samples, gaps] {k}')
os.sched_setscheduler(0,os.SCHED_OTHER,os.sched_param(0))
for v in ('100','262145','4096abc','','-1'):
    try: dev.closeStream(dev.setupStream(SOAPY_SDR_TX,SOAPY_SDR_CF32,[0],{'tx_ahead':v})); check(f'tx_ahead "{v}" refused',False)
    except Exception as e: check(f'tx_ahead "{v}" refused',True,e)
del dev; dry()
code='''
import time
from gnuradio import gr, analog, soapy, blocks
tb=gr.top_block(); s=analog.sig_source_c(5e6,analog.GR_COS_WAVE,5e5,.2,0); h=blocks.head(gr.sizeof_gr_complex,15000000)
k=soapy.sink("driver=wsdr,pid=0x0616","fc32",1,"","tx_ahead=4096",[""],[""]); k.set_sample_rate(0,5e6); k.set_frequency(0,5805e6); k.set_gain(0,0); tb.connect(s,h,k)
gr.enable_realtime_scheduling(); t=time.time(); tb.run(); print("ran",round(time.time()-t,2),"s")
'''
p=subprocess.run([sys.executable,'-c',code],capture_output=True,text=True,timeout=60,env=dict(os.environ,HOME='/tmp')); w=re.search(r'ran \S+ s',p.stdout); dry(); k=kern() if w else None
check('GNU Radio with tx_ahead=4096, real-time scheduling',bool(w) and k==[1,15000000,0],w and w[0],'[end, samples, gaps]',k,'' if w else p.stderr[-300:])
print('all pass' if not bad else f'{bad} FAILED'); sys.exit(bool(bad))
