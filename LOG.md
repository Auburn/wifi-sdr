# LOG — engineering journal (append-only)

Times are local (CET, +01:00).

## 2026-10-25

**06:36** — Workspace created: `~/wifi-sdr/` (git, `main`). `vendor/`, `ref/`, `captures/` gitignored.

**06:36** — Recon.
- `lsusb`: one Realtek adapter, `0bda:b812` "RTL88x2bu [AC1200 Techkey]", bus 2 dev 2, sysfs
  `/sys/devices/pci0000:00/0000:00:08.1/0000:65:00.3/usb2/2-1` (AMD xHCI root port), **5000M (USB 3.0)**,
  bcdUSB 3.00, serial `123456`, MaxPower 504 mA. Interface 0, 5 EPs: bulk IN 0x84, bulk OUT 0x05/0x06/0x08,
  interrupt IN 0x87 (64 B). Bulk wMaxPacketSize 1024.
- Other USB: Cypress keyboard/hub, SteelSeries mouse, MediaTek BT (`0e8d:0616`, btusb).
- PCIe: MT7922 Wi-Fi (`wlp2s0`, **rfkill soft-blocked** — left alone), 2× RTL8125 2.5GbE.
- **Host uplink = `enp3s0`** (192.168.2.242/24, default via 192.168.2.2). Protected: never touched.
- `uhubctl`: "No compatible devices detected" → no VBUS switching available.
- Installed already: uhubctl, usbreset, usb_modeswitch, cmake, gcc, python3 (numpy 2.3.5, matplotlib 3.10.7,
  scipy 1.16.3). DKMS: rtl88x2cu 5.15.8-52, rtl88x2eu 5.15.0.1, rtl8821cu (out-of-tree vendor drivers).
