#!/usr/bin/env bash
SECS=45  # run from the repo root; build/wsdr_rxtest_cap = a copy with setcap cap_sys_nice+ep (not on a nosuid mount)
ARGS="--pid 0xb812 --bus 8 --port 1 --freq 5190e6 --rate 1 --seconds $SECS"
LOADPIDS=()
load_on()  { for i in $(seq 12); do (while :; do :; done) & LOADPIDS+=($!); done; }
load_off() { kill "${LOADPIDS[@]}" 2>/dev/null; wait "${LOADPIDS[@]}" 2>/dev/null; LOADPIDS=(); }
run() { local name=$1 bin=$2; echo "== $name $(date +%T)"
  load_on; $bin $ARGS > $name.log 2>$name.err & P=$!; sleep 8
  ps -L -o tid,cls,rtprio,ni,comm -p $P | awk 'NR>1{print "   thread",$2,$3,$4}' | sort | uniq -c
  wait $P; load_off; grep '"ev":"rxtest"' $name.log; grep -h 'normal priority' $name.err | head -1; sleep 3; }
for rep in 1 2 3; do run r-nocap$rep build/wsdr_rxtest; run r-cap$rep build/wsdr_rxtest_cap; done
