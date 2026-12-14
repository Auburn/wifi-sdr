# Two adapters at once: report (2026-12-14)

Scope, as cut down with the owner: measure what a receiver that merges decoded frames from two adapters needs
from wifi-sdr, and build only what was missing. Passive throughout; nothing was transmitted, no register or
efuse written. Setup and adapters: [inventory.md](inventory.md). Numbers below are MEASURED unless marked.

## Hypotheses

| | Verdict | Numbers |
|---|---|---|
| H1 two adapters stream 40 MS/s together | **CONFIRMED on bus 2 + bus 8: 30 min, no fault on either** (one run). A second adapter adds no faults; with one adapter on the stalling port there are holes | bus 8, 10 min: alone 1 restart / 5 banks dropped / 2 stale; beside the other adapter 1 / 4 / 2. Both for 30 min: B 1 / 10 / 3 of 8.79 M banks; A (stalling port) 1 / 1603 / 903 with 914 RX-DMA pulses, streaming to the end. Later, replugged on bus 2 + bus 8: 8.79 M banks each, 0 restarts / 0 dropped / 0 stale / 0 RX-DMA pulses |
| H2 `t_utc` of one event agrees within 1 ms | **CONFIRMED**, by a factor of 40 | 31 recordings (fresh open each), 5 GHz and 2.4 GHz: mean of a recording -3.4..+4.2 us, sd 7-11 us, extremes -26.2 / +25.3 us; the same after restarts and across holes |
| H3 crystal offset within +-40 ppm, slow drift | **CONFIRMED warm; cold start not measured** | A - B = -12.2..-13.5 ppm; about 1.2 ppm over the first hour of these runs, 0.1 ppm scatter between recordings a minute apart |
| H4 LO and ADC share the crystal | **CONFIRMED** at 5190 and 2422 MHz | clock slip and carrier offset / centre agree within 0.06 ppm in 11 of 11 recordings (0.02 typical) |
| H5 host-clock fit of the crystal | not done (left out of the cut) | |
| H6 fade decorrelation | later, needs the analog VTX | |

## What was built

- **Bank index** (`RecOpts::index`, `PREFIX.banks`): `seq`, `t_utc`, `gen`, `gain_db`, stale flag per recorded
  bank; with it a recording goes on through holes and restarts. `Recorder::push(bank, bytes, meta)`.
  `recording_test` covers it. README "Recording format".
- **`wsdr_rxtest --rec PREFIX`**: records a Receiver's banks that way. Two adapters: one process each.
- **`tools/pair_check.py`**: on two such recordings, the `t_utc` difference, the clock slip and the carrier
  offset. It is the check behind H2-H4, and what to run again on other hosts or with adapters on two hosts.

Not built, because the measurements did not call for them: a dual-stream tool or a receiver group (two
processes, or two Receivers in one program, need nothing from the library); a pair tracker in `iqdsp` (signal
level alignment is not what the merge design uses); a `CaptureClock` rate fit (the stamps already agree to
+-26 us); Soapy stream time.

## What downstream can rely on

- Pair frames by `t_utc` on one host: two adapters see the same sample within +-26 us of each other.
- `seq` x 8192 is an exact sample position within a run, holes included (checked against the other adapter
  through 19 forced holes of ~98 banks: no slip).
- One number per adapter pair, eps = about -12 ppm here, gives both the sample slip (~490 samples/s at 40 MS/s)
  and the carrier offset (eps x centre). Expect a new value per pair, within the crystals' tolerance, and ~1 ppm
  of warm-up drift.
- The efuse MAC (`RxCaps::mac`, `mac` in a recording's JSON) names the adapter.
- Holes happen and a merger has to take them: on the better port a bank or two dropped every few minutes at
  40 MS/s and one restart (a 250 ms hole) in each run of 10-30 min; on the stalling port a hole every 2 s.

It cannot rely on: `t_utc` between hosts beyond their clock sync (not measured: one host here); a common start
sample (each stream starts when it starts; the index carries the offset).

## Limits found

- One of this PC's three USB 3 ports stalls often (evidence/stall-port/); adapter A sat on it throughout, so
  A's holes and pulses in the logs are the port's. Bus 8 stalls too, rarely: 2-7 RX-DMA pulses and one stall the
  pulse did not free per run. Bus 2 was not used here.
- Recording IQ to /dev/shm stalled the sink up to 12 ms in a 12 s run once the page cache was full.
- pair_check needs traffic: one 2.4 GHz recording of 31 had too few frames to match.

## Open

- eps from a cold start (needs the adapters unplugged for a while first).
- The same check with the adapters on two hosts: gives the real clock-sync error for a distributed receiver.
- The bursts at 0 Hz seen in both adapters at once (FINDINGS): not explained.

## Added later the same day: a hopping link over two spans

With the adapters on adjacent spans (2422 + 2462 MHz) an ExpressLRS link at 50 Hz was followed across the
band: 142 of 147 hops seen, burst starts of the two adapters within a few us of the link's one slot grid, and
the packets decoded to stick values with the CRC right (276 of 290 bursts). Numbers and the coding found are
in FINDINGS "Two adapters at once"; scripts `hopscan.py`, `hopfine.py`, `elrs_decode.py`; results `elrs/`.

## Files

`series.py` (record both for 3 s, analyse, repeat), `summarise.py`; `series-5190/` (20 recordings a minute
apart; its carrier column predates the estimator fix and is not used), `series-2422/`, `series-5190b/` (each
`NN.txt` pair_check output, `NN.csv` per window, `NN-a.log` / `NN-b.log` wsdr_rxtest); `forced-gap/`; `h1/`.