- `/etc/modprobe.d/blacklist-rtw88.conf` already blacklists `rtw88_8822cu` (pre-existing, owner's).
  `rtw88_8822bu` was bound to the 8812BU (`wlx40a5ef515661`, down).
- Kernel 7.0.0-38-generic, Ubuntu 26.04.1.

**06:37** — Cloned refs into `ref/`: djObsidian/ac54_sdr (HEAD 2b41f98; **no LICENSE file**),
djObsidian/wifi-sdr, plaingca/rtl8922-sdr (depth 1), OpenIPC/devourer (HEAD 0bf1957, #496).
OpenIPC master is 37 commits ahead of the local snokvist clone (fc66aa9, #440).

**06:45** — Joakim (mid-session message): OK to bring the snokvist clone up to upstream head and work in it.
`/home/snokvist/dev/snokvist/devourer`: added remote `upstream` = OpenIPC/devourer, `git merge --ff-only
upstream/master` → 0bf1957. Not pushed. Submodules inited: reference/rtl88x2bu, rtl88x2cu, rtl88x2eu.
Built Release (`cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j`) — clean.
From here "devourer" = that tree (`$DVR`).

**06:50** — `tools/rtw88_guard.sh on`: temp blacklist `/etc/modprobe.d/zz-wifi-sdr-temp-blacklist.conf`
(rtw88_8822bu, rtw88_8822cu, rtw88_8821cu) + `modprobe -r`. Adapter now driverless; enp3s0 still up.
**Must run `sudo tools/rtw88_guard.sh off` at the end of the work** to restore.

**06:52** — `doctor --pid 0xb812 --channel 6` → SUSPECT (0x40): init OK, EFUSE 4/4 stable (ID 0x8129),
FW ready, but RX 0 ok / 12 CRC. Ch 6 turned out to be RF-quiet here, not a deaf radio (see below).

**06:55** — rxdemo channel survey (9–12 s dwells, `DEVOURER_PID=0xb812`): frames seen —
ch1 1811, ch6 0, ch11 3, ch36 1011, ch44 646, ch100 0, ch149 74 (max RSSI 95), ch157 0.

**06:58** — `doctor --pid 0xb812 --channel 1` → **HEALTHY** (exit 0): rx_ok 1899, rx_crc 636, EFUSE stable,
fw_ready. Chip: 8822B cut 3 (UMC) 2T2R, SYS_CFG1=0x0c493d37, EFUSE rfe_type=0x03.
Evidence: `evidence/phase0/doctor-8812bu-ch{6,1}.{jsonl,stderr}`, `evidence/phase0/rxdemo-8812bu-ch*.jsonl`.

**06:58** — Test signal: no second adapter, no reference SDR → ambient APs (ch1, ch36) for now. NEEDS N1–N5 filed.

**07:00–08:40** — Phase 1 (LA baseline), both chips. All captures via devourer `rxdemo` +
`DEVOURER_LA_CAPTURE`, decoded with new `tools/la_analyze.py`.
- Joakim: OK to use Fable-level agents for firmware probes/software if Opus-level stalls (noted).
- Joakim plugged in the RTL8812CU: `0bda:c812`, bus 5 port 1 (`…/0000:67:00.3/usb5/5-1`), **480M,
  bcdUSB 2.00**, bound to DKMS `rtl88x2cu`. Added `88x2cu` to `tools/rtw88_guard.sh` (temp blacklist,
  restored on `off`); owner's `/etc/modprobe.d/88x2cu-waybeam.conf` untouched.
- 8812BU ch1 manual (4701 samples, readback 324 ms) live noise. ch1 `crcok`: 16104/16384 words stuck at
  0x3d5c57 → CCK freezes the bus (ac54 concurs). ch36 `crcok`/`cca`: live; L-LTF hits 4/4 correct
  orientation. 40M at BW20: genuine 40 Msps. BW40 (ch38 centre): passband ±11 MHz centred, no L-LTF at
  any shift in 7 captures → open.
- 8812CU doctor ch36 HEALTHY. LA readback 12.4 s / 16K samples (USB 2). Paths A+B both decode L-LTFs
  (9/9 correct); B leads A by ≈7.4 samples @20 Msps; per-tone B/A phase stable 0.4–4.3° rms → coherent.
- Off-centre test, ch37 @40 Msps: ch36 AP found only at −5 MHz on both chips/paths.
  Figures `evidence/phase1-{bu,cu}-offcentre.png`.
- Subagent reports: ac54 analysis → `notes/ac54-analysis.md`. Firmware-image characterization (subagent;
  scripts `tools/rtkfw88xx.py`, `tools/extract_vendor_fw.sh`, outputs in gitignored `vendor/`) condensed
  into FINDINGS §3: Linux `rtw8822b_fw.bin` reproduces ac54's vendor-imem byte-for-byte; 8822C has
  IMEM@0x30000 + EMEM, no vectors. Subagent also cloned `ref/88x2bu-20210702` and inited devourer's
  reference/rtl88x2bu + rtl88x2cu submodules in `ref/devourer`.
- No packages installed so far. SDR++/GNU Radio/SoapySDR are not installed.

**~09:00–10:10** — Phase 3 groundwork (8812BU).
- Joakim: SDR++ visualization question → answered (snapshot-mode feed early, real one after streaming).
- Joakim: suggests firmware disassembly / custom firmware for hidden SDR blocks → background subagent
  started on static RE of the 8822B/8822C NIC firmware (→ `notes/fw-disasm.md`).
- Installed `binutils-mipsel-linux-gnu` (2.45.90) for MIPS16e2 assembly. gas encodings match the forms
  ac54 verified on silicon (e.g. extended LUI `f030 6820`).
- New host code (`src/`, GPL-2.0 because it links devourer): `rtlreg` (vendor-req 0x05 regs, SS 504-B
  EP0 cap, OCP SRAM window, DDMA), `session` (devourer CreateRadio + InitWrite), `la88xx` (free-running
  LA ring, snapshot/restore), `cpu88xx` (prologue splice from devourer's FW array, FNV-checked),
  `wsdr_probe` (ring / snap / marker). CMake pulls devourer via add_subdirectory(EXCLUDE_FROM_ALL).
- `wsdr_probe ring`: free-running ring (0x7c0 = 0xCB, never triggered) is **LIVE** after devourer
  bring-up (≈1 % words identical between reads; frozen would be ≥95 %). 128 KiB EP0 read = 12.5 ms
  (10.4 MB/s) on USB 3. dbg 0x0 and 0x880 both live; dbg 0 tags bits [39:32]… with 0x6c, 0x880 → 0.
- InitWrite leaves IGI = 0x40 → ring RMS ≈ 4 LSB (deaf-looking). IGI 0x20 → RMS ≈ 135.
- With CCA on, bits [31:24] of the LA word are non-zero only during frames (0x40/0x80/0x84/0xc5/0xc7/
  0xc8/0xd2…) → BB RX-state flags (lead, undecoded).
- 0x808[29] = 0 (OFDM block off) FREEZES the LA writer (6/6 reads identical). Negative result.
- **0x838[1] = 1 (OFDM RX CCA off, from phydm_stop_ic_trx/phydm_psd) + CCK off + pinned IGI → fixed
  gain**, writer stays live; metadata bits stay 0. `wsdr_probe snap` (contiguous manual-trigger
  snapshots, DVLA output): CCA-on frame shows AGC spike + step-down; CCA-off frame flat at +22 dB,
  no clipping. Evidence `evidence/phase3-snap-{cca,nocca}-frame.png`.

**~10:10–10:30** — 8812BU, continued.
- IGI sweep with CCA off (`evidence/phase3-igi-sweep-bu-ch36.txt`): noise-floor RMS 0x1c→198, 0x20→134,
  0x28→54, 0x30→22, 0x38→9.3, 0x40→4.0 → **≈0.95 dB per IGI step**, ~45 dB usable range.
- `wsdr_probe marker`: custom MIPS16 code runs on the 8822B CPU behind the vendor 0x230 prologue
  (RAM only). 4.2 M loop iterations/s; REG 0x568 advanced 200,256 µs vs 200,232 µs host wall → a true
  µs counter. ISA probe: MIPS16e2 LUI works; ORI and XORI execute as plain LI; ANDI 0xffff executes as
  LUI 0xffff → only LUI of the e2 LI-group exists. Constants must be LUI+ADDIU (`LI32` macro).
- 10:30 — my response was stopped by a safety classifier while writing the next on-chip program
  (a C2H transport benchmark). The truncated file was deleted; that piece is paused pending Joakim.

## 2026-10-25 11:40 — pause
- Declined to write a hand-off brief for other agents to do the stopped on-chip transfer work.
- Refactor: snapshot capture moved into `La8822b::snap()`; `wsdr_probe snap` uses it; builds clean.
- Started a snapshot-mode rtl_tcp server (`src/wsdr_tcp.cpp`); the response was stopped by a safety
  classifier mid-write. Partial file deleted, not retried. Work paused for Joakim's direction.
- Firmware-RE subagent completed; output at `notes/fw-disasm.md` (unreviewed, uncommitted).

## 2026-10-25 12:05 — firmware-RE study cross-check
- Checked `notes/fw-disasm.md` against the vendor sources: halmac register names, 8822B PSD engine
  (0x910/0xf44), 8822C IQK read-out (0x1b38) hold. Correction: the 8822C (JGR3) PSD branch assigns no
  registers in this vendor tree. Summary in FINDINGS §3; the note is committed with its [V]/[I] tags.

## 2026-10-25 12:20 — coord channel; visualization paused
- Added coord/ (one-writer message files + mkdir locks) and tools/coord.sh for the parallel opencode session.
- Started an offline visualization tool (tools/viz_capture.py); the response was stopped by a safety classifier mid-write. Partial file deleted, not retried. Claude session paused.

## 2026-10-25 08:30 — C2H large-packet result (8812BU)
- Host C2H works on RX SRAM and both TX-bank aliases (8/8 each). On-chip 16 KiB latency: 38–46 µs
  (p50 41), one 1024/1024 run at 387 MB/s — not reproducible.
- Sustained 16 KiB C2H wedges randomly after 3–1563 requests (10 of 11 1600-request runs failed;
  two failure signatures, trigger stuck or packet lost). 256 B/1024 B were 2000/2000; 4/8 KiB flaky;
  16 KiB unusable. CPU-driven and host-driven, single URB, unique payloads, varying addresses, TX
  source, RXDMA modes, LPM, FWFF off, agg threshold, CR, thermal off, retries: all negative.
  Forcing 0x284 BIT18 (RW_RELEASE_EN) blocks C2H entirely.
- New files: `src/fw/c2hbench8822b.S`, `src/c2h88xx.{h,cpp}`, `wsdr_probe c2h|c2hbench`; evidence
  `evidence/phase3-c2h-{bench,tail}.*`, `evidence/phase3-c2h-wedge-matrix.txt`.
- Handoff/research brief: `notes/c2h-wedge-handoff.md`. Recommended order: snapshot front end first,
  C2H investigation in parallel; USB2 replug test is the top experiment.

## 2026-10-25 09:55 — E1: C2H over USB2 is reliable (8812BU)
- Replugged the 8812BU with the rtw88 guard ON → enumerates at 480M (1-1); devourer does no USB3 switch.
- 16 KiB C2H, RX source: 1600/1600 ×3 and a 20000/20000 soak, 0 timeouts. TX0/TX1 aliases 1600/1600 ×2
  each. 4 KiB and 8 KiB 2000/2000. On-chip c2hbench 1024/1024 ×3: 347–365 µs/packet, 44.7 MB/s
  (USB2 wire limit). Same code/binary that wedged 10 of 11 runs on USB3.
- Caveat (open): on USB2 the engine is wire-paced ~9× slower (365 vs 41 µs/packet), so "USB3 link"
  and "back-to-back request rate" are not yet separated. The matrix has no `--gap-us` evidence; the
  host-driven depth-1 USB3 runs (~host-RTT paced) still wedged, which leans towards USB3.
- Budget: LA ring is 8 B/sample, so 5 MS/s = 40 MB/s (~90 % of measured USB2; bank 1638 µs vs
  ~1.47 ms ship time) and 2.5 MS/s = 20 MB/s (comfortable). A USB2 continuous mode is unblocked.
- Evidence: `evidence/phase3-c2h-usb2-{16k,bench,sources}.txt`.

## 2026-10-25 10:30 — continuous streaming over USB2 (8812BU)
- New: `src/fw/latime8822b.S` + `wsdr_probe latime` (CPU-timed LA arm→trigger), `src/fw/stream8822b.S`
  + `src/stream88xx.{h,cpp}` + `wsdr_probe stream` (bank-scheduled C2H streamer, in-order bulk reader,
  per-bank framing/deadline/staleness checks, `.cs16` + JSON recorder), `tools/stream_check.py`
  (offline continuity: beacon timing, duplicate banks, boundary steps).
- latime: rate_sel 5 = exactly 2.5 MS/s, writer starts within ~1 µs of the arm, no drift over 5 s.
- Results: 60 s at 2.5 MS/s and 60 s at 5 MS/s, zero faults; ship 1475 µs max per bank (45 % / 91 %
  of the budget). Offline: 455 beacons on exact 102.4 ms multiples, 0 bank slips.
- Found: CPU stores into the bank the ADC is filling are corrupted (bytes 8..15 = copy of 0..7);
  shipping 1 ms early reproduces it. Frozen-writer control (`--ofdm 0`) flags 303/305 banks stale.
- Captures in `captures/phase3/` (not tracked); evidence `evidence/phase3-stream-*`.

## 2026-10-25 10:45 — rtl_tcp front end (wsdr_tcp)
- Committed the C2H probes (fb15901, opencode's work) and the USB2 streamer (dd87516).
- New `wsdr_tcp`: rtl_tcp server on `Stream8822b` (R820T header and gain table; u8 IQ; DC removed;
  NCO for the off-grid residual; arbitrary-rate polyphase resampler from 2.5/5 MS/s; gain → IGI in
  fixed-gain mode, auto → chip AGC; every setting change restarts the stream; drops root after open).
  `src/iqdsp.{h,cpp}` + `iqdsp_test` (tone/alias/DC-bias checks, all pass).
- rtl_tcp carries frequency as a u32: 5 GHz arrives wrapped mod 2^32. The server unwraps
  0.78–1.97 GHz, and `--freq-offset` pairs with a client LNB LO (gqrx clamps to the R820T range:
  LNB LO 5000 MHz + `--freq-offset 5e9`).
- Verified: test client 30 s at 2.400007 MS/s, 254 beacons on the 102.4 ms grid, 0 slips; retune
  ch36→40→36 and gain changes work (~150 ms gap each); gr-osmosdr (gqrx backend) headless and gqrx
  GUI live on ch36, no drops while the client reads. Fixed a u8 truncation bias (−0.5 LSB DC line).
- Evidence: `evidence/phase3-tcp-*`, `evidence/phase3-iqdsp-test.txt`.

## 2026-10-25 11:05 — USB3 test: the wedge is the USB3 path, not the request rate
- Switched the 8812BU to USB3 with a short rtw88 probe (guard off → modprobe → re-enumerated at
  5000M in ~1 s → guard on; NM Wi-Fi radio was already disabled, the wlx interface stayed DOWN).
- 16 KiB C2H on USB3: baseline wedges at 17/174; paced with `--gap-us 1000` (≈ the USB2 cadence that
  is reliable) still wedges at 102/150/15, `--gap-us 300` at 381/0 → **not rate-dependent**.
- RX DMA burst size (0x290[5:4], never varied before): 512 B (0x1e) 4/14, 64 B (0x2e) 107/49 → negative.
- Streamer on USB3: a bank ships in 181 µs (would fit 20 MS/s at 47 % of the 389.6 µs budget) but
  wedges after 5–26 banks at both 2.5 and 20 MS/s.
- Small packets are not a workaround: 1 KiB wedged at 5751/20000, 2 KiB at 243/1600 (on-chip
  4–7 µs per packet when it runs). Per-packet hazard that grows with size; no host-side xHCI errors.
- Evidence: `evidence/phase3-c2h-usb3-{pacing,small}.txt`, `evidence/phase3-stream-usb3.txt`.

## 2026-10-25 11:40 — USB3 wedge: not devourer, not libusb — the RX DMA / bulk-IN path locks
- Register diff on USB3 (`wsdr_probe regs`, rtw88 debugfs mac_* in monitor mode so IPS keeps the MAC on):
  differences in RX aggregation (0x010c bits 0/2, 0x0280 = 0x100), FIFO page boundaries, 0xFE58
  (USB HRPWM), a few SYS bits. rtw88's RX-agg values applied to the C2H test (`c2h --set`): still
  wedges (9/488/23).
- Decisive: C2H with **rtw88 owning the chip** (its own init, kernel URBs; requests through debugfs
  write_reg, packets counted with usbmon; `tools/rtw88_c2h_test.py`) wedges too: 287, 43, then 0.
  After the wedge rtw88's own Wi-Fi RX is dead (0 packets/3 s vs 517/2 s fresh) until a MAC re-init.
- So: large C2H packets on USB3 lock the chip's RX DMA → USB3 bulk-IN path, independent of driver.
  Remaining separators: another xHCI (this host has four AMD controllers; the 8812BU is on 65:00.3,
  the 8812CU's port is on 67:00.3), another board (N6), a hub in between.
- Evidence: `evidence/usb3-regdiff/`.

## 2026-10-25 12:05 — SoapySDR module "wsdr" (Phase 4)
- `src/soapy/SoapyWsdr.cpp` + `cmake/soapy.cmake` (opt-in `-DWSDR_SOAPY=ON`, `build-soapy/libwsdrSupport.so`),
  written by a Claude fork, tested here: RX path A, CS16/CF32, 2.5/5 MS/s, frequency as a double
  (2.40–2.50, 5.080–6.165 GHz; no u32 limit, no LNB trick), gain element "IGI" 0–49.4 dB + AGC mode.
- Hardware (8812BU moved to xHCI 67:00.3, USB2): `tools/soapy_check.py` 20 s at 2,500,381 S/s, 0
  overflows; retune 5180→5200→5180 + gain change while streaming, no errors (~0.1 s per restart);
  close/re-open clean. Offline: 192 beacons on the 102.4 ms grid, 0 slips. gqrx via
  `soapy=0,driver=wsdr` live at 5180.000 MHz (`evidence/phase4-soapy-gqrx-ch36.png`).
- python3-soapysdr 0.8.1 quirk: `SoapySDR.Device(dict(...))` fails with "no match"; use the string form.
- USB2 streaming also holds on the second controller (10 s, 3052 banks, 0 faults).

## 2026-10-25 12:40 — USB3 fixed by the port: 20 MS/s and 40 MS/s for 60 s (Phase 3 done)
- Moved the 8812BU to the port on xHCI 0000:67:00.3 (AMD 1022:15c0; the failing one is 65:00.3,
  1022:15b9), switched it to USB3 there with a short rtw88 probe.
- C2H on the new controller: 16 KiB 1600/1600 ×3 (155 MB/s host-driven), c2hbench 1600/1600 ×3 at
  391 MB/s (39–46 µs), 50000/50000 soak. The wedge was the xHCI/port, not chip, board or code.
- Streamer on USB3: synthetic 20 MS/s byte-exact; **live 20 MS/s 60 s, 146,484 banks, 0 faults**
  (ship 182 µs of a 389.6 µs budget); **live 40 MS/s 60 s ×2 with 256 posted URBs, 0 faults**
  (182 of 202.8 µs). With 64 URBs one 40 MS/s run hit a single 560 µs bank after 39 s (host buffer
  only ~3 ms) — the deeper queue removed it in two runs.
- Offline (20 MS/s, 10 s): 93 beacons, max residual 20 µs, 0 slips, no duplicates; boundary steps
  equal control positions (paired log-ratio −0.086 vs −0.087).
- Evidence: `evidence/phase3-c2h-usb3-xhci2.txt`, `evidence/phase3-stream-usb3-20m*`.

## 2026-10-25 13:10 — channel width and the LA tap; SoapySDR at 10/20/40 MS/s on USB3
- LA writer rate is 80 MHz >> rate_sel at 20/40/80 MHz channel width (latime), and rate_sel 0
  duplicates ~48 % of samples at every width → the LA tap is 40 MS/s at most.
- Devourer's width switch takes effect (0x8ac low bits 0/5/6), but the sampled noise floor is ~±10 MHz
  (−3 dB ≈ 18.4 MHz) at every width with both known taps (dbg 0x880, 0x0): the tap sits after a
  ~20 MHz filter. 40 MS/s is an oversampled 20 MHz channel, not a 40 MHz span. 80 MHz is out (tap
  rate), 160 MHz is out (chip). A wider tap would need another debug-port selector (research).
- SoapySDR module: 2.5/5 MS/s on USB2, plus 10/20/40 MS/s on USB3; bandwidth reported as
  min(rate, 18.4 MHz); 256 URBs at ≥ 20 MS/s; block-copy ring. Python readStream on USB3: 10/20/40 MS/s
  clean for 10/5/10 s at 10,000,844 / 20,002,360 / 40,000,111 S/s, 0 overflows; retune/gain/re-open
  clean at every rate. Offline (20 MS/s): 47 beacons, 0 slips.
- `tools/stream_check.py`: a slip is now a persistent step against the TBTT grid (a deferred beacon is
  one outlier); reports AP clock drift (−16…−21 ppm). Earlier evidence re-checked: 0 slips.

## 2026-10-25 14:10 — wide tap found (RX DFIR); 40 MHz streams at 40 MS/s; custom code on the 8822C
- Research agent (Opus): the ~20 MHz limit is the **RX DFIR**, which devourer programs with the BW20
  set at every width. With the vendor `phydm_rxdfirpar_by_bw_8822b` values (`LaRingCfg::dfir`,
  `--dfir 40|80`): BW40 rate_sel 1 → ±20 MHz floor; BW80 rate_sel 0 → genuine 80 MS/s (adjacent
  duplicates 0.0 vs 0.47), floor ±37 MHz. dma_type 11 = raw ADC, int8, both paths, 160 MS/s/path,
  pre-DFIR (snapshot only). 0x8fc selector does not change the sampled data. Off-centre L-LTF checks
  confirm the wide band is real. `--channel` is the primary 20 MHz channel: BW40 centre = ch+2,
  BW80 centre = ch+6. Notes: `notes/wide-tap.md`; evidence `evidence/phase3-widetap-*`.
- Verified independently here (adj_dup / −6 dB floor) and **streamed 40 MS/s at BW40 with the vendor
  DFIR for 10 s over USB3: 48,828 banks, 0 faults, floor ±20.0 MHz around 5190 MHz.**
- 8812CU: the fork built `wsdr_cu` + the 8822C loader; I found the 8822C hangs on 4 KiB EP0 window
  reads (needs a replug to recover) and IMEM does not read back over DDMA. With 4-byte transfers and no
  IMEM read-back, **the marker runs on the 8822C** (magic, 5.33 M loops/s, exact µs counter, same ISA).
  C2H: trigger clears but no bulk-IN packet yet. `notes/cu-custom-code.md`, `evidence/phase5-cu-*`.
- `Reg::set_cap()` (block-transfer size) and a 3×w32 fallback in `Reg::ddma` for small caps.

## 2026-10-25 14:40 — SoapySDR: full 40 MHz at 40 MS/s
- Soapy module: at 40 MS/s it runs 40 MHz channel width + vendor BW40 DFIR (bandwidth 40 MHz;
  setBandwidth <= 25 MHz selects the 20 MHz path); centre → primary channel (centre − 10 MHz).
  Below 40 MS/s it stays at 20 MHz width. Verified: 40,003,839 S/s, 0 overflows, −6 dB floor
  −20.0…+20.0 MHz; retune/gain/re-open clean; gqrx live at 5190 MHz (`evidence/phase4-soapy-gqrx-40m-bw40.png`).
  A narrow spur near 5198 MHz (also seen by the wide-tap agent) is open.

## 2026-10-25 15:30 — 8822C C2H partly working; devourer DFIR PR opened
- 8812CU C2H: staging and the engine work (0x298 walks the packet); with RX filtered nothing reaches
  bulk-IN; with all frames accepted and the CPU halted 15/64 1 KiB C2H packets arrive. Jaguar3 RX DMA
  seems to flush only under aggregation; with aggregation on the request is not accepted. Details and
  next steps: `notes/cu-custom-code.md`.
- devourer: branch `pr/jaguar2-rx-dfir-by-bw` (8822B RX DFIR by width, vendor values), verified:
  patched devourer alone gives ±19.9 MHz (BW40) / ±38 MHz + genuine 80 MS/s (BW80) on the LA ring; rxdemo
  20 MHz frame counts unchanged within noise; ctest 83/83. **PR: OpenIPC/devourer#497.** The local
  devourer clone is back on master (0bf1957); wifi-sdr keeps `--dfir` / the Soapy BW40 path until it
  merges. Evidence: `evidence/devourer-dfir-ab.txt`.

## 2026-10-25 16:30 — 8822C C2H works; address map found
- The missing 8822C C2H packets were devourer's Jaguar3 coex/phydm runtime thread, which keeps a
  bulk-IN read posted when no RX loop runs (usbmon showed every packet on the wire). With the thread
  off (devourer branch `pr/jaguar3-runtime-thread-optional`, `tuning.j3_runtime_thread`; `Session`
  sets it via SFINAE): host C2H 1600/1600 at 16 KiB; CPU bench 1024/1024 ×3 at 44.7 MB/s.
- C2H→TX map on the 8822C (`wsdr_cu c2hmap`): each bank splits at offset 0x6000; table in
  `notes/cu-custom-code.md`. Next: 8822C LA ring config + streamer with a 5-chunk layout.

## 2026-10-25 12:45 — 8822C streamer works (USB 2, both paths)
- `La8822c` (Jaguar3 LA dialect) gives a live free-running ring; `latime8822c.S` confirms fs = 80 MHz
  >> rate. `stream8822c.S` ships each bank as five C2H packets around the 0x6000 segment split.
- Synthetic 5 s exact; live 60 s at 5 MS/s and 60 s at 2.5 MS/s, zero faults; offline beacon grid
  clean, 0 slips. Dual-path recording: B leads A by 401 ns. One 26 ms-late bank with depth 32 and two
  output files → default depth 256.
- Opened OpenIPC/devourer#498 (optional Jaguar3 runtime thread). MT7612U research agent running.

## 2026-10-25 13:10 — MT7612U research (Opus agent, static RE; no capture yet)
- MCU is Andes NDS32; firmware download has no signature check, and the stock firmware's in-band
  commands 8–12 (burst/random read/write) reach any MCU-bus address → RAM-only custom code looks
  feasible without a modified image [I].
- No IQ ring like Realtek's LA mode. Best candidate: the PBF "ADC dump" capture (0x0440 / 0x0400[14],
  SMM 0x4000 / PKT 0x8000), compiled out for RLT MACs in the vendor driver but likely present [I/?].
- The adapter wedged and dropped off xHCI 67:00.4 during the first devourer bring-up (verified: port
  8-1 does not enumerate). Needs a physical replug, preferably on another port. `notes/mt7612u-sdr.md`.

## 2026-10-25 13:30 — 8812CU fixed gain + SoapySDR; #498 review fixed
- 8822C fixed gain: OFDM CCA off 0x1D58[11:3] = 0x1FF + CCK 0x1A14[9:8] = 3 + IGI 0x1D70; ~1.0 dB per
  IGI step; CCA on compresses frames 6–8 dB at the same IGI, CCA off does not.
- Soapy module drives both adapters (`pid=0xc812` picks the 8812CU; 8812BU stays the default) and
  gives the 8812CU two coherent channels. 20 s two-channel 5 MS/s, retune/gain/re-open, no overflows.
- #498 qodo review: StartRxLoop's phydm worker still ran DIG with the runtime thread off (reproduced:
  IGI=0x1e). Fix 4afa386: skip_dig honoured on Jaguar3; docs scoped. Replied and resolved.
  `evidence/devourer-j3-skipdig-ab.txt`.

## 2026-10-25 14:10 — MT7612U: the PBF ADC capture does not exist on the RLT MAC
- Live test through mt76x2u debugfs (monitor mode ch36, registers restored): the vendor
  Set_ADCDump_Proc sequence captures nothing; 0x440 reads back 0x3f3f3f3f after writing all ones
  (four 6-bit fields, no start bit); the RLT header has no CAP_MODE. No raw-IQ path known on the
  MT7612U. Mtk79ICAP (MT7921AU, RBIST/ICAP, 80 MS/s) is the MediaTek route.
- 8812CU live two-path viewer `tools/cu_live.py` shown on the desktop.

## 2026-10-25 14:45 — core as a library for wsdr-studio
- devourer pinned as submodule `external/devourer` (fork 4afa386); the J3 runtime switch is now
  mandatory at compile time (no silent SFINAE fallback).
- CMake subproject-safe (3.21, CURRENT_SOURCE/BINARY_DIR, `wsdr_fw`); `wsdrcore` streams both chips
  (8822C pieces moved in); tools/Soapy only when top-level. Verified with an empty consumer project.
- `Session::open` throws `OpenError` (not found / permission / busy). Streamers build `C2hRxPath`
  inside the try (an unplug becomes a stream error).
- `Receiver` (src/receiver.*): app-facing open/start/set/status with raw-bank sink, lost/error states.
  `wsdr_rxtest`: 8812BU 40 MS/s 10 s with a ch36→44 retune, 48253 banks, 0 restarts, sink 1.1 µs/bank.
- 8812CU unplugged at ~13:57 (clean USB disconnect, not during a test); its regression is pending.


## 2026-11-22 — 8812BU RX-DMA stall under fast retunes: in-place re-open, Receiver sweep
- Field report (now-studio's 5 GHz scanner: 14 centres, 40 MS/s wide, a `set` every ~350 ms): ~12
  stalls/h. Mid-run (banks 629/846/1256), "no packet within timeout"; after that every start arms
  (DMEM state 1, t_arm advancing, r7c0 0x800000cb) but no packet reaches bulk-IN. CPU reload + LA
  configure never recovers (15 starts); a full re-open does. Same signature as the 65:00.3 C2H wedge
  (LOG 2026-10-25 11:40), here on the good controller 67:00.3 at a far lower rate.
- `Receiver` now re-opens the adapter in place (full bring-up, same bus/port) at the 2nd and 4th
  consecutive fault, Error only at the 5th. Measured: 7 re-opens in 10 min, all recovered, ~2.3 s each.
- `Receiver::sweep(centres, dwell_s, gap_s)`: one run per centre, BankMeta step/pass. 5 min each,
  same 14 centres, 160 ms dwell: gap 0 → 223 ms/step, 5 stalls in 1369 runs (0.37 %); gap 30 ms →
  245 ms/step (p90 246), 2 stalls in 1208 runs (0.17 %, the set loop's ~0.11 %). Short runs, so
  suggestive only.
- The "no first packet in 20 ms, starting again" retries show the stall's exact state (state 1,
  r7c0 800000cb) and cluster right before stalls (3 of 6, then 2 of 2 episodes; ~1 retry in 250 runs).
  They look like an early symptom of the RX path failing, not a cause. Open: what degrades it.

## 2026-11-30 — the RX-DMA stall: per time, USB 3 only, not frames (8812BU, xHCI 67:00.3)
- Same signature as 2026-11-22: mid-stream "no packet within timeout", then starts that arm (state 1,
  r7c0 800000cb) and get nothing until a re-open. origin/main and #20-#22 alike (alternating runs:
  40 MS/s 8 vs 4-9 restarts in 4 x 20 s; 20 MS/s at 2484 MHz 6 vs 8, at 5600 MHz 3 vs 0 in 4 x 8 s).
- `wsdr_probe stream` (stops at the first fault), 15 s runs, fixed gain, CCA off, dma 4, USB 3:
  20 MS/s at 2484 MHz 2 of 6, at 5600 MHz 1 of 6; 5 MS/s 1 of 6; 40 MS/s 2 of 6. Faults at 1.1-14.7 s
  after the start, spread evenly: about one per 60-90 s of streaming whatever the rate, so per time,
  not per transfer (the 65:00.3 wedge of 2026-10-25 was per request). On USB 2, 5 and 2.5 MS/s: 0 in
  ~150 s.
- strays 0 in every run (no MAC RX frame reaches bulk-IN), no xHCI message in the kernel log at a
  stall, no USB 3 LPM on the port (no usb3_hardware_lpm_* attributes; power/control on).
- Later the same day, with root: usbmon shows the chip's bulk-IN going quiet with 31 transfers posted and
  EP0 still answering in ~0.1 ms. `wsdr_probe stallfix`: cycling RXDMA_EN (REG_CR bit 3) clears the
  wedge (6 of 6); the streamer does it on a start retry. 40 MS/s, 5 min: 11 re-opens / 36.53 MS/s
  before, 0 / 39.39 MS/s after. FINDINGS "The RX-DMA stall and its recovery".
- Then the port: xHCI trace (mono clock) on bus 6 over 9 stalls in 240 s at 40 MS/s: no port status
  or link-state event and no error completion before any of them. Moved to bus 8 (67:00.4): 0 stalls
  in 240 s of `stallfix`, and 0 restarts / 39.99 MS/s in 5 min with and without the fix. The trigger
  is per port; the host never sees it. `stallfix` now keeps going after a stall the restart itself
  clears, and its stall line has `t_mono` (CLOCK_MONOTONIC) to line up with an ftrace.

## 2026-11-30 — the band of the bring-up set the receive path (8812BU)
- A hands-on wsdr-studio test showed the floor at the same settings 12-13 dB apart between sessions:
  the one started on 2.4 GHz and retuned to 5 GHz was high. A daemon script (open in one band, retune,
  record, four combinations, two rounds) reproduced it to 0.1 dB. `wsdr_probe bandswitch` pinned the
  coex antenna switch 0xcbc[9:8], which only the bring-up writes; with it re-applied the 5G floor still
  sat 5 dB low, and `wsdr_probe bbdump` (native vs retuned register diff) pointed at RF18's 5G band
  bits. devourer (OpenIPC/devourer#612) re-applies both on a band change; the four
  combinations then agree within 0.4 dB. FINDINGS "The band of the bring-up".

## 2026-12-03 — lossless packing of raw recordings (user: disk use)
- Measured on passive AB recordings first: bits [63:48] always zero, ~4 bits of entropy per field, zstd
  -1 2.5x, a per-block bit-width packer 2.8x, signal above noise 1.6 % of the time. The user chose the
  packer and dropping the zero bits (lossless); storing only the bursts stays an idea (lossy).
- `src/pk48.h`; `wsdr_probe stream --raw` (pk48) and `--raw-u64` (new on main; the doa-station branch
  had --raw as the plain words), `wsdr_probe pack/unpack`, `build/libpk48.so`, `tools/pk48.py`.
  2.82-2.83x, bit-exact, writer 18 % of a core, no stale bank at full rate. FINDINGS "Lossless packing".
- A first numpy decoder ran at 150 MB/s of words (gathers dominate); the C++ decoder through ctypes
  runs at 2.2 GB/s, with numpy kept as the fallback.

## 2026-12-03 — recording in the core library (user: recording belongs in wifi-sdr, the studio calls it)
- `src/recording.h`: RecFile (synchronous: pk48, u64, cs16, SigMF; writeback behind, whole samples,
  fsync, metadata by rename; ported from wsdr-studio's SigMF recorder) and Recorder (preallocated ring +
  writer thread; push() only copies). wsdr_probe and wsdr_cu stream write through it (`--format`).
- The 8812CU's words use all 64 bits ([63:56] a 0x20 tag, [31:24] receive-state flags under AGC), so the
  8822B layout stored every CU bank raw. pk48 version 2 adds a word layout to the file header; layout 1
  packs the CU's flag bytes XORed with each bank's most common value: 2.4x fixed gain, 1.7x AGC.
- `recording_test` (offline) and live runs on both adapters, receive only.
- Merge gate on #32 (three reviewers): a layout-1 bank of words unlike the 8822C's packed past
  `max_bytes` (heap overflow; `pack ... cu` on random words segfaulted): the encoder now sizes the bank
  from its widths first and stores it raw at >= 8n bytes. Recorder ends the file at the first dropped bank
  (it had kept going, leaving gaps); a failed open removes what it created; SigMF extras go under
  `wsdr:extra`. wsdr_probe and wsdr_cu stream through Recorder (wsdr_probe's own ring removed; wsdr_cu no
  longer writes on the USB callback).

## 2026-12-09 — PR 39 (8812BU 20 MS/s BW20 DFIR) and PR 40 (configure reads) on the cabled bench
- Two 8812BUs, both on USB 2: RX bus 1 (gapped 20 MS/s), TX bus 7 (`wsdr_txprobe`, 50 dB cabled).
- #39: BW20 suppresses a tone 15 MHz off by 25-27 dB (fpvDROID saw 17 dB at 12.4 MHz). With the chip AGC on,
  BW20 freezes the LA at 40 MHz width under OFDM (~9000 runs/s), from the 0xc20/0xe20[31] bit, which is also
  what filters. `dfir_for` now keeps BW40 with AGC on. FINDINGS §4, `evidence/rate20-dfir/`.
- #40: a libusb control-transfer log (LD_PRELOAD) of main vs the branch: every write identical (address,
  value, order) except the duplicate MAC RX block; 22 transfers fewer at the first stream start, 18 at the
  second (no DFIR written).

## 2026-12-09 — late banks dropped instead of restarts (#41, from fpvDROID / Play RX)
- `wsdr_rxtest --sink-stall` makes the host stop collecting on purpose. Past the posted transfers every stall
  restarted the stream. The Receiver now drops overrun banks (`StreamCfg::drop_late`, `BankMeta::gap`,
  `RxStatus::drops`) and skips the packet pieces an overrun leaves; `RxStatus::gave_up` names why it stopped.
- fpvDROID's burst rule (4 drops in 64 banks) restarted on 55-70 ms stalls at 2.5 MS/s that the stream got
  through: the limit is now a quarter of the last 0.5 s. Without skipping the pieces, 40 MS/s still restarted
  on most stalls (framing, len 24..16384). Final: 0 restarts for stalls up to ~2.5x the posted transfers'
  time on USB 3 and 100 ms on USB 2; gaps exact. FINDINGS "A late bank is dropped", `evidence/bank-drops/`.

## 2026-12-09 — the on-chip program skips a late bank (#41; user: verify it before #34)
- `stream8822b.S` skips a bank it would start too late (DMEM +0x34 limit, +0x38 count, trailer +36, fpvDROID's
  layout, so #34's pulse count fits at +16). Drops per pause fell to the overrun (40 MS/s: ~4x fewer). The first
  host read the count at +32 and saw every jump as lost banks: fixed, and a seq jump the count does not
  explain now drops up to the trailer's bank instead of ending the run. FINDINGS "The on-chip program skips".

## 2026-12-09 — live-gain resend, forced USB 3 switch, the restart after a fault (#41)
- Fault injection by LD_PRELOAD (`evidence/restart-hole/pipefail.c`) for what the bench does not do by itself:
  refused live-gain transfers (now resent: 93 restarts -> 0), and faults on a healthy stream to time restarts.
- The restart's hole: 151 ms (100 ms pause + 30 ms drain) -> 38 ms (10 + 10); no start needed a retry at any
  setting tried, clean or after an overrun. `wsdr_rxtest` prints the holes. `request_usb3` force, tested on a
  chip set to "already tried" by hand. FINDINGS "Faults that need no restart".

## 2026-12-09 — guard_us 4 at 40 MS/s (#41, fpvDROID PR 58)
- No stale banks on this host at 20, 8 or 4 us (60 s each, twice); 4 us raises the margin from 4 to 20 us, which
  is what a slower host needs. The Receiver uses it for continuous 40 MS/s on the 8812BU. `evidence/guard/`.

## 2026-12-09 — The Receiver in a browser (#41, after kepyur)
- `web/`: wsdrcore as WebAssembly over WebUSB plus a test page. The stream's reads are posted from JavaScript
  (`src/bulkin_js.h`, from gilankpam/wifi-sdr kepyur-base), here with back-pressure. Emscripten 4.0.12
  (7.0's libc++ breaks libusb 1.0.29's backend).
- Chrome for Testing on Linux, USB 3: depth 512 takes 40 MS/s from 2.0-2.7 % dropped banks to 0.003-0.14 % (median 0.04 %); libusb's own
  reader stays at 6 %. Pauses up to ~50 ms are absorbed by the ring. `evidence/web/`.

## 2026-12-09 — Stale banks reported; a lead on the RX-DMA stall (#41)
- `BankMeta::stale` and `RxStatus::stale` (after fpvDROID PR 58): the stream's stale-bank check reaches a Receiver's sink.
  With a -20 us test wait 15 844 banks were flagged and the sink saw all of them; at the 4 us wait, 0 in 30 s.
  `evidence/stale/`.
- FINDINGS "The RX-DMA stall": fpvDROID's measurements of what sets it off (their `c2h-wedge.md`).

## 2026-12-14 — Two adapters at once: capture time, crystals, a recording that keeps its holes
- For diversity receivers that merge decoded frames (fpvDROID first). Two 8812BUs on one host, passive.
  `evidence/dual-adapter/REPORT.md`; FINDINGS "Two adapters at once".
- MEASURED: the same sample's `t_utc` agrees between the adapters to +-26 us (31 recordings); crystal offset
  -12.2..-13.5 ppm, the same on the sample clock and the carrier (within 0.06 ppm, 5 GHz and 2.4 GHz); a
  second adapter adds no faults.
- Built: `RecOpts::index` (`PREFIX.banks`: seq, t_utc, gen per bank; the recording goes on through holes and
  restarts), `wsdr_rxtest --rec`, `tools/pair_check.py`. Left out on purpose: a dual-stream tool, a pair
  tracker, a receiver group, Soapy time, a CaptureClock rate fit.

## 2026-12-17 — MT7922 under zrgravity/mt7922-sdr (desk PC, not a wifi-sdr backend)
- The desk PC's own MT7922 passed their identity gate and streamed 40 and 80 MS/s continuous (0 drops, 2 s runs) and
  160 MS/s gapped (PCIe 2.0 x1 limit), 2.4 GHz only. Built for Ubuntu 7.0.0-48 with three of six patch hunks reworked.
  Wi-Fi and Bluetooth back after `sdr-down.sh`, no reboot. `notes/mt7922-sdr.md`, `evidence/mt7922/`.
- MEASURED: manual gain finds 1247 802.11b windows where the PHY AGC finds 1; 51-word zero-IQ runs at packet onsets
  (open). Next: 5 GHz tables read from our die through the stock firmware, then the zero runs, then a benchmark
  against the 8812BU.

## 2026-12-18 — SoapySDR: the MT7922; Receiver tunes it above 6155 MHz
- The Soapy module lists the MT7922 (`pid=0x0616`, after the USB adapters) while `/dev/mt7921_sdr` exists: 40 MS/s on two channels,
  80 MS/s on one, 2.4 / 5 / 6 GHz, gain element "RF". `tools/soapy_check.py` (5 s, retunes, a gain change, re-open) at 5180, 6145,
  6400 and 2437 MHz and at 80 MS/s: 0 overflows; GNU Radio 3 s+ at 40 and 80 MS/s at full rate. The 8812BU at 40 MS/s as before.
- `Receiver::channel_for` held the MT7922 to the Realtek chips' top centre (6155 MHz at 40 MHz width): it now goes to 6440 (`mt`
  argument, also on `centre_for` / `in_reach`). The card's driver reports 6400 MHz tuned; no known signal was received up there.

## 2026-12-18 — MT7922: transmit bursts (`Receiver::send`, Soapy TX)
- `Receiver::send` passes int16 I/Q to the module's new MT7921_SDR_TX call, which enforces 5805 MHz, the lowest power and 8 s, and
  switches the transmitter off whatever happens. `RxCaps::tx` says whether the module was loaded with transmit allowed.
- Soapy: one TX channel (CS16, CF32); a burst goes out at SOAPY_SDR_END_BURST or deactivateStream; refused while RX is active.
- On the card, 3 s bursts at 5 MS/s: 24.2 dB in mt-wifi-sdr's link benchmark through Soapy and 24.2 through the module's own tool (four
  each, alternating); RX before and after TX on one device 2 s at 40 MS/s without an error.

## 2026-12-18 — MT7922: grid sweeps, the card id, sample gaps
- `Receiver::sweep` with a grid runs on the MT7922. At 150, 300, 500 and 1000 ms with gap 0 a step loses ~13.5 ms within a band, up
  to 25 ms between 5 and 6 GHz and 38 ms into 2.4 GHz; with a 50 ms gap nothing more. 0 late steps. A step outside the card's bands
  is an Error for its time, then the sweep goes on (it stopped there before). `BankMeta::seq` counts on across runs.
- `RxCaps::mac` from the module parameter `sdr_mac` (mt-wifi-sdr d8b18f4 or later; else empty).
- MEASURED: the card's program pauses 0.7-1.6 ms now and then (normally 2 us a turn) and loses samples ("device gaps"). Not from
  retuning: 2 in 384 s with the stream left alone, 7 in 468 s with a TUNE every 40 ms (no clear difference). Cause open.
- The Receiver read the card's loss counters every 100 ms, so banks after a gap went out as continuous for up to that long, and a gap
  late in a sweep step was never reported. Now before every delivery. With the sink held for 1 s: banks up to 1000 ms old before,
  3 ms now. CPU for that: no more than the run-to-run spread plus ~0.01 s a second.

## 2026-12-18 — MT7922: the sample gaps came from the host; follow-ups to the grid sweeps
- The entry above called the cause open: the module's receive threads ran at normal priority and came late on a busy host. With 8
  compilers running, 12 of 12 ten-second streams had a pause on the card; at real-time priority (mt-wifi-sdr 9084a3b) 0 of 11, also 0
  of 22 idle or reading a big file from memory. Receiver under that load, 15 s each at 40 and 80 MS/s and on a 150 ms grid: 0 restarts.
- A frequency change that needs no restart now reaches `BankMeta::shift_hz` on the MT7922, and `max_shift_hz` moves to the nearest
  centre once the changes stop, as on the Realtek chips. Before, such a change did nothing until the next restart.
- The status is Starting while a run is tuned or waits for its slot; a loss among samples that are thrown away no longer restarts
  the stream; `wsdr_rxtest` goes on past a sweep step out of reach.

## 2026-12-18 — MT7922 in gqrx and SDR++ through SoapySDR
- gqrx 2.17.7 (gr-osmosdr) at 40 and 80 MS/s: tuned to lines measured straight through SoapySDR, it reads 2424.10 MHz 11 dB over
  its surroundings (13 dB direct) and 5328.22 MHz 3 dB (3 dB). 2.4, 5 and 6 GHz tune; no loss in 13 streams; 1.3 and 1.9 CPU cores.
- SDR++ (source of 2026-12-15) with OPT_BUILD_SOAPY_SOURCE=ON at 40 MS/s: the same 2.4 GHz lines and the card's own 6400.000 MHz
  line where they belong; 20 starts and stops without a loss. The official nightly for Ubuntu 26.04 has no SoapySDR module.

## 2026-12-18 — MT7922: dropouts while transmitting, found and fixed in the module
- The card's own receiver was left on and woke up for ~0.1 s after every burst; a burst sent in that time was cut again and again. The
  module now switches it off for each burst: 40 bursts of 1 s, all provoked, without a dropout. No change in this library.

## 2026-12-19 — MT7922: correctness review
- A gain change is compared in the card's own steps: 12.0 to 12.5 dB did nothing before, while `applied_gain_db()` showed the new value.
- SoapySDR transmit: a burst that is cut short now reads as an error in `readStreamStatus`, and one over the limit is refused up to its end;
  before, the pieces written after the refusal went out as a burst of their own.
- The first ~0.1 s of receiving right after a burst is not clean (wrong level, short zero runs): the card's own receiver wakes up.

## 2026-12-19 — MT7922: gain steps, receiving after a burst
- Two gain settings shared 7.6 dB, so a change from about 7 to 8 dB still did nothing. The next LNA step now begins half an LPF step below it, and no
  two settings give the same value. Found in wsdr-studio's review.
- The module now starts a stream 0.3 s after a burst at the earliest, because the samples are disturbed before that.

## 2026-12-19 — MT7922: breaks marked in the driver
- `mt7921_sdr_ioctl.h` from mt-wifi-sdr: new `MT7921_SDR_BREAKS`, and `read()` stops at a break. Needed for 160 MS/s, where the card sends pieces of 83968
  samples with gaps between them. Nothing here uses it yet; 40 and 80 MS/s are unchanged.

**MT7922: 160 MS/s, gapped (`rate_sel` -1).** Chain 0 only. The card sends contiguous pieces of 83968 samples (0.525 ms)
with ~0.38 ms missing between them; the module marks the pieces (MT7921_SDR_BREAKS, wifi-sdr #75) and a bank is made from
one piece only: 56.8 % of the time in whole banks, 10 s at 5250 MHz without a restart. Checked in the samples with an ELRS
link on the air: its chirps run on over the block boundaries inside every bank, and jump in 77 % of every tenth "bank" taken
half a bank later. At 6185 MHz the noise within +-15 MHz of the centre was 6-7 dB over the rest: a driver fault, not the card
(after a band change the first stream ran with a 20 MHz analog filter, so the edges were too low; less so at 40 and 80 MS/s).
Fixed in mt-wifi-sdr 886e15c the same day: now flat within about 4 dB over the inner 140 MHz. An 8812BU runs as before at
40 MS/s and gapped 80 MS/s, and refuses -1.
A piece arrives more slowly than it was captured, so only its first bank is stamped by arrival (less what came in after it and
still waits) and the others follow at 51.2 us. Limits: the rest of the piece a run starts in is stamped up to 0.34 ms
late, and a pause of the host right at a run's first read makes that piece's stamps early by the pause (later pieces: 0.39 ms at
most). A reader paused for 0.1 s, nothing lost: the pieces' stamps stayed within 0.6 ms of one every 0.901 ms.
A retune throws away everything that waits (a short read only means a break there): 2412 and 2484 MHz in turn, none of the first
760 banks at 2484 held a signal of the 2.4 GHz band 20 MHz or more over the centre, 60 % did at 2412. A reader stopped for 0.6 s: the
loss is reported and the stream restarts once.

## 2026-12-19 — MT7922: transmit gain
- `Receiver::send` takes `gain_db`, and the Soapy module has a TX gain element "TX": 0 (the default, the lowest power) to 9.5 dB, if the module has
  `MT7921_SDR_TX_GAIN` (mt-wifi-sdr b08c789). Checked with three bursts at 5 and 9.5 dB through SoapySDR: within 0.6 dB, signal quality as before.

## 2026-12-19 — MT7922: transmit stream
- `Receiver::tx_start`, `tx_write` and `tx_stop` replace `Receiver::send`, and the Soapy module's TX channel passes samples on as they come instead of collecting a burst of at
  most 8 s: continuous signals, or packets with silence between them. Needs mt-wifi-sdr's `MT7921_SDR_TX_START`.
- Checked on the card with nothing on air (`evidence/mt7922/tx-stream/`): 5 s at 1 and 5 MS/s as CS16 and CF32, 60 packets with silence only between them, a new start after 10 s of
  nothing and after a held-up feeder, deactivate from another thread, RX and TX in turns, 10 s from GNU Radio's `soapy.sink`: every sample
  reached the card (but for the held-up feeder), no gaps inside a signal. 108 packets of 20,000 to 130,000 samples from GNU Radio (`pdu_to_tagged_stream` with an output buffer of 262,144, `rehearsal.txt`): silence only between them.
- Too many samples (`overload.py`): writeStream waits or returns SOAPY_SDR_TIMEOUT, nothing is lost, packets go out without a pause. GNU Radio 3.10's `pdu_to_tagged_stream` looked at its waiting packets
  only now and then once its output buffer had been full (seen without Soapy too, run not kept); `set_blkd_input_timer_value(1)` cured it.
- On air, 22 s (`onair.txt`): 221 packets (1527 frames) from SoapySDR and GNU Radio, none lost, no wrong QPSK bit, no break inside a packet; 10 s continuous from GNU Radio without a dip.
  From the write, or from GNU Radio's message, to the air 4 ms (median; the slowest 20 ms, probably the first packet, which switches the
  transmitter on).

## 2026-12-19 — MT7922: transmit stream with a short delay
- Soapy stream argument `tx_ahead=N` (GNU Radio: `stream_args`): writeStream takes samples only while no more than N wait. Needs mt-wifi-sdr's `MT7921_SDR_TX_AHEAD`.
- With nothing on air (`evidence/mt7922/tx-latency/`), packets of 10,000 samples as fast as they are taken, a real-time client: with 4096 at most about 7 ms from writeStream to the DAC at 5 MS/s
  (about 33 without the argument), 12 at 2.5 and 30 at 1 MS/s (the measured 9.7, 15.6 and 34.0 ms include the switch-off); no gaps. GNU Radio with `tx_ahead=4096` and real-time scheduling:
  3 s without a gap.
- 2.5 MS/s is in the list of transmit rates.

## 2026-12-20 — MT7921
- The Receiver and the Soapy module take the MT7921 (`pid=0x7961`) under the same mt-wifi-sdr module: 40 and 80 MS/s, 2.4 and 5 GHz, a sixth LNA step, no 160 MS/s, no
  transmitting. What differs from the MT7922 is in `src/mt_chip.h`; the card is told apart by its PCI id, and asking for the other one's pid is refused.
- On the card (a Celeron J4125), `wsdr_rxtest`: 40 MS/s on both chains and 80 MS/s on one, retune, band change, sweep, gain steps, AGC, 6 GHz refused: no loss, no restart. The Soapy
  module can't keep up there with DC removal on; the same with a simulated card, while the desk PC does every rate with a third of a core.
- Soapy on the card, 40 MS/s on both channels, gain 25 and 40: a Wi-Fi channel 11 network is at 2462 MHz from centres 2447, 2457 and 2467, its carrier 22-24 kHz off each time, and its
  beacons say channel 11. Gain: the driver got the right LNA and LPF step at 8 settings, and the noise rises at the top. With DC removal off, 80 MS/s gave 78 on that Celeron. A client that can't keep up gets samples from before a change for up to about 0.7 s.
- Strong signals outside the 40 MHz fold in: "2452 MHz" at centres 2437 and 2447 was a network whose beacons say channel 1 (2412 MHz). The MT7922 does the same. Don't take one centre as proof of a channel.
- MT7922 with this code, receive only: `wsdr_rxtest` at 40, 80 and 160 MS/s (gapped) on 2.4, 5 and 6 GHz, retune, band change, sweep, gain steps, AGC, and Soapy's tuning on both
  channels: no loss, the gain steps as before.

## 2026-12-20 — MediaTek: choice of chain at 80 and 160 MS/s; SoapySDR reports a fault
- `RxSettings::chain` (0, 1) picks the chain where only one streams; it comes as path A, and `BankMeta::chain` says which. In the Soapy module a stream of channel 1 alone gets chain 1
  (before: zeros at 80 MS/s); of both channels, chain 0 as before. `wsdr_rxtest --chain 1`. Which chain hears better varies by several dB (mt-wifi-sdr ROADMAP D).
- All adapters: when the Receiver restarts a stream after a fault (samples lost on the card, for one), `readStream` now returns `SOAPY_SDR_OVERFLOW` before the first samples after it. A restart
  after a setting the client changed is not reported, as before.

## 2026-12-20 — MediaTek: 5 GHz up to 5945 MHz
- Centres up to 5945 MHz on the MT7921 and without the gap at 5850-5925 on the MT7922; needs mt-wifi-sdr 0228e70 (older modules refuse them, and the Receiver ends with an error). On both cards 5855 to
  5945 MHz streamed at 40 and 80 MS/s without a loss, and analog video at 5806 MHz came in on frequency from every centre tried (mt-wifi-sdr FINDINGS "The top of 5 GHz"). Nothing sent above 5850 received yet.
