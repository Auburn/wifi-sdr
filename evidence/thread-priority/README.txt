Stream thread priority under full CPU load (2026-12-17/18). One 8812BU switched to USB 3 (bus 8, xHCI IRQ 47 on
CPU 4, irqbalance off), Ryzen 5 7640HS (12 threads), Linux 7.0, wsdr_rxtest (the Receiver) at 40 MS/s on
5190 MHz. Load: 12 shell busy loops. Run from the repo root.

ab2.sh / ab2.out: 60 s arms, 2 reps: idle, idle + /dev/cpu_dma_latency held at 0, load, load + latency hold,
  load with rxtest off the IRQ's CPU (taskset 0-3,5-11), both. load-lat1 is spoiled: a compile ran during it
  (load average 22 at the next arm).
ab3.sh / ab3.out: 45 s arms under load, 3 reps interleaved: as is, nice -10, SCHED_FIFO 10 (chrt), off the IRQ CPU.
ab4.sh / ab4.out: 45 s arms under load, 3 reps interleaved, this branch's Receiver: build/wsdr_rxtest (no
  capability: the stderr note) against a copy with setcap cap_sys_nice+ep (the worker at SCHED_FIFO 10; the
  "thread" lines are ps -L 8 s into the run: class, rtprio, nice). Another session's MT7922 SDR ran beside it
  (PCIe and CPU load in bursts), on both arms alike.
