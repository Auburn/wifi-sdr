#!/usr/bin/env bash
# Thread priority under full CPU load: 40 MS/s, bus-8 8812BU, SECS per arm, interleaved reps.
T=${T:-build/wsdr_rxtest}
SECS=${SECS:-45}
ARGS="--pid 0xb812 --bus 8 --port 1 --freq 5190e6 --rate 1 --seconds $SECS"
LOADPIDS=()
load_on()  { for i in $(seq 12); do (while :; do :; done) & LOADPIDS+=($!); done; }
load_off() { kill "${LOADPIDS[@]}" 2>/dev/null; wait "${LOADPIDS[@]}" 2>/dev/null; LOADPIDS=(); }
run() { local name=$1; shift; echo "== $name $(date +%T) load=$(cut -d' ' -f1 /proc/loadavg)"
  load_on; "$@" $T $ARGS > $name.log 2>$name.err; load_off; grep '"ev":"rxtest"' $name.log; sleep 3; }
for rep in 1 2 3; do
run p-base$rep env
run p-nice$rep sudo -n nice -n -10
run p-fifo$rep sudo -n chrt -f 10
run p-cpu$rep taskset -c 0-3,5-11
done
