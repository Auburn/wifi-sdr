# MT7922 as a raw-IQ receiver: zrgravity/mt7922-sdr on the desk PC

_2026-12-17 · MediaTek MT7922 (PCI `14c3:0616`, AMD RZ616), 02:00.0, PCIe 2.0 x1 · upstream
[zrgravity/mt7922-sdr](https://github.com/zrgravity/mt7922-sdr) @ `ae3e810`_

Not our code and not a wifi-sdr backend: a trial of another project on the desk PC's own Wi-Fi card,
kept as a reference point for what a Wi-Fi chip can do as an SDR. Results in `evidence/mt7922/`.

## How it works (theirs)

The vendor firmware is not loaded. A 1.6 KB NDS32 program goes in through the boot ROM, powers up the
PHY and runs the chip's ICAP capture block on a 256 KiB ring, shipping 8 KiB blocks to the host over the
MCU event DMA path. A patch to the kernel `mt7921e` driver receives them into a 64 MiB ring behind
`/dev/mt7921_sdr` (read + ioctl; there is a SoapySDR module too). The host writes the analog state
(A-die) itself, replaying 459 register values the vendor firmware uses for 2.4 GHz, read from the
author's die. Same idea as wifi-sdr (our own code on the chip's CPU, a free-running capture ring), but
PCIe, a kernel driver, and ICAP rather than a logic-analyser tap.

## Building it on Ubuntu 7.0.0-48

- NDS32 binutils 2.41 from GNU source: `--target=nds32le-elf --disable-gdb --disable-sim
  --disable-gprofng`, `make MAKEINFO=true` (no makeinfo here).
- mt76 from Ubuntu's `linux-source-7.0.0` 7.0.0-48.48, not upstream v7.0: `sdr-up.sh` keeps the running
  `mt76.ko` and `mt792x-lib.ko`. Built unpatched, mt7921-common and mt7921e from this source have the
  installed modules' srcversion, so the shared headers match.
- `driver/mt76-sdr.patch` targets 7.2. Three of its six hunks need rework for Ubuntu 7.0:
  - Makefile: no `regd.o` before 7.2.
  - `mcu.c`: 7.0's `skb_linearize` block also frees the skb; the SDR hook stays in front of it.
  - `pci.c`: 7.0 has no `layout` struct. The ring the patch enlarges (`mcu_rxdone_ring_size` in 7.2) is
    `q_rx[MT_RXQ_MCU]`, so allocate it with `mt7921_sdr ? 512 : MT7921_RX_MCU_RING_SIZE`.

## Measured

Our die passed the author's identity gate (die rev and 40 MHz crystal). Up in under a second, down with
all 501 registers restored, Wi-Fi and Bluetooth back without a reboot.

- **40 and 80 MS/s continuous:** 160.0 and 319.8 MB/s, 0 drops, 0 sequence gaps (2 s runs; no 60 s
  runs yet).
- **160 MS/s gapped:** 372 MB/s of 640. PCIe 2.0 x1 carries ~373 MB/s; the chip has no 8-bit mode and
  its 24-bit packer would still need 480 MB/s, so 160 MS/s cannot stream on this card. It gives
  160 MHz-wide snapshots, ~58 % of samples, like our gapped 80 MS/s on the 8812BU.
- **Retune during a stream:** 4 hops in 2 s with no gap (a few ms per hop, by their docs).
- **Real reception:** 1 s at 40 MS/s found 802.11b DSSS on channels 1, 9 and 11. Their
  `sdr_check.py` reports "none" at 2437 because it looks at 50 ms, less than one beacon interval.
- **The PHY AGC costs a lot:** at 2412, 802.11b windows found went from 1 (AGC) to 1247 (manual gain,
  LNA 4 / LPF 9 / digital +12). Their docs say the same (`docs/quirks.md` "AGC hunting").
- **Zero runs at packet onsets (open):** 51-word (1.3 us at 40 MS/s) runs of exact-zero IQ, 0.2-0.7 %
  of samples, with manual gain too. 70-99 % are followed by >10 dB of signal, against 4-38 % of random
  1 us blocks. Looks like the PHY blanking the capture at packet detect, which would cut the start of
  every Wi-Fi preamble. Compare the 8822B at 20 MHz width, whose OFDM CCA/AGC froze the LA capture in
  120-sample runs (README "Bandwidth").

## Update, 2026-12-18

The continuation below went on in a private fork (snokvist/mt-wifi-sdr; FINDINGS and STATUS there):

- **5 GHz works** (5150-5850 MHz) on A-die tables read from our own die, and **6 GHz receives**
  (5925-6440 MHz; a radiated CW from an 8812BU at 5995 and 6145 MHz, lowest TX power, on both chains). Our own 2.4 GHz tables also beat
  the author's on our die (more OFDM preambles, same beacon SNR).
