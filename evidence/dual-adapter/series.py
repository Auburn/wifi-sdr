#!/usr/bin/env python3
"""Record both adapters for a few seconds every PERIOD s and run tools/pair_check.py on each pair.
  series.py OUTDIR N PERIOD_S FREQ_HZ [SECONDS] [RATE_SEL] [A_BUS B_BUS]
Writes OUTDIR/NN.txt (pair_check's output), NN.csv, NN-a.log / NN-b.log (wsdr_rxtest). The IQ goes to /dev/shm."""
import os, subprocess, sys, time

out, n, period, freq = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]), sys.argv[4]
secs = sys.argv[5] if len(sys.argv) > 5 else "3"
rate = sys.argv[6] if len(sys.argv) > 6 else "1"
buses = sys.argv[7:9] if len(sys.argv) > 8 else ["6", "8"]
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
shm = "/dev/shm/wsdr-dual"
os.makedirs(out, exist_ok=True)
os.makedirs(shm, exist_ok=True)
t0 = time.time()
for k in range(n):
    time.sleep(max(0, t0 + k * period - time.time()))
    procs = []
    for name, bus in zip("ab", buses):
        log = open(f"{out}/{k:02d}-{name}.log", "w")
        procs.append(subprocess.Popen([f"{root}/build/wsdr_rxtest", "--pid", "0xb812", "--bus", bus, "--port", "1", "--rate", rate,
                                       "--freq", freq, "--seconds", secs, "--rec", f"{shm}/{name}", "--rec-format", "cs16"],
                                      stdout=log, stderr=subprocess.STDOUT))
    for p in procs:
        p.wait()
    r = subprocess.run([sys.executable, f"{root}/tools/pair_check.py", f"{shm}/a", f"{shm}/b", "--csv", f"{out}/{k:02d}.csv"],
                       capture_output=True, text=True)
    open(f"{out}/{k:02d}.txt", "w").write(f"# t {time.time() - t0:.0f} s\n" + r.stdout + r.stderr)
    print(k, round(time.time() - t0), r.stdout.strip().splitlines()[2:] if r.returncode == 0 else r.stderr.strip()[-200:], flush=True)
