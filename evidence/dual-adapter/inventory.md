# Dual-adapter trials: inventory (2026-12-14)

**Host:** AMD Ryzen 5 7640HS (12 threads), Linux 7.0.0-48, 27 GB RAM. Clock: systemd-timesyncd, synchronised
(offset +1.5 ms, jitter 3.4 ms at the time; no chrony). Both adapters are on this one host, so its clock error
is common to both and does not enter the comparison between them.

**Code:** wifi-sdr `main` a0e48ea + this branch; devourer submodule aa669e8.

**USB 3 ports** (each xHCI has one USB 3 root port in reach):

| Bus (USB 3) | xHCI | Today |
|---|---|---|
| 2 | 65:00.3 (1022:15b9) | no RX-DMA stall in the morning's runs, link error count 0; not used in these trials |
| 6 | 67:00.3 (1022:15c0) | **stalls**: 58-68 RX-DMA stalls in 240 s at 40 MS/s, ~5 link errors a minute (evidence/stall-port/) |
| 8 | 67:00.4 (1022:15c1) | rare stalls: 2-7 RX-DMA pulses and one unfreed stall in a run of 10-30 min (h1/) |

**Adapters** (both RTL8812BU 0bda:b812, RTL8822B, USB 3 5000M, paths A + B):

| Name here | efuse MAC | Port in these runs |
|---|---|---|
| A | 40:a5:ef:51:56:61 | bus 6 port 1 (the stalling port: its restarts and pulses in the logs are the port's) |
| B | 98:6e:e8:20:8a:be | bus 8 port 1 |

No 8812CU or 8812EU attached.

**Signal sources (passive only, nothing was transmitted):** access points on channel 36 (80 MHz wide, primary
5180 MHz; several BSSIDs, medium to strong), channel 149 (strong), and 2.4 GHz channels 1 (strong) and 11.

**Tools:** `build/wsdr_rxtest --rec` (one process per adapter), `tools/pair_check.py`, `series.py` here.

Later the same day (from 16:46 local) the adapters were replugged: B (98:6e:e8:20:8a:be) on bus 2 port 1, A
(40:a5:ef:51:56:61) on bus 8 port 1, both switched to USB 3 with `wsdr_usbmode`. The ELRS recordings (`elrs/`)
and the fault-free 30 min pair (`h1/bus2-30min.log`, `h1/bus8-with-bus2-30min.log`) are from this layout.