- **Both chains at once:** another capture-mux setting (layout from w1700k-sdr's MT7996 notes)
  interleaves chain 0 and chain 1, at 40 MS/s each continuous (320 MB/s; 60 s, 0 drops, 0 gaps).
  80 MS/s each is gapped.
- **The zero runs are fixed:** one PHY field (chain 0 CSD `0x83000124` [27:24], stock 0xf) gates a
  ~1.3 us blanking at packet detect (the PHY applying a gain update); cleared at bring-up, both
  single-chain taps have none (60 s runs at 40 and 80 MS/s), and the dual tap never had them. Chain 1's
  manual gain then goes through its own A-die clamp.
- **Against the 8812BU on the same air at 40 MS/s:** at 5190 MHz chain 1 gets 27-28 dB beacon SNR and
  97-99 % L-STF detection, against 30.6 dB and 99 % on the 8812BU (chain 0 is ~12 dB worse there). At
  2422 MHz chain 0 is ahead (19.4 against 14.3 dB).
- 60 s zero-fault runs at 40 and 80 MS/s on one chain.
- **Gain is calibrated:** with a radiated CW as a fixed level, LNA 0-4 give 0 / 7.6 / 13.4 / 20.2 / 26.1 dB
  and LPF 0-8 1.9 dB a step (LPF 9 is 2.5 dB *below* LPF 0); the noise stops improving at LNA 3-4.
- **wsdr-studio runs on it** (#64 here, wsdr-studio #82 and #83): `Receiver::open(0x0616)` reads the module's
  `/dev/mt7921_sdr` and hands out banks in the 8812BU's layout (chain 0 as path A, chain 1 as path B), so
  every view, finder and the recorder take it unchanged: 40 MS/s both chains or 80 MS/s chain 0, gain in
  dB from the calibration, retunes within a band on the running stream. Studio lists the card while it is
  in SDR mode; it never switches the card itself.

## Gaps against wifi-sdr

The table is as of 2026-12-17; the update above closes the bands, paths, capture artefacts, long-run and
studio rows. Still open: rates below 40 MS/s (no decimation yet), and a gain change costs ~0.3 s (the
module's GAIN call).

| | wifi-sdr (8812BU) | MT7922 today | Closable? |
|:--|:--|:--|:--|
| Bands | 2.4 + 5 GHz (5000-6165 MHz) | 2390-2500 MHz | Yes, with 5 GHz (and 6 GHz) A-die tables, below |
| Continuous rate | 2.5-40 MS/s | 40, 80 MS/s | Lower rates by host decimation; 80 continuous is beyond the 8812BU |
| Widest snapshot | 80 MS/s gapped | 160 MS/s gapped (~58 %) | - |
| Paths | A + B, coherent | Chain 0 only | Unknown: ICAP tap 4 is chain 0; chain 1 has its own PHY blocks |
| Gain | ~1 dB steps, live, gain per bank | LNA/LPF/digital, stream restarts | Partly: restart is the MCU-only PHY route |
| Capture artefacts | Fixed by CCA off + IGI pinned | Zero runs at packet onsets | Likely, if the PHY's packet detect can be turned off |
| Bank metadata | seq, t_utc, gain, stale | seq, gaps, epoch, nonce | Host-side work |
| Long-run proof | 60 s zero-fault runs, `stream_check.py` | 2 s runs | Run it |
| Platform | USB: any PC, phones, Cardputer | Internal M.2, root, kernel module, host Wi-Fi + BT off | No |
| Studio | Receiver API, all views and decoders | SoapySDR module | A backend, if ever wanted |
| TX | Analog video test source | None | Unknown |

The PCIe link and the internal card are fixed. The rest is RF tables, PHY settings or host software.

## Continuation, in order of value

1. **5 GHz.** The MT7922's LO, filters and ADC cover 5 and 6 GHz; what is missing is the band's A-die
   state. The author read it with the vendor firmware running (monitor mode, `REG_READ` of `0x99BB0RRR`
   for both A-die banks, per channel) through a debugfs hook they did not publish. mt76 already has the
   read (`mt76_connac_mcu_reg_rr`, `MCU_CE_QUERY(REG_READ)`), so the hook is small, read-only, and runs
   on the stock driver. Then: the band-wide and per-channel diffs as for 2.4 GHz, the 5 GHz LO bank and
   VCO band codes, the band bits (`0x160` bit 29, `0x8308_1000` bit 28). Tables read from our own die,
   which also tests how much the author's 2.4 GHz tables are off on ours.
2. **The zero runs.** Find what blanks the capture (packet detect, CCA, the RX state machine) and
   whether a PHY write turns it off, as CCA off did on the 8822B.
3. **A like-for-like benchmark against the 8812BU:** same centre, same 60 s, sensitivity and floor at
   matched bandwidth, beacon-grid check. Needs the 8812BUs free.
4. **Chain 1**, for a two-path comparison with ours.

## Bench rules

`sdr-up.sh` unloads `mt7921e` and `btmtk`/`btusb`: the desk PC's Wi-Fi and Bluetooth go away until
`sdr-down.sh`. The 2026-12-17 run did so with the owner's go-ahead. HANDOVER's "don't touch `mt7921e`"
still holds for every other session. Their `docs/teardown.md`: a hung stream or a failed firmware reload
can need a reboot, sometimes a cold boot.
