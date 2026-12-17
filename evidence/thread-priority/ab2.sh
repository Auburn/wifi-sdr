#!/usr/bin/env bash
# Host-settings A/B through wsdr::Receiver (wsdr_rxtest): 40 MS/s, bus-8 8812BU, SECS per arm.
T=${T:-build/wsdr_rxtest}
SECS=${SECS:-60}
ARGS="--pid 0xb812 --bus 8 --port 1 --freq 5190e6 --rate 1 --seconds $SECS"
LOADPIDS=()
load_on()  { for i in $(seq 12); do (while :; do :; done) & LOADPIDS+=($!); done; }
load_off() { kill "${LOADPIDS[@]}" 2>/dev/null; wait "${LOADPIDS[@]}" 2>/dev/null; LOADPIDS=(); }
lat_on()   { sudo -n python3 -c 'import os,struct,time; f=os.open("/dev/cpu_dma_latency",os.O_WRONLY); os.write(f,struct.pack("i",0)); time.sleep(100000)' & sleep 1; }
lat_off()  { sudo -n pkill -f 'cpu_dma_latency'; sleep 0.5; }
run() { local name=$1; shift; echo "== $name $(date +%T) load=$(cut -d' ' -f1 /proc/loadavg)"
  "$@" $T $ARGS > $name.log 2>$name.err; grep '"ev":"rxtest"' $name.log; sleep 3; }
for rep in ${REPS:-1 2}; do
run idle-base$rep env
lat_on; run idle-lat$rep env; lat_off
load_on; run load-base$rep env; load_off
load_on; lat_on; run load-lat$rep env; lat_off; load_off
load_on; run load-cpu$rep taskset -c 0-3,5-11; load_off
load_on; lat_on; run load-lat-cpu$rep taskset -c 0-3,5-11; lat_off; load_off
done
