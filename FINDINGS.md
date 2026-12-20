# FINDINGS

Register maps, protocol notes, firmware behaviour and quirks, written for someone who has not read the
journal. Each claim cites its evidence (a file in `evidence/`, a capture in `captures/` — regenerable,
not in git — or a source file:line). Verified vs inferred is marked.

## Conventions
- "devourer" = OpenIPC/devourer at 0bf1957 (local clone `~/dev/snokvist/devourer`, `$DVR`).
- "ac54" = djObsidian/ac54_sdr at 2b41f98 (`ref/ac54_sdr`). **No LICENSE** → used as documentation of a
  technique only; no code copied (NEEDS N4). Full read-out with file:line citations:
  [`notes/ac54-analysis.md`](notes/ac54-analysis.md).
- LA = phydm "logic analyzer" / ADC-sampling mode. Sample word = one u64 in the TX-FIFO ring.

---

## 1. Bench units

| | RTL8812BU `0bda:b812` | RTL8812CU `0bda:c812` |
|---|---|---|
| die / cut | 8822B cut 3 (UMC), SYS_CFG1 0x0c493d37 | 8822C cut 5 (UMC), SYS_CFG1 0x0c495d37 |
| chains | 2T2R | 2T2R |
| EFUSE | id 0x8129, rfe_type 3 (stable 4/4 reads) | id 0x8129, rfe_type 3 (stable 4/4) |
| USB as found | **SuperSpeed 5000M**, bcdUSB 3.00, bulk MPS 1024 | **High-Speed 480M**, bcdUSB 2.00, bulk MPS 512 |
| vendor FW boot (devourer DLFW) | OK, 0x80 = 0xC078 | OK, 0x80 = 0xC078 |
| doctor | HEALTHY ch1 (1899 ok / 636 crc) | HEALTHY ch36 (2676 ok / 0 crc) |

Evidence: `evidence/phase0/doctor-8812{bu,cu}-*.{jsonl,stderr}`.

- The 8812BU was already in USB 3 mode because `rtw88_8822bu` performs the USB2→USB3 mode switch at probe
  and it persists until power loss. A cold-plugged unit enumerates USB 2 first (ac54 `tools/usb3.c`;
  rtw88 `rtw_usb_switch_mode_new`). **Not a permanent change** — a register write, lost on power-off.
- The 8812CU came up on a USB 2 root port with bcdUSB 2.00. **This board cannot switch to USB 3**
  (2026-10-25): in the 8812BU's USB 3 port (xHCI 0000:67:00.3, SS bus 6) it enumerates at 480M, and
  `rtw88_8822cu` (kernel 7.0, `switch_usb_mode=Y`, `debug_mask` on) logs "Switching to USB 3 mode
  disabled by chip's efuse". The board does not appear to be wired for USB 3 either. So this 8812CU
  is USB 2 only: continuous streaming tops out at 5 MS/s (both paths, 40 MB/s); wider spans would
  need gapped capture (burst at 40 MS/s, ship over USB 2, ~12 % duty).
- USB-2 ceiling: ~35–40 MB/s of bulk payload in practice → 20 Msps of 16-bit IQ (80 MB/s) cannot fit;
  12-bit packed at 20 Msps (60 MB/s) cannot either. Without USB 3 the 8812CU tops out near 10 Msps (24-bit)
  — to be measured, not assumed.

## 2. LA-mode sample path, measured on these units (Phase 1)

Tool: devourer `rxdemo` with `DEVOURER_LA_CAPTURE` (src/LaCapture.cpp); analysis `tools/la_analyze.py`
(burst detection, PSD, L-LTF correlation for x and conj(x), CFO), `tools/phase1_figure.py`.

### Layout (verified on both chips)
- `dma0` + dbg port `0x880`: **one complex sample per u64**, 12-bit two's complement,
  **path A: I = [11:0], Q = [23:12]**. 8822C additionally carries **path B: Q = [43:32], I = [55:44]**.
  8822B high dword is all zero at this setting.
- Orientation: with this layout, ambient-frame L-LTFs correlate against the reference L-LTF and **not**
  against its mirror. 8812BU: 4/4 detections correct (peak 0.69–0.78 vs ≤0.44 conjugated). 8812CU: 9/9
  correct on both paths (0.78–0.97 vs ≤0.46). The L-LTF tone set is asymmetric in k, so a spectrally
  inverted capture would correlate as conj(x). Evidence: `evidence/phase1-*-cca-20M*.json`.
- Frequency placement: tuned to ch37 (5185 MHz) at 40 Msps, the ch36 AP (5180) is detected **only** after a
  −5 MHz shift, never at 0 or +5 — both chips, both 8822C paths. Figures:
  `evidence/phase1-bu-offcentre.png`, `evidence/phase1-cu-offcentre.png`.
- Rates: at BW20, the `40M` LA rate gives **genuine 40 Msps** (adjacent-duplicate fraction ≤1.5 %; L-LTF
  found with the 40 Msps reference; same CFO as at 20 Msps). ac54 reports the BW20 ADC is 40 Msps and that
  lower LA rates are sample *selection* (no anti-alias filter at that tap: a +11 MHz tone folds to
  −8.96 MHz at 20 Msps) — consistent with the ~±11 MHz passband seen here at 40 Msps.
- CFO of the ch36 AP vs each unit: 8812BU +77…+95 kHz, 8812CU +28…+48 kHz (≈15 and ≈7 ppm at 5180 MHz;
  partly the AP's own offset).

### 8822C two-path coherence (verified)
- Path B **leads** path A by a fixed **≈7.4 samples at 20 Msps (≈370 ns)** in every capture (integer
  part 7 or 8, per-tone phase-slope residual −0.35 / +0.6 respectively). Not physical (≈110 m of path);
  a capture-pipeline skew → **delay B by ~7.4 samples** before any coherent combining.
- After aligning, the per-tone ratio B/A is stable between the two L-LTF symbols to **0.4–4.3° rms**
  (9 frames, 5 captures): the chains share an LO and the capture is phase-coherent.
- Observation (unexplained): at 40 Msps path B's out-of-band floor (|f| > 12 MHz) is ~20 dB higher than
  path A's — path B looks less filtered. Open.

### Quirks
- **CCK freezes the 8822B sample bus.** At ch1 (2.4 GHz) a `crcok`-triggered capture held 16104 of 16384
  words at one constant (0x3d5c57) followed by ~14 µs of live data. On 5 GHz (no CCK) the ring is live
  throughout (max repeated word 112/16384). ac54 independently saw "whole banks of constant IQ" with CCK on
  and streams with `0x808[28]` (CCK block enable) cleared (`ac54-analysis.md` §4). → the streamer must clear
  `0x808[28]`. Not yet tested on the 8822C.
- **Post-AGC bus.** Captured frames sit only a few dB above the idle noise: the gain is switched per frame
  (visible as AGC steps / few-µs holds in |x|). An SDR needs a frozen gain; ac54 lists this as unsolved.
- **BW40 tap unexplained.** With `DEVOURER_BW=40` (RF at ch38 / 5190 MHz, `rf18=0x10926`) the 40M tap still
  shows a ±11 MHz passband centred at 0 and no L-LTF at 0/±10 MHz shifts (7 captures). Either 0x880 is a
  post-DFE primary-channel signal in BW40, or the filter/ADC config differs. Open; streaming targets BW20.
- Readback cost over EP0 (two reads per sample): 16384 samples in **1.22 s on USB 3** (8812BU) vs
  **12.4 s on USB 2** (8812CU). devourer's "~1 s per 1K" figure is a USB-2 number for a different host.
- Manual trigger fires immediately after arm → a manual capture is a random 0.2–0.8 ms window; at
  ≈100–200 ambient frames/s it usually holds no frame. `cca` (frame start) + `t<us>` post-trigger
  reliably holds a preamble.

## 3. Firmware images and the 88xx embedded CPU

Extracted locally by `tools/extract_vendor_fw.sh` / `tools/rtkfw88xx.py` into gitignored `vendor/`
(hashes in `vendor/SHA256SUMS`). Never committed.

- **ac54's "vendor IMEM" is not from the Windows driver.** `ac54/tools/fw_inspect.py:7-16` cuts it from
  `array_mp_8822b_fw_nic` in morrownr/88x2bu-20210702 (d31ffa82) `hal/rtl8822b/hal8822b_fw.c`. That array
  is byte-identical to `/lib/firmware/rtw88/rtw8822b_fw.bin` and devourer `hal/hal8822b_fw.c`
  (8822B NIC v30.20.0, 2020-05-14, image sha256 a72da690…). `rtkfw88xx.py info
  /lib/firmware/rtw88/rtw8822b_fw.bin.zst --ac54 DIR` reproduces ac54's `vendor-imem.bin` exactly
  (149952 B, sha256 f09acd6f6d047ef31bd4c25c950afd5a9d8527331385e752918b1f2f8de17d3f).
- Only **IMEM[0:0x230]** is used (sha256 7a2b616d4c1312dd48dccddb897ed148d5012aa36faa538581922cbcf1ba059d).
  It is: `0x000 jal 0x80000200`; an exception stub at 0x080 jumping to 0x80000329; at 0x200 SP =
  0x8020C000 (DMEM), CP0 Status = 0xff00 (IE=0), CP0 $20 clear 0x800 / set 0x400; fall-through to 0x230.
  Identical in every 8822B build examined (Linux v30.20 NIC/AP/WoW, Windows v28.5 NIC). Hazard: the
  exception vector lands inside whatever code is appended at 0x230 (+0xF8).
- **Header (88xx "3081" format, LE):** sig u16 @0x00, version @0x04, subversion @0x06, build date
  @0x10–0x15, mem_usage @0x18, dmem_addr/size @0x20/0x24, imem_size @0x30, emem_size/addr @0x34/0x38,
  imem_addr @0x3C. Body = DMEM, IMEM, [EMEM], each + 8-byte trailer (u16 XOR of LE halfwords + 6 zero
  bytes). Load address = header address with bit 31 cleared. **No signature field; no secure boot on the
  host download path** (halmac `chk_fw_size` demands the exact size).
- **CPU:** little-endian MIPS executing **MIPS16 / MIPS16e2** (8822B IMEM: 0 MIPS32 `jr ra`/`eret`; 3213
  in-image MIPS16 JALs, 0 JALX). Opcode 10111 is repurposed as CP0 moves. Inferred: Lexra/RLX-class core
  (R3000-style vector at 0x80000080). ac54 found only MIPS16e2 code executes after the vendor prologue.
- **Address map:** OCP/DMA view — 8822B IMEM 0x0, DMEM 0x200000, TX buffer 0x18780000; CPU kseg0 =
  0x80000000 + OCP; uncached kseg1 MAC registers 0xB86x_xxxx (0xB8640568 = REG 0x568), RX SRAM 0xB8700000,
  TX SRAM 0xB8780000.
- **A started CPU can stall at its first MAC-register access until the host reads the MAC block**
  (2026-10-25, issue #2; 8812BU on USB 3, `wsdr_rxtest --sweep` with 3 cores of host load). Now and then
  (47 starts in 1088; ~1 in 20 in wsdr-studio's sweep) stream8822b.S did not arm the LA (0x7C0) after
  `Cpu8822b::start`, then armed at the host's next 0x0568 read, ~20 ms later, to the µs (`t_arm` = the
  host's reading). Host reads of 0x0003 or 0x0080 (system block) did not release it. Polling 0x7C0 from
  right after the start: 0 stalls in ~3000 starts, armed by the first read 97 % of the time. Mechanism
  unknown. Untested on the 8822C, whose streamer starts its CPU the same way.
- **8822C differs:** IMEM at **0x30000**, EMEM at **0x100000** (holds most code), DMEM 0x200000; IROM field
  0x10000; IMEM starts directly with SP/CP0 init (SP 0x80210000, Status 0xfe00) and has **no reset or
  exception vectors** → inferred mask ROM owns reset/exceptions. ac54's "keep vendor prologue, append code"
  does not map 1:1; the 0x09 clock-sync toggle is 8822B-only. Linux images: rtw88 rtw8822c_fw.bin v9.9.15;
  DKMS 88x2cu / devourer hal8822c_fw.c v9.17.0.
- **Download protocol (halmac_fw_88xx.c, identical for B and C):** CPU off (0x03 b2, 0x1D b0) → pltfm reset
  (0x1082 b0; +0x09 b6 on 8822B/8821C) → 0x80 b0 FWDL_EN → each section in 8192-B chunks as reserved page,
  DDMA ch0 (0x1200 SA = 0x18780000+48, 0x1204 DA, 0x1208 = OWN b31 | CHKSUM_EN b29 | len [| CONT b24]) →
  host writes DW_OK/CHKSUM_OK into 0x80 → FW_DW_RDY, CPU on, poll 0x80 == 0xC078 (failure: 0x10FC ==
  0xFAAAAA00 "illegal key").

### Static firmware RE (`notes/fw-disasm.md`): what was cross-checked
A subagent's read-only study of the NIC images; it tags claims [V]/[I]. Checked here against the
vendor sources (`~/dev/snokvist/devourer/reference/rtl88x2cu/hal/`) on 2026-10-25:
- **Register names hold:** `REG_C2H_PKT` 0x0294, `REG_FREERUN_CNT` 0x0568 (the µs timer measured in §4),
  `REG_WMAC_FWPKT_CR` 0x0601 at the cited `halmac_reg2.h` lines.
- **Hardware PSD engine, 8822B (11AC_2 branch):** `phydm_psd.c:461-462` sets control 0x910 and report
  0xf44; a tone index goes in 0x910's low bits, BIT(22) pulses the trigger, it settles
  `10 << (fft_points >> 7)` µs, and the report converts to dB **plus the current IGI**. That gives one
  tone per trigger, magnitude only, no phase: a spectrum-occupancy sensor, not an IQ source.
  **Correction to the study:** on the **8822C** (JGR3 branch) this vendor tree assigns no PSD
  registers. Its 0x1e8c/0x2d90 assignment sits under `#if 0`, so "0x910 on 8822C" is wrong.
- **IQK read-out, 8822C (`halrf_iqk_8822c.c`):** writing 0x40000000 to BB 0x1b38 triggers (:464, :601).
  The result reads as x = 0x1b38[31:20] and y = 0x1b38[19:8] (:439-440): scalar IQ-mismatch estimates,
  not a sample buffer. They could post-correct LA captures offline. The 8822B equivalent is not checked.
- **Stock firmware and gain:** none of the LA, dbg-port or IGI registers appears as a full 32-bit
  constant in either image's literal pool. Per the study's own caveat that is suggestive, not proof,
  since base+offset addressing escapes the scan. It is consistent with §4: the 8822B fixed-gain
  recipe is host-side register writes. The study's §7(b) lists AGC freezing as open; on our 8822B it
  is solved (§4); on the 8822C it is still untested.
- **Not cross-checked:** H2C table locations and index map, call-graph leaf identities, the 8822C entry
  stub, and the §7 leads. Treat them as the study's own claims.

## 4. Continuous streaming data path (ac54, 8822B) — Phase 2

Source: ac54 (`notes/ac54-analysis.md` §2–§8). Status: **transport reproduced on our 8812BU; the
large-packet path is not yet sustainable (see the C2H subsection below).**

```
 ADC (BW20: 40 Msps) ─LA block (free-running, never triggered)─► 128 KiB ring in TX-FIFO SRAM
   0x20000..0x40000 (OCP 0x18780000+off), 8 B/sample, two 64 KiB banks (bank period at 20 Msps = 409.6 µs)
        │  embedded MIPS16e2 program (vendor 0x230 prologue + custom code at IMEM 0x230)
        │  waits on free-running µs counter REG 0x568 (CPU 0xB8640568) for "bank complete"
        ▼  per bank: saves 224-B prefix, writes 24-B RX descriptors in-place, issues 4 overlapping
        │  C2H requests (16352 B each, 24 B overlap, first at bank+200) + 1 prefix/trailer packet
        │  via REG 0x294 (poll bit 16); TX-SRAM→C2H address alias is non-trivial (banks at 0x16000/0x6000)
        ▼
   USB bulk-IN EP 0x84: each transfer = 24-B RX desc (len 14b in [0..1], OWN 0x80 @3, C2H 0x10 @11) + payload
        ▼
   host: ≥32 queued async 64 KiB transfers; checks header, length, overlap bytes, trailer seq ==
   bank, deadline ordering, full 64 KiB coverage, one-ring-lag freshness (≥95 % identical = frozen)
        ▼
   output: interleaved LE int16 I,Q (12-bit × 16)
```

Key preconditions (ac54): MAC RX **must stay enabled** (0x100 |= 0x8a) — disabling it freezes the ADC
writer (their earlier "live" streams were frozen-ring false positives); frames filtered instead
(0x6a0/0x6a2/0x6a4 = 0, 0x608 |= 0x80000, low 16 cleared, RXDMA 0x290 = 14, 0x10c &= ~4); CCK off
(0x808[28] = 0); LA: 0x7c0 = 0 stop, 0x8f8 &= ~0x3c00000, 0x8b4 |= 0x80, 0x95c [11:8] dma_type, [7:5]
rate (fs = 80 MHz >> rate), [4:0] = 3; dbg port 0x8fc = 0; arm 0x7c0 = 0xcb. CPU load: halt → clock-sync
reset (0x1082/0x09) → 0x1080 |= 0x10100 → 0x80 = (old & 0x3800) | 1 → stage image in TXFF at 0x1000 →
DDMA to IMEM 0 → read back and compare → 0x80 = (old & 0x3800) | 0x4078, 0x1d |= 1, 0x03 |= 4.
EP0 reads on SuperSpeed are capped at 504 B per transfer.

Their measured results: 20 Msps for 60 s with 0 faults (single unit, quiet host); 40 Msps only in bursts
(best 0.66 s) — the limit is C2H latency outliers (normal 38–45 µs, worst 369 µs) against a 204.8 µs
opposite-bank window, not USB average throughput. On-chip packing tops out at 3.8 Msps; DDMA at ~15 MB/s.

### Measured on our 8812BU (Phase 3 groundwork)
- Free-running ring (0x7c0 = 0xCB, never triggered) is **live** after devourer `InitWrite` bring-up, with
  MAC RX on and all frames filtered (≈1 % of words identical between two reads; frozen ≥ 95 %). Both dbg
  port 0x0 and 0x880 are live (0x0 tags the upper word bits with a constant; 0x880 leaves them 0) —
  resolves unknown 1. A 128 KiB ring read over EP0 takes 12.5 ms (10.4 MB/s) on USB 3.
- `InitWrite` leaves IGI (0xc50/0xe50 [6:0]) at 0x40 → ≈4 LSB RMS. Pinning IGI is the gain control:
  **≈0.95 dB per step**, noise-floor RMS 198 @0x1c … 9.3 @0x38 (`evidence/phase3-igi-sweep-bu-ch36.txt`).
- **Fixed-gain mode (resolves unknown 3 for the 8822B):** OFDM RX CCA off (`0x838[1] = 1`, the 11AC
  branch of phydm `phydm_stop_ic_trx`, used by phydm's own PSD routine) + CCK off (`0x808[28] = 0`) +
  pinned IGI. No packet detection → no AGC steps; the LA writer stays live; the [31:24] state bits stay 0.
  Contiguous snapshots: CCA on → frame shows the AGC spike then a gain step-down; CCA off → frame flat at
  +22 dB over noise, no clipping at IGI 0x20 (`evidence/phase3-snap-{cca,nocca}-frame.png`).
- Negative: `0x808[29] = 0` (OFDM block off) **freezes** the LA writer.
- With CCA on, word bits [31:24] are non-zero only during frames (0x40, 0x80, 0x83–0x86, 0xc5, 0xc7, 0xc8,
  0xd2) — BB receive-state flags; undecoded lead.
- **Embedded CPU:** custom code at IMEM 0x230 runs (`wsdr_probe marker`): ≈4.2 M simple loop iterations/s;
  REG 0x568 (CPU 0xB8640568) is a µs counter (200,256 vs 200,232 µs host wall). Only **LUI** of the
  MIPS16e2 extended-LI group is implemented — ORI/XORI behave as LI, ANDI 0xffff as LUI 0xffff — so 32-bit
  constants must be LUI + ADDIU. After our code starts, 0x80 reads 0x4078 (no vendor ready bit 15).

### C2H large-packet transport on our 8812BU (Phase 3, 2026-10-25)
- **Working:** host-driven C2H and the on-chip bench. RX SRAM and both TX-bank aliases (TX0 0x16000,
  TX1 0x6000) deliver 8/8 packets; on-chip 16 KiB latency is 38–46 µs (min/p50/p99/max =
  38/41/45/46, mean 41.4) — inside the 204.8 µs 40 Msps bank window. One 1024-request run completed
  1024/1024 at 387 MB/s; it is **not reproducible**.
- **Blocked:** sustained 16 KiB C2H wedges after a random 3–1563 requests. Ten of eleven 1600-request
  runs failed (720, 0, 166, 813, 394, 56, 369, 428, 405, 323 completed); two signatures: the 0x294
  BIT16 trigger stays set with no packet, or the trigger clears and the packet never arrives. Retry,
  abort, restage, gap and descriptor checks do not recover; only a fresh bring-up does.
  `r288` overflow (BIT7) appears only after retries; `r280=0x0a03`, `r10c=0xf5a0`, `r284=0`.
- **Size dependence:** 256 B and 1024 B were 2000/2000 (two runs each); 4 KiB and 8 KiB were flaky
  (one 2000 pass, one early fail each); 16 KiB is unusable.
- **Ruled out (all negative):** CPU-driven vs host-driven, single vs 16 outstanding URBs, unique
  payload per request, rotating 16 KiB addresses, TX source, MAC RX on/off, CR force, RXDMA modes
  0/2/12/14, USB LPM clear, agg-threshold low byte, FWFF off, thermal thread off, RW_RELEASE_EN=0.
  Forcing Rw release (0x284 BIT18) sets RXDMA_IDLE and blocks C2H entirely (0 completions).
- **Handoff / next experiments:** `notes/c2h-wedge-handoff.md` (USB2 replug test first, then a
  devourer-vs-rtw88 register diff, a second host controller/board, and a wedge recovery without
  re-open). Matrix: `evidence/phase3-c2h-wedge-matrix.txt`.
- **USB2 (2026-10-25, E1):** after a replug with the rtw88 guard on, the 8812BU enumerates at 480M and
  the same 16 KiB C2H is reliable: 1600/1600 ×3, a 20000/20000 soak, TX0/TX1 1600/1600 ×2, 4/8 KiB
  2000/2000, c2hbench 1024/1024 ×3 at 347–365 µs/packet = 44.7 MB/s (wire-limited). Open: on USB2 the
  engine is paced ~9× slower, so "USB3 link" vs "back-to-back rate" is not yet separated (the matrix
  has no `--gap-us` run). Evidence: `evidence/phase3-c2h-usb2-*.txt`.
- **USB3, rate separated (2026-10-25):** paced to the USB2 cadence (`--gap-us 1000`) 16 KiB C2H still
  wedges on USB3 (102/150/15), so the failure belongs to the USB3 path, not to back-to-back requests.
  RX DMA burst size 512/64 B (0x290 = 0x1e/0x2e) is also negative. Smaller packets only lower the
  per-packet hazard (1 KiB: 5751/20000; 2 KiB: 243/1600). The streamer on USB3 ships a bank in 181 µs
  (enough for 20 MS/s) but wedges after 5–26 banks. No xHCI errors are logged. Remaining leads:
  rtw88-initialized chip without devourer init (E3), another host controller (E2), another board (E6).
- **USB3, driver ruled out:** with rtw88 owning the chip (its init, its kernel URBs; requests via debugfs,
  usbmon counting) 16 KiB C2H wedges at 287 and 43 requests, and rtw88's normal RX dies with it until
  the MAC is re-initialized. Applying rtw88's RX aggregation registers (0x10c = 0xf5a5, 0x280 = 0x100)
  to our path does not help either. The fault is in the chip's RX DMA → USB3 bulk-IN path when it
  carries C2H packets, on this board / this AMD xHCI (1022:15b9). Next separators: another xHCI
  controller, another 8822BU board, a USB3 hub in between. `evidence/usb3-regdiff/`.
- **USB3 resolved — it is the host controller/port.** On this host's other xHCI (0000:67:00.3, AMD
  1022:15c0) the same adapter, code and init run 16 KiB C2H 1600/1600 ×3, a 50k soak, c2hbench at
  391 MB/s, and the streamer at **20 MS/s for 60 s** and **40 MS/s for 60 s** (×2) with zero faults.
  The failing controller is 0000:65:00.3 (AMD 1022:15b9). At 40 MS/s the host needs a deep URB queue
  (256 × 16 KiB ≈ 13 ms); with 64 one bank once took 560 µs (> 202.8 µs budget) after 39 s.
  `evidence/phase3-c2h-usb3-xhci2.txt`, `evidence/phase3-stream-usb3-20m*`.
- **Channel width vs the LA tap:** the LA writer runs at 80 MHz >> rate_sel at 20/40/80 MHz width, and
  rate_sel 0 duplicates ~48 % of samples at every width (true ceiling 40 MS/s). Width switching works
  (0x8ac = …0/…5/…6), but the sampled noise floor stays ±10 MHz (−3 dB ≈ 18.4 MHz) at every width for
  dbg 0x880 and 0x0, so the tap is after a ~20 MHz filter. `evidence/phase3-bw-*.txt`.
- **Correction — the ~20 MHz limit is the RX DFIR, not the tap.** Devourer writes the BW20 DFIR set at
  every width. With the vendor values (0x948[29:28] / 0x94c[29:28] / 0xc20[31]=0xe20[31] = BW40 1/0/0,
  BW80 2/1/0; `LaRingCfg::dfir`): BW40 at 40 MS/s gives a ±20 MHz floor (streamed 10 s over USB3, 0
  faults); BW80 at rate_sel 0 is a genuine 80 MS/s tap (adjacent duplicates 0.0), floor ±37 MHz
  (snapshot only: 640 MB/s exceeds the ~391 MB/s C2H ceiling). 0xc20[31] = 1 forces the narrow,
  doubled path whatever 0x948/0x94c hold. dma_type 11 is the raw ADC (int8, both paths, 160 MS/s per
  path, pre-DFIR). `--channel` is the primary channel (centre ch+2 at BW40, ch+6 at BW80).
  `notes/wide-tap.md`, `evidence/phase3-widetap-*`.
- **Since OpenIPC/devourer#497 (2026-10-26) devourer writes the DFIR set for the channel width** (the vendor
  values above), not the BW20 one at every width. The 8812BU's 20 MS/s runs on a 40 MHz channel (the OFDM
  CCA/AGC freezes the LA at 20 MHz, `RxSettings::wide`, #21 of 2026-11-11) and left the DFIR to devourer,
  meaning BW20; but our devourer pin had #497 since 2026-10-27, so it was BW40 from the start, and ±10..20 MHz
  folded into the band. The Receiver now writes the DFIR itself at every width (`Receiver::dfir_for`,
  2026-12-09). Found and measured on air by fpvDROID (Auburn/fpvDROID#60, Pixel 8 Pro, chip AGC off): a VTX
  12.4 MHz off the centre came through 1-3 dB down, 17 dB down with the BW20 set; the noise where a signal
  sits fell by ~1.5 dB, to what 40 MS/s shows.
- **Measured here (2026-12-09, cabled bench, 8812BU RX on USB 2 gapped 20 MS/s, 8812BU TX 50 dB away;
  `evidence/rate20-dfir/`):** a CW tone 15 MHz off the centre folds in 27.5 dB lower with BW20 than with BW40
  (25.6 dB on the other side); with no signal the floor at -6..-3 MHz is ~1 dB lower and the image of
  whatever sits at ±10..20 MHz is gone. **But the BW20 set brings back the frozen-sample runs at 40 MHz width
  with the chip AGC on** (CCA on): a cabled OFDM signal (`wsdr_txprobe cont`) froze the LA in 121-sample runs
  3.7 times per 8192-sample bank (~9000/s), against 0 with BW40 and 0.3 per bank at 20 MHz width; a CW tone
  barely triggers it (2 runs). #21's "none at 40 MHz width" came from the BW40 DFIR, not the width. The bit
  that does it is 0xc20/0xe20[31]: BW20's 0x948/0x94c taps with it clear neither filter nor freeze; BW40's
  taps with it set filter (image as BW20) and freeze (10.6 per bank). So the filter and the freeze can't be
  had apart: `dfir_for` writes BW20 only at fixed gain (the Receiver's default); with the chip AGC the 40 MHz
  channel keeps the BW40 set and ±10..20 MHz folds, as before. Verified: 0 frozen runs with AGC, image as BW20
  at fixed gain.

### Continuous streaming over USB2 (Phase 3, 2026-10-25)
- **Working:** `wsdr_probe stream` + `src/fw/stream8822b.S` stream the LA ring continuously. 60 s at
  **2.5 MS/s** (rate_sel 5, 20 MB/s) and 60 s at **5 MS/s** (rate_sel 4, 40 MB/s): 18311 / 36621 banks,
  zero strays, zero stale banks, every bank's framing and trailer sequence checked; on-chip shipping
  start is 0–0.8 µs after the bank is due; a bank ships in 1454–1475 µs (4 × 16376 B + 168 B trailer,
  USB2 wire time) against a 3256.8 / 1618.4 µs budget (45 % / 91 %). `evidence/phase3-stream-*`.
- **Offline continuity** (`tools/stream_check.py`, 60 s 2.5 MS/s capture, sha256 in evidence): 455 beacons
  of the ch36 AP, all intervals exact multiples of 102.4 ms (median residual 0 samples, max 320 µs
  CSMA jitter), 0 bank slips; no duplicate banks; sample steps at bank/chunk boundaries equal those at
  control offsets (paired log-ratio −0.07 ± 0.004 everywhere). The ~1.7 % "identical to one ring
  earlier" rate is lag-independent: it is the narrow noise-floor value distribution, not stale data.
- **Rate selectors:** 0x95c[7:5] = 4, 5, 6 all give live, non-duplicated data at BW20. `latime` (CPU
  arms, waits D µs on REG 0x568, triggers) measures rate 5 as exactly 2.5 MS/s; the writer starts at
  TXFF 0x20000 within ~1 µs of the arm write; after 5 s (12.5 M samples) the predicted ring position is
  exact (no ADC/REG 0x568 drift). So an open-loop bank schedule from the µs counter is exact.
- **Hazard (measured):** CPU 32-bit stores into the ring bank the ADC is *currently filling* are
  corrupted even far from the write pointer: a descriptor's bytes 8..15 came back as a copy of bytes
  0..7 (consistent with a 64-bit read-modify-write conflict). Shipping 1 ms early reproduces it every
  time (framing fault, run stops). CPU writes into a bank are therefore only safe while the ADC is in
  the other bank; the schedule keeps descriptor and sentinel writes inside that window (at 5 MS/s with
  ~160 µs to spare).
- **Integrity controls:** a frozen LA writer (`--ofdm 0`) is flagged stale on 303/305 banks (descriptor
  + last-sample sentinel survive a revolution); the synthetic mode (host-filled banks, LA stopped)
  matches the fill pattern byte for byte. 10 Msps (80 MB/s) cannot fit USB2.
- **rtl_tcp front end (`wsdr_tcp`):** the protocol's 32-bit frequency word cannot express 5 GHz; gr-osmosdr
  sends 5180 MHz as 885 032 704 (mod 2^32), and gqrx clamps tuning to the advertised R820T range. Both
  are handled (unwrap of 0.78–1.97 GHz; `--freq-offset` + client LNB LO). gr-osmosdr centres u8 at 127.4,
  which leaves a small DC line at this radio's low noise floor (gqrx "DC remove" clears it). Retune or
  gain change costs ~150 ms of samples (stream restart + devourer retune).

### Continuous streaming on the 8822C (Phase 5, 2026-10-25)
- **Working:** `wsdr_cu stream` + `src/fw/stream8822c.S` (`Stream8822c`, `src/stream_cu.*`) on the
  8812CU over USB 2. 60 s at **5 MS/s** (36,621 banks) and 60 s at **2.5 MS/s** (18,311 banks), zero
  strays, zero stale banks, framing and trailer sequence checked on every bank; shipping starts
  ≤ 0.8 µs after the bank is due and takes 1481–1484 µs per bank (USB 2 wire time) against
  1618.4 / 3256.8 µs. A synthetic run (host-filled banks) matched the pattern exactly.
  `evidence/phase5-cu-stream.txt`, `-60s.jsonl`.
- **Layout:** the 8822C's C2H window splits each bank at 0x6000 (map in `notes/cu-custom-code.md`),
  so a bank ships as five packets that never cross the split: [128, 12352), [12352, 0x6000),
  [0x6018, 0x9568), [0x9568, 0xCAB8), [0xCAB8, 0x10000), plus a trailer carrying the 128 B prefix
  and the 24 B at 0x6000 (both overwritten by descriptors).
- **LA ring, Jaguar3 dialect (`La8822c`):** 0x1CE4 ([5:0] dma, [10:8] rate, [17:13] trig sel 3),
  0x1CF4[23], 0x1EB4[23], 0x1C3C[19:8] = dbg port 0x880, 0x7CC[30] = 0, arm 0x7C0 = 0xCB. Live with
  the vendor CPU running or halted (0 % identical words between reads). **Rate:** CPU-timed
  (`latime8822c.S`) fs = 80 MHz >> rate for rate 1–5 (ratio 1.0003–1.0012, i.e. a few samples of arm
  latency); the ring starts at TXFF 0x20000 at the arm write, as on the 8822B.
- **Offline** (`tools/stream_check.py`, now 8822C-layout aware): 567 / 552 beacons of the ch36 AP on
  the 102.4 ms grid (median residual 0 samples), 0 bank slips, 0 duplicate banks; steps at bank,
  chunk and prefix boundaries equal the overall mean. sha256 in `evidence/phase5-cu-stream-60s.sha256`.
- **Two paths for free:** `--path ab` writes both. B leads A by **2.0 samples = 401 ns** at 5 MS/s
  (Phase 1: ≈370 ns); single-tap coherence 0.58 in frame bursts vs 0.02 in noise
  (`tools/cu_twopath.py`, `evidence/phase5-cu-stream-5m-ab-twopath.json`).
- **Host queue depth matters:** with 32 queued transfers and two output files one bank ended 26 ms
  late (a host write stall back-pressures the chip's C2H engine); 256 (the new default, ~100 ms at
  5 MS/s) ran clean.
- **Fixed gain (8822C):** Jaguar3 phydm_stop_ic_trx / phydm_dis_cck_trx: OFDM RX CCA off
  `0x1D58[11:3] = 0x1FF`, CCK RxIQ weighting `0x1A14[9:8] = 3`, IGI pinned in `0x1D70[6:0]/[14:8]`
  (`--no-cca --igi N`). IGI sweep at ch36 (`evidence/phase5-cu-igi-sweep-ch36.txt`): ≈1.0 dB per step
  on the noise floor over 0x20–0x3C (floor 98.6 → 3.9 LSB RMS); maximum gain for IGI ≤ 0x1C; above
  0x3C the thermal floor sinks under the ADC's ~3 LSB floor, while frame peaks keep falling ≈1.1 dB per
  step to 0x50. CCA on vs off at the same IGI: CCA on, the AGC compresses frame peaks 6–8 dB (p99.9
  1126 vs 2855 at 0x24), so CCA off holds the gain.
- **SoapySDR on the 8812CU** (`driver=wsdr,pid=0xc812`): 2.5 / 5 MS/s, gain 0–52 dB (1 dB), two
  coherent RX channels (0 = path A, 1 = path B). 20 s two-channel at 5 MS/s with no overflows, a live
  retune and gain change, and a re-open; offline 190 beacons on the grid, 0 slips
  (`evidence/phase5-cu-soapy.txt`).

### Gapped wide spans on the 8822C over USB 2 (2026-10-25)
- **Working:** `stream8822c.S` gapped mode (DMEM +0x20 = 1): arm the LA (0x7C0 = 0xCB), wait one bank
  time + guard, stop it (0x7C0 = 0), ship bank 0 (five packets + trailer, ~1480 µs), repeat. Every
  re-arm restarts the writer at bank 0: **zero stale banks** in every run (the descriptors and the
  sentinel are always overwritten). `wsdr_cu stream --gapped [--bw 40]`.
- Measured (8812CU, USB 2, ch36, 3-5 s each): 5 MS/s 310 banks/s (51 % of the time sampled); 20 MS/s
  508 banks/s (21 %); 40 MS/s 555 banks/s (11 %). Signal level matches continuous mode (RMS 203 vs 207).
- **The 8822C's RX filter follows the channel width** (unlike the 8822B, where devourer wrote the BW20
  DFIR at every width until OpenIPC/devourer#497): 40 MS/s at BW20 is flat to ±9 MHz and −40 dB beyond
  ±12 MHz; at BW40 (centre ch38) the floor is flat from −17 to +17 MHz, rolling off at ±19 MHz, with no
  adjacent-duplicate samples.
  A real carrier at +7.7 MHz (5197.7 MHz, the one the 8812BU also shows) stands 31-32 dB above the floor
  on both paths. 20 MS/s at BW20: flat to ±8 MHz, −6 dB at ±9 MHz.
- **8812BU on USB 2, same mode** (`stream8822b.S`, DMEM +0x24; `wsdr_probe stream --gapped`): zero stale
  banks; 20 MS/s 516 banks/s (21 %), 40 MS/s (BW40 + vendor DFIR) 579 banks/s (12 %), 80 MS/s (BW80 +
  vendor DFIR) ~610 banks/s (6 %, `evidence/gapped-80msps.txt` §5); no centre notch on
  the 8822B (a DC spike instead, removed by the consumer's DC block); continuous 5 MS/s unchanged.
- Use: spectrum/waterfall over wide spans (FFT within one 8192-sample bank); not for continuous IQ.
- **The 8822B can notch its centre too** (2026-10-25, seen in wsdr-studio, not yet measured): 8812BU at
  USB 3, 40 MS/s continuous, 2.4 GHz (centre 2422 MHz): a deep, ~1 MHz wide dip at the centre. At 5 GHz
  (centre 5190) none was seen. Open: band/AGC dependence; if confirmed, offset tuning applies to the BU too.
  **Measured 2026-11-30** (8812BU T4U, USB 3, IGI 0x30, CCA off, dma 4, path A; median PSD of 4096-pt
  FFTs over 3-5 s, so Wi-Fi bursts drop out; dB relative to 2-4 MHz off centre, the 5 MS/s row to 1.5-2.2):

  | band, rate, width (DFIR) | <0.25 MHz | 0.25-0.5 | 0.5-1 | 1-2 |
  |---|---|---|---|---|
  | 2.4 GHz, 20 MS/s, 20 MHz (BW20); centre 6 and 11, identical | -20.4 | -12.7 | -7.2 | -2.5 |
  | 2.4 GHz, 20 MS/s, 40 MHz (BW20); centres 8 / 11 | -6.1 / -7.5 | -5.3 / -6.3 | -3.7 / -4.2 | -1.5 / -1.6 |
  | 2.4 GHz, 40 MS/s, 40 MHz (BW40); centre 6 | -17.2 | -10.1 | -5.3 | -1.8 |
  | 2.4 GHz, 10 MS/s, 20 MHz; centre 11 | -8.0 | -7.1 | -5.2 | -2.2 |
  | 2.4 GHz, 5 MS/s, 20 MHz; centre 11 | -1.4 | -1.3 | -1.0 | -0.5 (1-1.5) |
  | 5 GHz, 20 MS/s, 20 and 40 MHz; centre 118 | within ±0.5 dB | | | |

  So the dip is a 2.4 GHz effect, ~1 MHz wide, at every rate from 10 MS/s up (5 MS/s: barely), deepest
  at 20 MHz width. The 40 MHz width at 20 MS/s (#21) makes it shallower (-20 -> -7 dB). Centre 6 at 40
  MHz width read only -1.4 dB, on a channel busy enough (rms 560 against ~50 at 5 GHz) that traffic
  fills the median. AGC dependence not measured (fixed gain only).
  `Receiver` offers it only with `RxSettings::allow_gapped` and marks `BankMeta::gapped`.

### 5 GHz between the UNII-2 groups, ch 65..99 (2026-10-27)
- **Both chips tune and receive there (verified, one unit each, 40 MHz width).** Centres 5330..5490
  MHz: zero stale banks, the same band shape as in-table spans, the dongle-internal 40 MHz comb on
  the same bin from two tunings, and real carriers (the 5346 and 5494.72 MHz pixel-clock harmonics)
  where the earlier survey put them. `evidence/gap-ch65-99.txt`, plots `evidence/gap-*.png`.
- **8822B: the result depended on the previous channel, until devourer `5458e5a`.**
  devourer's vendor-derived per-channel values (AGC table `0x958`, CFO fc `0x860`, VCO band RF `0xBE`)
  had no entry for 65..99 (and RF 0xBE none for centrals 50/114/130/163), so such a channel kept the
  previous channel's values. Measured on one 8812BU (bus 6), same unit before and after: 5350 and 5450
  MHz read 3.6 / 4.5 dB apart depending on whether they were reached from 5180 or from 5510/5745
  (floor and fixed carriers alike, so a gain offset); with the fix 0.4 / 0.7 dB, inside the in-table
  control's 0.8 dB. The AGC table was what mattered: a stale RF 0xBE alone (5255/5815) showed nothing
  resolvable (below ~1.5 dB), so the RF 0xBE values devourer now writes there are untested either
  way. A +3 dB fresh-bring-up floor step at ch 82..98 also went away, but those sweeps only resolve
  ~2 dB.
- **8822C: no gap in devourer's tables** (contiguous `rf18_for` / `select_agc_tables` / `sco_for`);
  the fresh-bring-up floor is smooth across the gap (61.8..63.0), and retune history does not matter
  (0.1..0.4 dB spread by previous channel at 5 MS/s and 20 MHz width, the same as the in-table
  control).
- Not tested: the 8822B at 20 MHz and either chip at 80 MHz width in the gap, absolute sensitivity,
  the 8821C half of the fix.

### 8822B dual-path tap, dma_type 4 (2026-10-27)
- **One LA word carries both RX paths (verified, one 8812BU, 40 MS/s at BW40).** dma 4: **path A
  I/Q = [11:0]/[23:12], path B I/Q = [35:24]/[47:36]**, 12-bit each, post-DFIR, genuine 40 MS/s.
  Each half carries one ADC's fingerprint: [23:0] matches dma 0 (DC −17.1+6.3j vs −17.0+6.5j, the same
  floor and filter edge), [47:24] matches dma 1, which is therefore path B alone.
- **Two distinct antennas, coherent.** Over 3 s streamed, L-LTFs found on each path on its own: ch 36
  A 199 / B 232, 168 on both within 2 µs; ch 40 A 68 / B 145, 62 on both; 0 at the centre control and
  0 in conj(x) on either path. A/B coherence on 341 frames median 0.72, against 0.41 on noise
  stretches of the same lengths. The A−B level varies per frame (+1.1..+8.9 dB, p10..p90), so it is not
  one path copied: each antenna catches frames the other misses (ch 40: B twice A).
- **Same USB cost as one path.** 10 s each at 40 MS/s: dma 0 and dma 4 both 318.85 MB/s, 0 stale,
  0.8 µs worst lateness of a 184.8 µs budget. Recording needs two things at 40 MS/s (measured
  2026-10-27): 256 posted URBs (~51 banks, ~10.5 ms; with 32, ~1.3 ms, 30-s runs failed at 8.0 and
  13.9 s, by a missed deadline or a 168-byte packet in the bank stream), and no file writes on the USB thread (a
  write can sleep in dirty-page throttling: path A to disk missed the deadline in 4 of 4 3-s runs).
  `wsdr_probe stream` now copies each bank into a ring and writes from its own thread: both paths,
  3 × 30 s and 1 × 60 s, 0 faults.
- **All rates.** 80 MS/s (BW80): snapshots show L-LTFs on both paths at all four 20 MHz centres,
  none at the controls, filter edge ±37 MHz on both. 80 MS/s cannot stream (640 MB/s), but it runs
  **gapped**: 3 s, 9701 banks, 0 stale, 212 MB/s; each 102.4 µs bank is whole and ships in ~182 µs,
  so ~33 % of the time is captured. 20 MS/s at BW20: 3 s streamed, L-LTFs A 177 / B 127, 123 on both.
  Streaming at 20/10/5/2.5 MS/s and gapped at 40 MS/s: clean, 0 stale.
- **Path B leads path A by ~146 ns** (5.9 samples at 40 MS/s), from L-LTF channel estimates on frames
  found on both paths: −148 ns (ch 36 half, 82 frames) and −144 ns (ch 40 half, 24 frames), IQR about
  ±1 ns across transmitters. Delay B by that before combining (the 8822C needs ~370–400 ns).
- **Coherent where the filter sets the band.** Frame coherence median (p10) against noise stretches of
  the same lengths, median (p90), 6.4 µs segments: 40 MS/s at BW40 0.72 (0.33) vs 0.41 (0.45) and, in a
  second run, 0.64 (0.48) vs 0.44 (0.67); 20 MS/s at BW20 0.92 (0.83) vs 0.36 (0.44); gapped 40 MS/s
  0.64 (0.56) vs 0.38 (0.57); gapped 80 MS/s 0.77 (0.45) vs 0.41 (0.58) (each gapped bank is
  contiguous). The medians separate everywhere; at 40 and 80 MS/s the two distributions overlap.
  Below the filter's band the tap only selects words (no anti-alias filter): at 5 MS/s A and B are
  weakly coherent (0.18 vs 0.13 in noise), two valid receivers, not a coherent pair; 10 and 2.5 MS/s
  (and gapped at those rates) are the same mechanism, not measured.
- Counterparts: one unit; dma 5 matched dma 4 at 40 MS/s (layout, filters, skew); which
  connector is path A is unknown (soldered antennas). `evidence/dual-path-tap-dma4.txt`,
  `tools/bu_twopath.py`, `tools/bu_ab_delay.py`.

### The RX-DMA stall and its recovery (8822B, USB 3, 2026-11-30)
- **What it is:** mid-stream the chip stops shipping C2H packets part-way through a bank. usbmon (bus
  6, 63 s at 5 MS/s, ending in a stall): 191 731 bulk-IN completions, all status 0; after the last one
  31 transfers stay posted and nothing completes for the 200 ms timeout; no error status, no xHCI
  message, and the very next EP0 control transfers complete in ~0.1 ms. So the link and the host are
  fine: the chip's bulk-IN source went quiet. At the stall 0x294 held an odd request (01012008,
  0101e028, 02012008, 00016068) and twice 0x288 had BIT_C2H_PKT_OVF.
- **Rate:** per time, not per transfer: ~1 per 25-90 s at 5, 20 or 40 MS/s on USB 3 (xHCI 67:00.3);
  none seen on USB 2 (2.5/5 MS/s, ~150 s).
- **It depends on the port.** Same unit and cable, moved from bus 6 (xHCI 67:00.3, 1022:15c0) to bus 8
  (67:00.4, 1022:15c1), both a single SuperSpeed port at 5 Gb/s with the same LPM setting: `stallfix`
  at 40 MS/s found 9 stalls in 240 s on bus 6 and 0 in 240 s on bus 8; the Receiver at 40 MS/s, 5 min,
  0 restarts and 39.99 MS/s on bus 8 both with the fix and without it.
- **The host sees nothing.** xHCI trace on bus 6 over those 9 stalls (port status, link state writes,
  every transfer event that is not Success or Short Packet): no port or link-state change and no
  error completion before any stall; the only non-success events are the "Stopped" completions of the
  host's own cancel after the 200 ms timeout. A U0 link retry or a PHY error recovered inside the link
  is not reported to the host, so a link-quality trigger is not ruled out; a port-dependent rate with
  a clean host side points that way.
- **Recovery:** a CPU reload + LA configure never brings it back. Cycling RXDMA_EN (REG_CR 0x0100 bit 3)
  with the CPU halted does (`wsdr_probe stallfix --fix`, 75a952d): 6 of 6 (all register resets together 2/2, CR bits
  1+3 2/2, bit 3 alone 2/2); bit 1 (HCI_RXDMA_EN) alone 0/1, clearing 0x294 alone 0/1.
- **In the streamer:** a start retry (no first packet) cycles RXDMA_EN. Not every start: cycled on
  every start, 23-30 of 200 sweep starts needed a retry, against 0 of 200 without (and the next
  process's run after it 29 and 125 of 200).
- **Measured (Receiver, 40 MS/s, 5 min each):** before, 11 stalls, 22 restarts, 11 re-opens (~2.3 s
  each), 36.53 MS/s average; after, 13 stalls, 13 restarts, 0 re-opens, 39.39 MS/s. The Receiver's
  re-open at the 2nd/4th fault stays as the fallback. Open: what wedges the RX DMA in the first place
  (on bus 6 only, so far); a stalling port is worth a try on another cable or with a USB 3 hub, whose
  port error counters (GET_PORT_ERR_COUNT) a root port does not have.
- **A lead on the cause, from fpvDROID (phones, 20 MS/s, no transmitter on; their `patches/c2h-wedge.md` at
  de1eaa1, not measured here).** The stall's rate follows the host's handling of its reads:
  - When the host resubmits them: 100-136 a minute with resubmits spread as a stream thread naturally spreads
    them; 284 when each packet was collected at once (the bank's last read resubmitted a whole idle gap before
    the next bank); 1301 with the last two held back until the next bank started.
  - When the host stops collecting them: with no recovery pulse, about 15 times the usual rate during a pause.
  - The idle gap between packets: with the chip spacing a bank's five packets 60 us apart, 16 a minute; 88 us
    apart (no gap over ~55 us), 2. Not adopted there: it halves a bank's spare time for no gain once the
    freed packets are put back together.
  Hypothesis: the stall is set off by when the host's requests reach the chip relative to its packets (the
  worst case had them arrive as a bank starts), more than by the link. A test here: count stalls on bus 6
  against a host pause (`wsdr_rxtest --sink-stall`) and against the posted depth.
- **The RX DMA pulse on the stalling port (PR #34, run 2026-12-11/12 on bus 6, 40 MS/s, receive only).** After a
  cold plug the adapter comes up at USB 2 (bus 5); `build/wsdr_usbmode --bus 5 --port 1 --to 3` puts it on bus 6.
  - **The Receiver** (pulse on from its first stall): 39.91-39.96 MS/s and 1 restart (that first stall) in each of
    6 runs of 4-5 min, against 13 restarts and 39.39 MS/s per 5 min with restarts alone (above).
  - **Intact:** synthetic banks, 240 s (1 171 875 banks): 4 pulses, 4 packets put back together, 0 pattern errors,
    0 stale.
  - **What a pulse costs (2026-12-12, 114 pulses in 7 x 300 s, instrumented):** 1.85 banks a stall (0.38 ms),
    against ~250 ms for a restart. The bank after it always goes: the pulsed bank ships in 239-283 us and the chip
    skips the next one. The pulsed bank itself survives 25 times in 114. A stall in packet 0 or 1 is put back
    together (53 of 53), but the bank is still late. One in packet 2 or 3 almost never is (4 of 61): a packet comes
    out cut (strays of ~4.1k, 8.2k or 12.3k bytes), then "the trailer after 3 of 4 data parts". Re-joining those
    would not save the bank, since it ends ~50-80 us after the ADC is back in it.
  - **Ordinary pulses are the chip's:** the host was reaping in step at every one (1-3 transfers a reap, nothing
    behind). Its longest gap outside a restart was 3.7 ms, against a 10.5 ms ring of 256 transfers.
  - **Pulse storms are the host pausing for longer than the ring.** A storm (2 of 6 runs) looked like 1953 pulses and
    1029 banks lost in about a minute, no restart. Its run's end line shows a bank reaching the sink 27 ms old
    (`stamp_age_max_us`; 13.6 ms in the smaller storm, 3.2-9.3 ms in the runs without one). Every 100 us of a
    starved packet's wait is one pulse, so it comes to ~2 pulses a lost bank: 1.90 in the storm, 1.97 with a
    30 ms pause every 0.5 s (`--sink-stall 30:500`). The pulse adds no loss to the pause: 190 banks/s lost before
    the pulse came on, 186 after. What held the thread is not known. No storm in 7 x 300 s on a quiet host.
  - **Open:** pulses cluster (24 of 107 intervals under 1 s against ~7 for random times, at most 4 in a row). The
    pulse may raise the chance of the next stall a little, or stalls come in bursts. The first bank after the
    restart was pulsed in 7 of 7 runs; whether every start with the pulse on does that (sweeps) is not known.
  - **Stalls with the pulse off**, 240 s runs, `stallfix`: 4-5 per run (2-13 the evening before), the same before
    and after PR #54's earlier packet 0 (5 runs each, alternated: 22 and 20).
- **A host poll as a packet arrives does not set it off (2026-12-14, bus 2, xHCI 65:00.3, which does not stall;
  `evidence/link-sleep/pollrace.patch`).** fpvDROID's lead above put the cause in when the host's requests reach
  the chip. Tried directly: one bank's worth of transfers posted, and posted again only at a chosen time after
  the bank's trailer, so that the host's one poll of the gap lands where it is put. Over the whole gap (0 to
  1440 us, ~12 posts per us) and around the packet's arrival (1380 to 1445 us, ~130 per us): 0 stalls in 70 s at
  5 MS/s. So on this controller a single poll at that moment is harmless, to ~25 ns. The same on the port that
  stalls (bus 6, 16 084 posts around the arrival, ~250 per us): none set a stall off. Open: a second poll of an
  endpoint that has already answered "not ready".
- **The stalling port has link errors, and stalls come with them (2026-12-14, `evidence/stall-port/`).** The xHC
  counts a port's link errors (PORTLI, read from its registers; a root port has this after all).
  - **The count:** ~5 a minute on bus 6, streaming or idle; 0 on bus 2 after every run of the day but one.
  - **At a stall:** with the link state sampled every ~0.6 us through 240 s at 40 MS/s (59 run ends), each of
    the 19 link errors was a Recovery of 2-5 us, and none came while a stream ran on undisturbed: 9 within
    -2..+8 ms of a stall's onset (~0.1 expected by chance), 6 at 60-210 ms into a stall, 4 in the second after
    one. With a slower watcher in three later runs, 7 of 20 did come while the stream ran on.
  - **Most stalls have no link error at them** (45 of 54 in that run). A link error is one that hit a header or a
    link command; a bad data payload is asked for again without one. INFERRED, not shown: the chip does not
    survive being asked for a data packet again, and the freed packet's shape is what that would leave (the K
    bytes delivered before the bad USB packet, then the whole packet from the pulse's restart; a packet cut at
    15360 is the last, short USB packet never resent). It would also fit "never on USB 2", whose retries are
    another path.
  - **More stalls on this port today than on 2026-12-12:** 58-68 in 240 s at 40 MS/s against 4-5, about half of
    them ~5.02 s apart. Where another stall falls between two, the pieces add up to 5.02 s, so it is something
    that comes round by itself, and the idle link's errors are spaced the same. It is not on the bus (usbmon
    shows only the stream's transfers), not the channel (36, 149, 100 alike), not disk syncs, Bluetooth commands
    or Wi-Fi scans, and the host does not stop taking packets then (no bank slow but the pulsed ones). Not
    found: what it is. At 5 MS/s, 1 to 6 stalls a minute: fewer as less of the time has a packet on the wire.
  - **No difference from the link-sleep change** (68 in 240 s with 0xFF08 clear): this xHC never asks for sleep.

### The band of the bring-up (8822B, 2026-11-30)
- **The receive level followed the band the adapter was opened in, not the band it was tuned to.**
  devourer's pure tune (`SetMonitorChannel` -> `set_channel_bw`, what `Session::tune` and every
  Receiver retune use) left two per-band writes to the bring-up: the coex antenna switch
  (`0xcbc[9:8]`, 1 = 5G, 2 = 2.4G) and RF18's 5G band bits (16, 8, only kept from the read).
  OpenIPC/devourer#612 re-applies both on a band change.
- **Measured** (T4U, USB 3, fixed 30 dB, CCA off, 20 MS/s, daemon recordings; median over bins of the
  10th-percentile PSD, DC excluded, dB of 12-bit units), open on 2472 / 5580, measured on 2472 / 5580:
  before, 69.4 / 62.8 and 62.9 / 45.1, the same in a second round to 0.1 dB; with the devourer fix,
  69.3-69.7 / 45.1-45.2 and 69.6-69.7 / 45.1-45.2 (two rounds). At 10 dB, an AP on ch 1, opened on
  5 GHz vs 2.4 GHz: bursts -10.7 dB and floor -12.7 dB, so the path, not added noise.
- **The switch alone** (`wsdr_probe bandswitch`, path A bank power): opened on 13, set to 116, 39.0;
  0xcbc[9:8] = 1, 25.8 (an open on 116: 26.2); back to 2, 39.0. Opened on 116, set to 13: 39.5, 46.1,
  39.4 (an open on 13: 46.0). Bank power includes the DC offset, which hid the RF18 half: with the
  switch fixed, the PSD floor still sat ~5 dB under a native 5G open until RF18 carried its band bits
  (`wsdr_probe bbdump`: 0x10c74 / 0x30c74 on paths A / B against 0x30d74).
- Left: the IQK is the bring-up band's (BB 0x1b20-0x1bf8, 0xc90/0xe90, RF 0x58 differ from a native
  open). It showed nothing in these floors but does in the demodulator (devourer
  `tests/band_change_rxcheck.cpp`): on ch 36 after a ch-1 bring-up a strong AP's beacon EVM reads
  -54.9..-56.0 (raw phy-status byte) against -58.2..-58.6 native, SNR A median 52 against 60;
  same-band retunes cost nothing. Re-running IQK on the band change recovers it (~44 ms) but left
  RX deaf in 4 of 7 changes into 2.4 GHz, so devourer does not. For work that needs the best EVM,
  open in the band it runs in. LCK: the CFO matched a native open's in every case.
  Seen first in wsdr-studio as a ~10 MHz hump around the centre and a floor 12 dB high on 5 GHz after
  a session started on 2.4 GHz.

### Gain changes while streaming (8822B, 2026-11-20)
One unit (T4U v3, 2357:0115), USB 3, CCA off, ch 130 / 40 MHz. Levels are the noise floor (VTX off).
- **Register writes misbehave while the streamer runs.** A write completes without error, but about
  4 times in 5 the chip executes it with the data of the last control-IN transfer instead of the data
  sent: `m32(0xC50)` (read, then write) put the old IGI back in every one of 14 changes; a `w8` after a
  read of 0x838 (0x87746343) left 0x43 in 0xC50; two blind `w8`s landed in 2 of 5 changes. Reads were
  right every time. Before `cpu.start()` writes are reliable.
- **What works:** read a byte that already holds the wanted value, write, read back. `Stream8822b`
  keeps a table (byte i = i) at RX SRAM 0x18701800 with the debug window on that page, so register
  `0x8800 + v` reads `v`. Per IGI register (0xC50, 0xE50): table read, `w8`, `r8`. 1006 of 1006 changes
  at 50 a second took the minimum number of transfers, no fault, no stale bank.
- **One transfer per bank.** Host register traffic slows the CPU's shipping: `end_max_us` 182.8 with
  none, 184.0 with one transfer per bank (20 s, 250 transfers a second), against the 184.8 budget at
  40 MS/s. A write + read-back loop run inside one bank (about 5 transfers per bank) ended a bank
  186.2 us after due, once in 27 changes. Without the table, write + read back until it holds, one
  transfer per bank: no fault in 1002 changes, but a median 19 and up to 171 transfers per change.
- **Timing:** the level steps within one bank, about 3 banks after the change starts.
- **`Receiver::set`** with only `gain_db` changed no longer restarts an 8812BU's continuous fixed-gain
  stream (`StreamCfg::live_igi`). `wsdr_rxtest --gain 40 --gain-hop 30:100`: 191 changes in 20 s at
  40 MS/s, 0 restarts, quietest bank 16.1 / 6.2 LSB rms in every stretch; the same at 20 and 2.5 MS/s
  (58 and 34 changes). If the read-back fails 16 times the run ends with a fault and the restart sets
  the gain the old way (checked by pointing the table read at the wrong page: 4 restarts in 12 changes,
  stream up again each time).
- With an HDZero VTX at 3 m (5658 MHz): 8 s with a 6 dB step every second (IGI 0x43 <-> 0x3D); the
  kepyur-hd decoder found 479 frames, never lost lock, constellation error -20.4 to -20.7 dB in 100 ms
  windows across a step, as without one.
- Open: the 8822C (its stream still restarts), gapped mode (restarts), steps over 6 dB under a signal.
- `wsdr_probe stream --igi-hop N --hop-ms MS --hop-mode 0..7` is the experiment (7 = the method above).

### Sweep steps in milliseconds (8822B, USB 3, 2026-12-05, `evidence/fast-retune/`)
One 8812BU on bus 8 (xHCI 67:00.4), fixed gain 30 dB, CCA off, 150 ms dwell, 40 MHz width (what the
Receiver picks at 20 and 40 MS/s), 5 GHz steps 36 -> 52 -> 100 -> 149. Tool `wsdr_hop` (one sweep step
per mode, timestamps inside `Stream8822b::run` via `StreamCfg::marks`), checker `tools/hop_check.py`.
Dead time = delivery of a step's first bank - delivery of the previous step's last bank - one bank period.
In use since #35: `Receiver::sweep` retunes a same-width step with FastRetune (`Session::hop`) and
restarts with a 2 ms drain, the "FastRetune + 2 ms drain, no gap" row below. The live hop is not built.
- **Where today's step goes** (`Receiver::sweep`: stop, `Session::tune`, restart, 30 ms gap; 40 MS/s,
  199 steps, median ms): URB cancel (256) 10.0, register restore 1.1, gap 30.4, tune 5.7, CPU program
  load 2.1, LA + SRAM setup 2.2, URB post + the 30 ms drain 33.7, arm 0.25, first bank (one period + ship)
  0.4. **86.0 ms dead (p95 87.7)**; at 20 MS/s 91.8 (cancel 16.2). The tune is 7 % of it.
- **devourer's firmware hop (H2C 0x1D) cannot apply:** `Cpu8822b::load` halts the CPU and overwrites
  IMEM with our streamer, so nothing on the chip answers it.
- **FastRetune between runs** (same band, same width): tune 0.31 ms instead of 5.7; dead 80.8 ms
  (p95 82.2), 0 faults in 1000 steps at 40 MS/s, 86.6 at 20 MS/s (200 steps). Floor under the same air
  (alternate passes, `mixed`): within 0.12 dB of the full tune on all four channels at both rates.
- **The restart is the cost, not the tune.** A 2 ms drain instead of 30 and no gap: **21.2 ms (p95 22.7),
  0 faults in 1000 steps** at 40 MS/s (27.1 at 20 MS/s); no stray or stale bank. With 64 transfers instead
  of 256 as well: 11.5 ms, but 7 faults in 1000 steps at 40 MS/s (5 mid-dwell deadline misses of
  200-700 us, 2 lost packets): 3.3 ms of posted URBs is too little there; 0 of 200 at 20 MS/s. (The gap
  was against RX-DMA stalls on bus 6; this port has none, see "The RX-DMA stall".)
- **The stream can stay up across a hop.** FastRetune's 8822B same-band writes are all 32-bit: 0x958
  (AGC table index), 0x860 (CFO fc), 0x838 (CCA nibble, DFS at 20 MHz only), RF 0xBE path A (VCO band)
  and RF 0x18 paths A and B through LSSI (0xC90 / 0xE90); RF 0xDF[18] at ch 144 only, the notch reset only
  if armed, the CCK pair on 2.4 GHz. The full tune's own differences between channels are the same set
  (`regs-per-channel-40mhz.json`; RF 0x61, 0x8a, 0xb2, 0xc6-0xd0, 0xf2 also differ but devourer never
  writes them). `StreamCfg::tab_words` puts each channel's words (snapshotted from a full tune of it before
  the stream starts) after the live-gain table, register 0x8900 + 4k: read the word, write it, read it back
  (RF through the 0x2800 / 0x2c00 shadow). One transfer per bank at 40 MS/s, three at 20.
  **1754 hops at 40 MS/s and 1260 at 20: no write needed a second try**, worst bank 181.8 us after due
  (budget 184.8), 0 stale banks. One control read STALLed (`LIBUSB_ERROR_PIPE`, hop 414 of a 1000-hop
  run, which ended there): a stall now restarts that write from its table read; none in the 1340 hops
  run since.
- **The gain must be re-latched.** Without more, the floor after a hop that changes the AGC table (0x958)
  was off by up to 3.8 dB (36/52 -3.7, 100 +3.8) and stayed off. A plain rewrite of the IGI does
  nothing; the full path's IGI toggle (igi - 2, then igi, both paths) fixes it: within 0.21 dB of
  interleaved full tunes at 40 MS/s, 0.10 at 20 MS/s. This is the live replica's own need, not
  devourer's: FastRetune itself, checked without a streamer, leaves the gain within capture noise from
  2 ms after the hop (`evidence/fastretune-igi/`, from #35), so no devourer issue was filed.
- **Live dead time** = the banks from the hop's first transfer to its last read-back: **5.2 ms median,
  5.5 max at 40 MS/s** (12-27 banks: 4-6 writes plus the toggle), **3.5 / 3.7 ms at 20 MS/s**.
  **Settle:** at 20 MS/s the two large downward hops (5515 -> 5285 and 5755 -> 5205 MHz) show neither
  channel for 7 and 10 banks after the last read-back (2.9 / 4.1 ms), then the new one at once; upward
  hops land at bank 0. At 40 MS/s every hop, 5735 -> 5190 included, lands at bank 0 (its RF18 write sits
  further from the hop's end). So the worst live step is ~7.8 ms at 20 MS/s.
- **Landing** (centres 38/53/103/147 and 41/103/57/151, whose offsets to the adapter's 40 MHz comb differ):
  the first three banks of every step show the new channel's lines in every mode; banks matching the old
  channel 0-2 of 59, as in the full-path reference itself (one-frame noise).
- **Cross band** (6 <-> 36, 40 MS/s): FastRetune falls back to `set_channel_bw` (with #612's band
  re-apply), so its tune is the full one: into 2.4 GHz 26 ms, into 5 GHz 5.8 ms; dead 106 / 86 ms, 37 / 17
  with the trimmed restart; floors as the full path (0.11 dB). The IQK left from the bring-up band is the
  same by construction. Live hops cannot cross bands (RFE pins, coex switch, band tables).
- Open: what the downward settle waits for (a VCO-calibration done bit would let a hop end exactly);
  a persistent reader (no URB cancel/post) and no CPU reload between steps (~6 ms more off the restart).

### Retune hysteresis for a dragged frequency (8822B, USB 3, 2026-12-18, `evidence/retune-hysteresis/`)
- **The cost today.** Each `Receiver::set()` whose frequency lands nearer another 5 MHz centre ends the run and
  starts one on that centre: a hole of 77-85 ms at each crossing for a client that drags the frequency (SDR++
  through the Soapy module; here a call every 16 ms). A drag swinging +-2 MHz over a raster boundary
  (5192.5 MHz) at 40 MS/s: 9 holes in 20 s, 96.6 % of the time covered; +-6 MHz around 5190: 20 holes, 92.4 %.
- **`RxSettings::max_shift_hz`** (opt-in, 0 = as before): while only the frequency moves and stays closer than
  that to the running centre, the run goes on with the larger shift (`BankMeta::shift_hz`); 300 ms after the last
  change the Receiver restarts once on the nearest centre. The Soapy module sets fs / 8 (5 MHz at 40 MS/s);
  wsdr-studio tunes on the 5 MHz grid and leaves it 0.
- **Measured** (2 runs each, `drag.cpp`): the +-2 MHz wiggle 9 holes -> **0**, 96.6 -> **100 %**; the +-6 MHz
  drag 20 -> 19 holes, 92.4 -> 92.9 %: a 5 MHz limit is one raster step, so a drag that keeps going still
  restarts once per 5 MHz. With the option at 0 the branch matched main (20 / 9 holes). A hold 3 MHz off the
  running centre (nearest: the next one) ended on the nearest centre with a -2 MHz shift, as main.
- **Against it.** The band edge on the shifted side is aliased, up to 5 MHz of the 40 instead of 2.5, for as
  long as the frequency keeps moving and 300 ms after. Not run: the 8822C path, rates below 40 MS/s (there fs / 8
  is 2.5 MHz or less and changes nothing), a real SDR++ session.

### Narrowband widths below 20 MS/s (8822B, 2026-12-05, `evidence/usb2-ideas/narrowband-*.txt`)
- `Session` used to map every width but 40 and 80 to 20 MHz, so the 5 / 10 MHz widths were never on.
  devourer's narrowband set divides the baseband and the LA clock: fs = 20 MHz >> rate_sel at 5 MHz, 40 MHz
  >> rate_sel at 10 MHz (`latime`, notes/usb2-bandwidth-ideas.md §2). The width then is the anti-alias
  filter: flat to +-2.4 / +-4.4 MHz, 17-20 dB down outside.
- `Receiver` (8812BU, `RxSettings::narrow`, on by default) tunes a 10 MHz channel at 10 MS/s and a 5 MHz
  one at 5 and 2.5 MS/s (LA rate_sel - 2 / - 1, `StreamCfg::clk_shift`). Measured against the 20 MHz
  channel at the same rates: floor 4.8 dB lower at 2.5 and 5 MS/s, 2.4 dB at 10; passband flat to
  +-0.4 dB; beside the ch-36 access points (centre 5165 MHz, 5 MS/s) their folded-in bursts 17-18 dB lower,
  on them the same. Sweeps, 2.4 GHz and retunes between widths: 0 restarts. Same USB cost.
- At 2.5 MS/s the 5 MHz band still folds twice; a clean 2.5 MHz needs 5 MS/s and a host decimator.
  The 8822C has no narrowband path in devourer and keeps 20 MHz.

### Lossless packing of raw recordings (8822B, 2026-12-03, measured: `evidence/pk48.txt`)
40 MS/s with both paths is 320 MB/s of LA words, 19 GB a minute: more than this host's 14 GB tmpfs.
- **What the words carry:** bits [63:48] were zero in every word of a 3 s recording; each of the four
  12-bit fields has 3.9-4.1 bits of order-0 entropy (passive, ch 36). It is mostly receiver noise:
  coding the sample-to-sample difference is worse (4.2-4.4 bits), and zstd -1 on the words reaches 2.5x.
- **pk48** (`--raw`, src/pk48.h): per bank, 32-sample blocks per field at their own bit width.
  2.82-2.83x smaller than the words, bit-exact after unpacking (cmp), the writer thread at 18 % of a
  core (8 % writing the words, 14 % unpacking to .cs16), no stale bank in 10 s and 20 s at full rate.
- The ratio depends on the channel: strong bursts need more bits, and this channel had signal
  above the noise only 1.6 % of the time. The worst case is 12 bits per field plus the widths
  (6.25 bytes a word against 8). Not measured: a busy 2.4 GHz channel, a weak CPU.
- Storing only the bursts would gain far more (here ~50x) but is lossy: the energy gate misses frames a
  correlator finds, continuous signals and narrow ones. Not built.
- **The 8812CU's words use all 64 bits** (passive, ch 36, 5 MS/s, 3 s each): [63:56] is 0x20 in every word
  (0x20/0x60/0xa0/0xe0 under AGC), [31:24] is 0 at fixed gain with CCA off and non-zero in 5.2 % of words
  under AGC (0x40, 0x80, 0x83-0x86: the receive-state flags seen on the 8822B). With the 8822B's layout
  every bank goes raw (1.00x). pk48 layout 1 packs the two flag bytes as fields XORed with each bank's most
  common value: **2.47x at fixed gain, 1.72x under AGC**, bit-exact; 2.44x / 1.66x on 5 s live recordings.
  The CU's noise floor is higher in these runs (rms 160-265 against 16-36 on the 8812BU), so its samples
  need more bits.

### One master per ring bank: on-chip packing cannot overlap the C2H DMA (8822B, 2026-12-05, measured: `evidence/usb2-ideas/halfpack-bank-conflict.txt`)
The aim: 5 MS/s continuous over a USB 2 host too slow for 40 MB/s (the Cardputer Zero's dwc2 ships a raw
bank in 1694–1733 µs of its 1618 µs). The plan (`notes/usb2-bandwidth-ideas.md` §1, "half-pack"): ship half
of each bank raw while the CPU packs the other half to 4 B/sample. Its timing was measured with the DMA
reading bank 0 and the CPU working in bank 1. The streamer needs both in the same bank, and there it fails.
One unit, desktop, USB 3 and USB 2 alike (`wsdr_probe shipbench`, 200 reps each):
- **CPU loads from the 64 KiB bank the C2H DMA is reading come back wrong**: 206 (USB 3) / 237 (USB 2) of
  3072 gathered words, the source 16 bytes past the packets' last byte. In the half-pack streamer each
  wrong word was the low half of the sample the DMA was shipping at that moment (packed sample i got bank
  sample ~13 i on USB 3, ~2 i on USB 2: the DMA's pace). The packets themselves are right. The same
  gather run before the packet: 0 wrong.
- **CPU stores into that bank corrupt the packet**: 400 of 400 packets bad, with the stores 16 B to
  32 KiB away from any byte the packet carries. In the streamer about 1 sample in 30 of the raw half
  arrived as a copy of the sample before it: the symptom of §4's hazard (CPU stores into the bank the ADC
  fills).
- Loads from the other bank, and stores into it or into RX SRAM, disturb neither (400 of 400, 0 wrong).
- So, with §4's hazard: **at any moment one master per ring bank.** The ADC holds one bank, and the C2H
  DMA and the CPU take turns in the other.
- **Half-pack cannot help** (inferred from measured costs). Taking turns, a sample costs the bank 257 ns
  to pack (171 ns into DMEM, which C2H cannot read) and ~191 ns to ship raw on the Cardputer (8 B at
  41.8 MB/s), ~179 ns on the desktop's USB 2 (1465 µs a bank). The best split on paper (gather half a
  bank into DMEM while the previous bank's packed half ships from RX SRAM, then ship the raw half while
  the CPU copies DMEM to RX SRAM) needs ~1550 of 1618 µs on the Cardputer, whose bank times have
  +200–300 µs tails. Not built.
- The half-pack streamer (`streamhp8822b.S`, `StreamCfg::halfpack`, `wsdr_probe stream --halfpack`)
  stays on the unpushed branch `halfpack-5msps-wip` as the end-to-end reproduction: host-filled banks
  checked byte for byte against a model of the bank SRAM, ~200 of the 4096 packed samples wrong in every
  bank. Its schedule shipped a bank in 1170 µs (p99 1188) on the desktop's USB 2 against 1465 µs
  (p99 1474) raw: the gain the hazard takes away.
- Side finding: the desktop's USB 2 shows the Cardputer's EP0 read glitch (`ep0-read-glitch.txt`,
  "gather word 2927"; read again, the word is right); its USB 3 did not.
- Not measured: CPU loads from the bank the ADC is filling, and C2H reads of it.

### Measuring the link at open (USB 2, 2026-12-06, `evidence/link-probe/`)
- A bank is 64 KiB whatever the rate, so the time it takes to ship is the link's, and a gapped run measures
  it as well as a continuous one (Cardputer Zero, 8812CU: gapped 20 / 40 MS/s banks ship in <= 1775 us,
  continuous 2.5 MS/s ones in <= 1827 us, +3 % with the LA running).
- `Receiver::open` on USB 2 now runs 64 gapped banks (tens of ms) and keeps 5 MS/s continuous only if the
  latest a bank finished shipping (end_us, from its due time) x 1.08 fits the 1618 us budget. The margin
  is the Cardputer's: a continuous run's slowest bank over minutes was 4.7 % over the probe's. The
  Cardputer measures ~1740 us and gets 2.5 MS/s (5 MS/s and up gapped); a desktop's USB 2 port (1465-1484
  us continuous, Phase 5: x 1.08 = 1603 us) keeps 5 MS/s, not re-measured since. USB 3 is not measured
  (a 40 MS/s bank has ~3 us to spare). Another adapter streaming on the same USB 2 bus or hub during the
  probe slows both; `Receiver::limit_continuous()` caps the rate without measuring around that.

### A late bank is dropped, not a restart (8822B, 2026-12-09, `evidence/bank-drops/`)
- **What happens when the host stops collecting** (`wsdr_rxtest --sink-stall`: the sink sleeps on the libusb
  event thread). The posted transfers carry the stream for as long as they hold (USB 2 at 2.5 MS/s, 64 posted:
  ~42 ms; USB 3, 256 posted: ~21 ms at 20 MS/s, ~10.5 ms at 40). Past that the chip falls behind, and the
  banks it ships then are overrun: a trailer that ends after the ADC was back in the bank ("deadline"), a data
  part whose descriptor the ADC overwrote, the trailer a part early, and pieces of packets cut short or run
  into the next (~130 bytes, 24, 4117, 12306, 16384). Each of these ended the run, and the Receiver restarted
  it (100 ms between starts, plus the start).
- **The stream is still in step after them:** the trailer still carries its bank's seq. So the Receiver now
  drops such a bank (`StreamCfg::drop_late`, after fpvDROID / Play RX), and the pieces are skipped like the
  MAC RX strays (half of them already were: their C2H bit reads clear). `BankMeta::gap` says how many banks
  are missing before a bank, `seq` and `t_utc` step over them, `RxStatus::drops` counts them as they happen,
  `Recorder::push(bank, n, gap)` ends a recording before a gap, and the Soapy module reports
  `SOAPY_SDR_OVERFLOW` when the reader reaches the bank after the gap. Probes and recordings keep the old behaviour (off by
  default in `StreamCfg`).
- **Measured** (19 stalls of each length on USB 3, 9 on USB 2): main restarted on every stall past the
  posted transfers. With drops: 0 restarts for 23-50 ms stalls at 20 MS/s, 12-30 ms at 40 MS/s and 48-100 ms
  at 2.5 MS/s; every gap reported exactly (`seq` and `t_utc` agree with it), and 0 drops in 60 s at 40 MS/s
  without stalls. A restart's hole is ~130 ms; a dropped stretch lasts longer than the pause that caused it
  (a 30 ms pause at 40 MS/s: ~87 ms of banks dropped), as the chip stays late for a while after the host is
  back (fixed by the on-chip skip below).
- **The limit is in time, not banks:** after a run's first 4 banks, a drop that would make more than a
  quarter of the banks of the last 0.5 s dropped ends the run (a host that keeps falling behind still
  reaches the Receiver's fault handling). fpvDROID's "more than 4 within 64 banks" is 0.8 ms at 40 MS/s
  but 13 ms at 2.5 MS/s: it restarted on 55-70 ms stalls there that the stream got through. The quarter of
  0.5 s is ~125 ms of samples, about a restart's own hole: at 40 MS/s the link has ~20 % headroom, so the chip
  clears a backlog at a fifth of real time and a long pause costs more in drops than a restart would.
- **wsdr-studio** (its main, built on this branch): its e2e test passes; with its whole process frozen 15 ms ten
  times at 40 MS/s it restarted 0 times (10 on its current wifi-sdr pin), and a recording across a freeze ends
  before the gap through studio's own `seq` check, the file intact.
- **Late is judged per data packet (2026-12-11, after fpvDROID):** the program stamps when each was taken, and one
  is late when the ADC was back at its start before it started, or at its end before it had gone (20 us to
  spare). Before, a bank was late when it ended after the ADC was back at its first byte, which had long gone
  by then: an LG G7+ (banks ending 0-7 us past that) lost 14 % of its banks at 40 MS/s. On the bench, with a
  30 us guard so that banks end 4-11 us past it, the old rule ended the probe's run at bank 0; the new one
  delivered all 97 656, 41-44 % of them `stale` (the ADC loses a bank's first samples while an earlier one is
  still going out). At the normal 4 us guard nothing changes here: 39.97 MS/s, ship 184-185 us, 0 drops, 0 stale,
  as main.

### The on-chip program skips a bank it is too late for (8822B, 2026-12-09, `evidence/late-skip/`)
- **Why a pause cost more than itself:** after the host is back the program still ships every bank, each
  starting late, and the link has little headroom over the data (at 40 MS/s a 64 KiB bank ships in ~180 us of
  its 205 us), so it takes ~5x the overrun to catch up, all of it dropped banks.
- **The skip** (after fpvDROID / Play RX): before a bank, if it would start more than `skip5` after due, the
  program does not ship it: seq and the target move on and the count goes in the trailer (+36, fpvDROID's
  ten-word layout). `skip_late_us` = period - guard - the link's shipping time (USB 3: 180 us measured; USB 2:
  the link probe's), at least 5 us. A seq jump the count explains is dropped banks (`BankMeta::gap`); one it
  does not (whole packets lost in an overrun) drops every bank up to the trailer's, the one in hand included.
- **Measured:** drops per pause fell to the overrun itself (40 MS/s, 30 ms stalls: 426 -> 99 banks, overrun
  95; 2.5 MS/s, 100 ms: 31.7 -> 17, overrun 17.7). 0 restarts for stalls to 50 ms at 40 MS/s, 80 ms at 20 and
  150 ms at 2.5 (each restarted before); 0 skips in clean runs. wsdr-studio frozen 15 / 30 / 50 ms ten times at
  40 MS/s: 0 restarts each (its current pin: 10). Soapy: one overflow per freeze.

### Faults that need no restart, and a shorter one where it is needed (8822B, 2026-12-09, `evidence/restart-hole/`)
- **Live gain:** a refused EP0 transfer of a gain change (LIBUSB_ERROR_PIPE, ~1 in 4-6 min on a Quest 3S per
  gilankpam/wifi-sdr 6b70d22) ended the run. Now the step goes again with the next bank, from that register's
  table read. Injected (every 7th such transfer, a gain change every 100 ms, 20 s): 93 restarts and the second
  gain never reached before; 0 restarts, 187 resends, both gains at their levels now.
- **`request_usb3(..., force)`:** a chip reading USB23_SW_MODE 2 at USB 2 was left alone (AlreadyTried); a chip
  can power up that way (fpvDROID, a Mac). Set by hand here, force switched it to USB 3.
- **The restart after a fault** was a 100 ms pause and a 30 ms drain, the pause from the first Receiver with
  no measurement. Measured at 40 MS/s (`wsdr_rxtest` "holes": from a run's last sample to the next one's
  first): faults injected on a healthy stream left a 151 ms hole with 100 + 30, 38 ms with 10 + 10 (fpvDROID's
  values) and 18 ms with 0 + 2; restarts after an overrun (the FIFO overflowed: what the drain is for) the same
  ~110 ms shorter. Every configuration started every run the first time, with no extra fault. The Receiver
  now pauses 10 ms and drains 10 ms after a fault; 30 ms after open or a re-open.

### The wait before a bank ships at 40 MS/s (8822B, USB 3, 2026-12-09, `evidence/guard/`)
- A 64 KiB bank ships in ~180 us of the 204.8 us before the ADC is back at it. With the old 20 us wait
  (`StreamCfg::guard_us`) this host ended 4 us short of that; a host ~19 us slower (fpvDROID's LG G7) got
  stale bank starts (1.9 % of samples). At 20, 8 and 4 us here: 0 stale banks in 293k each, no faults; 4 us
  leaves 20 us to spare. The Receiver uses 4 us for continuous 40 MS/s on the 8812BU (fpvDROID PR 58: 0.04 %
  on the G7; 2 us broke a run on a Pixel 8 Pro), 20 elsewhere.
- **Where a bank's 177 us go** (2026-12-11, the per-packet stamps, 40 MS/s, ~100k banks a run): 50.7 us from
  the start to packet 0 taken, then 42.3, 42.2 and 41.9 us for packets 1-3, 0.3 us to the end. A packet is
  ~42 us (16376 B at ~387 MB/s: the C2H engine), so ~8.5 us of the first part was the CPU copying the bank's
  first 128 bytes to the trailer, 32 words over the peripheral bus. The copy now goes to DMEM (unrolled) and
  on to the trailer while packet 0 is in flight: **177.5 -> 174.4 us mean, worst 183-184 -> 180-181 us**, every
  run alike. Packets 1-3 and the data are unchanged (synthetic banks bit-exact at 40, 20 and 2.5 MS/s); 0 drops
  and 0 stale in 150 s at 40 MS/s. With a 30 us guard (banks ending past the old limit, as fpvDROID's LG G7+)
  9394 stale banks of 73242 instead of 30368.

### USB 3 link sleep: the chip is told to refuse it (8822B, 2026-12-14, `evidence/link-sleep/`)
- **What the chip does by itself.** It accepts the host's requests to put the link to sleep (U1, U2) and then
  wakes the link again at once. With the port's U1 timer on, the idle link goes U0 (the timeout) -> U1 (3 us) ->
  Recovery (10 us) and round again: at an 11 us timeout, ~39 700 times a second, 40 % of the time in Recovery.
  With U2 it sleeps ~90 us each time, and one wake-up in ~2400 fails: the link goes Inactive, the kernel resets
  the port, and a posted transfer comes back `LIBUSB_TRANSFER_NO_DEVICE` with the adapter still there.
- **Which hosts ask.** The host decides, per port. Linux on this PC's AMD xHCI never does (no `usb3_hardware_lpm_*`
  attributes, the port's timers 0). A kernel driver can forbid it (`disable_hub_initiated_lpm`); a libusb
  application cannot. fpvDROID's LG G7+ has U1 on. Its Pixel 8 Pro does not seem to sleep the link at all
  (below). The Pixels' `NO_DEVICE` errors with the adapter still there are what a failed U2 wake-up gives here,
  but that is neither shown nor ruled out: none came in the phone runs.
- **What it costs a stream** (the port's timers set by hand, `lpm.py`; the link state read from the xHC,
  `dwell.py`): a bank's first packet waits for the link to be back in U0. At 40 MS/s a bank ships in up to
  192-194 us with a U1 timeout of 2 to 11 us, against 181 without: the LG G7+'s ~194 us, which ended its banks
  past the ADC's return (12-13 % of them, and a stale bank two later for ~43 % of those; PR #34). At 5 MS/s
  192 against 181. With U2 alone, 5 runs of a 20 s stream ended on a port reset.
- **The register.** 0xFF08 bit 3 lets U1 in and bit 4 U2 (0x19 after a USB reset here and on the
  Pixel 8 Pro, 0x1B on the LG G7+ with the same adapter, so bit 1 follows the host; each bit tried alone). It is
  the 8814A's 0xF008, which Realtek's driver clears there; 0xF000.. is not mapped on the 8822B. `Session::open`
  clears both on a SuperSpeed 8822B, after the bring-up. With them clear the link stays in U0 whatever the
  port's timers: 40 MS/s ships in 180-181 us with U1 = 11 us and U2 on, U2 alone runs without an error, and the
  Receiver at 40 MS/s is as without link sleep (39.95 MS/s, 0 drops, 0 stale in 30 s, both ways).
- **Set back when the session ends** (`Session::~Session`, 2026-12-20, fpvDROID's runs). An open by fd does no
  USB reset (below), so the bits stayed clear after the app had let the adapter go, and an adapter left plugged
  into a phone held its idle link awake. LG G7+ with the screen off and the adapter idle after a session, the
  phone's battery current (medians): 285 mA as before; 165 mA with devourer powering the chip down as the
  device goes (fpvDROID's devourer patch; not upstream when written); 111-113 mA with that and the bits set
  back. A freshly plugged adapter: 95 mA (it linked at USB 2 that time). Not measured: the bits set back
  without the power-down, the Pixel 8 Pro, Linux. The next open clears them again after its bring-up.
- **Not the RX-DMA stall.** With U1 flapping (before the change) there was no stall in 120 s at 20 MS/s or at
  5 MS/s on a port that does not stall. Not run: the 8822C and the 8812EU (the register is not checked there, so
  they are left alone).
- **On phones (fpvDROID's runs, 2026-12-14, PR #59's comment; main a0e48ea against the change, interleaved).** An
  open by fd does no USB reset, so the bits stay as the last open left them until the port is reset; the main
  arm set them back at each open.
  - **LG G7+, 40 MS/s (`wsdr_rxtest --rate 1`, 180 s; 3 runs of main, 4 of the change).** Late banks (the old
    rule) 3.6-3.8 % -> 0.10-0.14 %. Stale banks 5917-8837 a run (0.7-1 %) -> 11-45. All of it is the bank's
    first packet: over 60 us in 37-39 % of banks -> 5.4 %. Banks shipping in over 195 us: 11 % -> 4 %; past
    205 us 0.3 % with sleep (the longest 218-219 us), a handful a run without. Drops the same both ways
    (0.03-0.05 %).
  - **Pixel 8 Pro, 5 MS/s (120 s, 3 runs each way).** No change: the first packet takes 50-60 us in 70-80 % of
    banks either way, so this host does not seem to ask for sleep. No `NO_DEVICE` in the 12 minutes (29 C; in
    November they came in spells at 33-37 C).
  - **The stall is as before on both.** G7: 0, 445 and 624 pulses per 180 s on main, 711, 756, 600 and 316 with
    the change. Pixel: one pulse every 12-13 banks either way. So link sleep is not the phones' stall either.

### The Receiver in a browser (WebUSB, 8812BU, 2026-12-09, `web/`, `evidence/web/`)
- The Receiver runs unchanged as WebAssembly. Control transfers go through libusb's Emscripten backend; the
  stream's bulk-IN reads are posted from JavaScript into a ring in the wasm heap (`src/bulkin_js.h`, after
  kepyur), with back-pressure: a slot is reused only after the stream released it.
- Chrome for Testing 158 on Linux, USB 3, the JS reader at depth 512: 40 MS/s 0.003-0.14 % of the banks dropped (median 0.04 %, 24 runs),
  20 MS/s and below none, 0 restarts anywhere. At depth 256 (the native default) 40 MS/s dropped 2.0-2.7 %;
  libusb's own reader 5.9-6.0 % at 256 or 512. A completion reaches the page later than through usbfs, so the
  web build posts 512 at every rate (8 MiB; at 1024, the kernel's whole usbfs budget, the last submits fail and the reader keeps what it got).
- Back-pressure: page pauses up to ~50 ms cost nothing at 40 MS/s (the ring holds them); 100 ms ones dropped
  ~290 banks each, 0 seq errors, no restart. On USB 2 the link probe picks the same rate as natively.

### Two adapters at once (2 x 8812BU on one host, 2026-12-14, `evidence/dual-adapter/`)
For receivers that run one decoder per adapter and merge the decoded frames (diversity). Passive: access points
on channel 36 and on 2.4 GHz channel 1, nothing transmitted. Adapter A 40:a5:ef:51:56:61 sat on the stalling port
(bus 6), B 98:6e:e8:20:8a:be on bus 8; 40 MS/s. Each adapter in its own `wsdr_rxtest --rec` process;
`tools/pair_check.py` finds the same frames in both recordings and compares.
- **Capture time (`BankMeta::t_utc`): the same sample agrees between the two adapters to +-26 us. MEASURED.**
  31 separate recordings of 3 s over an hour (each a fresh open, so a fresh clock anchor), 5 GHz and 2.4 GHz:
  the mean difference of a recording was between -3.4 and +4.2 us, its spread 7-11 us (sd), and the extremes of
  all of them -26.2 / +25.3 us. The same in a run's first 100 ms, after a restart, and across holes. A search
  +-13 ms wide found no second population. So frames of 11-17 ms can be paired by `t_utc` alone on one host;
  between hosts the difference is the hosts' clock error.
- **Holes are where the index says. MEASURED.** With B's sink put to sleep 30 ms every second (19 holes of 97-98
  banks, 1859 banks lost in 20 s) the two sample counters (`seq` x 8192) stayed on one line to 13 samples (sd)
  through all of them, and `t_utc` stepped over each hole by its length to 0.2 us. One bank off would be 8192.
- **The crystals: A runs 12.2-13.5 ppm slower than B, the same on the sample clock and on the carrier. MEASURED.**
  The sample counters drift apart by -12.25 ppm (~490 samples a second at 40 MS/s); the carrier offset between
  the two (+63.5 kHz at 5190 MHz, +29.7 kHz at 2422 MHz) is -12.23 ppm and -12.28 ppm of the centre. The two
  figures agreed within 0.06 ppm in 11 of 11 recordings (0.02 typical; 3 s each): LO and ADC clock are one crystal, so one
  number corrects both. Drift, both adapters warm: -13.46 ppm at 10:10 UTC, about -12.4 from 10:26 to 10:46, -12.25 at 11:12,
  and 0.1 ppm up and down between recordings a minute apart. Not measured: a cold start.
- **A second adapter streaming costs the first nothing. MEASURED,** 10 min each at 40 MS/s on bus 8: alone 1
  restart, 5 banks dropped, 2 stale; with A streaming beside it 1 restart, 4 dropped, 2 stale. Then both for
  30 min: B 1 restart, 10 banks dropped (6 holes), 3 stale of 8 788 446 banks; A, on the stalling port, 1
  restart, 1603 dropped (899 holes), 903 stale, 914 RX-DMA pulses, and still streaming at the end. "No fault at
  all in 30 minutes" is not met by one adapter either: each of B's three runs had one RX-DMA stall the pulse
  did not free (at 115, 417 and 186 s; a 250 ms hole) and 2-7 that it did, so bus 8 stalls too, about 100
  times less often than bus 6. A decoder has to take holes anyway.
  **On bus 2 + bus 8 the pair then ran 30 min with no fault at all** (the adapters replugged and swapped: A
  now on bus 8, B on bus 2; `h1/bus2-30min.log`, `h1/bus8-with-bus2-30min.log`): 8 789 656 and 8 789 525
  banks, no restart, no bank dropped, none stale, no RX-DMA stall or pulse on either. One run; whether bus
  8's earlier stalls went with the adapter, the plug or chance is not known.
- **Bursts at 0 Hz in both adapters at once** (within +-0.6 MHz of DC, 6-10x the noise, a few a second, with no
  carrier offset between the adapters, so not a signal that came through the mixers). They mark time as well as
  a frame does; a carrier-offset estimate has to leave the middle 2 MHz out or it reads 0 Hz. Not explained.
- **Two adjacent spans follow a hopping link across 80 MHz. MEASURED** on an ExpressLRS link (50 Hz, 10 mW, its
  receiver answering), adapters at 2422 and 2462 MHz (2402-2482), 6 s (`evidence/dual-adapter/elrs/`,
  `hopscan.py`, `hopfine.py`): 142 of 147 hops seen (131 in both of their slots); the 5 others are what the
  two channels below 2402 MHz would give (2 of 80: 3.7 expected). Packet interval 20.0002 ms, a hop every 2
  slots, the receiver's answer in one slot of 4, 78 channels seen, 2402.4 to 2479.4 MHz. Against the link's
  one slot grid the two adapters' burst starts sit at +2.2 and -1.1 us (sd 8.7 us each, extremes -21 / +22
  us): the capture times agree in this layout as they do on one channel. Level over the span: within 2 dB to
  +-17 MHz, 2-7 dB down in the last 2 MHz. Both adapters on the better ports (bus 2, bus 8): no bank lost.
- **The ExpressLRS packets decode, stick values and all. MEASURED** on the same 6 s (`elrs_decode.py`,
  `elrs/decode.txt`, `elrs/sticks.csv`): of 290 bursts 276 gave 8 bytes whose 14-bit CRC is right with one
  seed, and that seed is the one the link's binding phrase gives (OTA version 3): 205 stick packets, 69
  telemetry, 2 sync. The 50 Hz mode is LoRa SF8 at 812.5 kHz, sync symbols 8 and 16, 18 payload symbols, in
  the SX1280's "long interleaved" 4/8 coding, which the data sheet does not describe. Found here from the
  parity relations between the bits (each codeword showed its 14 weight-4 checks): take symbol value - 1,
  drop the 2 low bits of the first 8 symbols, Gray-map (v ^ v>>1), and string the bits of all 18 symbols
  together low bit first; bit b of codeword c is then number 16*b + c (all 16 codewords' first bits, then
  their second...). The codewords are LoRa's Hamming(8,4), two a byte with the low half first, and the
  whitening is LoRa's. Only this mode tried: other rates use other SF and lengths.
  Checked against the handset: a second 6 s with the throttle moved from low to high and channel 6 flipped
  (`elrs/decode-thr-high.txt`) gave channel 3 = 1011 where it was 12, and the first round-robin switch = 5
  where it was 0; channels 1, 2, 4 (532, 517, 513) and the other switches the same in both.
  **The 250 Hz mode decodes by the same rule** (`elrs/decode-250hz.txt`): SF6, 22 payload symbols, none
  short of bits, and two extra up-chirps of value 1 between the down-chirps and the payload (as Roesler et
  al. 2026 report for SF5/6). 1234 of 1287 bursts with the CRC right, the same stick values; a hop every 4
  packets, one packet in 4 from the receiver. 294 of 329 hops seen in all 4 slots, 34 in some, 1 in none.
  The partly seen hops sit within 4 MHz of the lower adapter's centre (25 of 34; 4 at the upper's): the
  burst finder's weakness there, not looked into.
- **A signal up to 2 MHz outside a 40 MS/s span folds in only ~12 dB down** (same run: every burst on 2440.4
  and 2441.4 MHz, 1.6 and 0.6 MHz below the upper adapter's span, also showed at 2480.4 and 2481.4 in it, 8 of
  8; and the mirror case in the lower adapter). With two spans side by side the other adapter tells which is
  real.
- **Recording to /dev/shm** made the sink stall up to 12 ms in one 12 s run (229 banks lost on bus 8, which
  loses none otherwise); 3 s recordings lost none. Treat a tmpfs as a slow disk once the page cache is full.

### The stream thread's priority (8822B, USB 3, 2026-12-18, `evidence/thread-priority/`)
- **Under full CPU load banks are dropped.** 40 MS/s through the Receiver with 12 busy loops on a 12-thread
  Ryzen 5 7640HS: 0-1506 banks dropped per 45-60 s arm (126-1506 in 6 of 8 arms), no restarts; the sink (on
  the libusb event thread) stalled for up to 24 ms and a bank's last sample was up to 29 ms old when it reached
  it. Idle: 0 drops.
- **What helps** (3 runs each, interleaved, under load): nice -10 0 / 0 / 0 drops, the oldest bank ~4 ms;
  SCHED_FIFO 10 0 / 0 / 0, the oldest 0.5-1.1 ms. The process kept off the CPU that takes the xHCI interrupt:
  0 / 0 / 12, and 1144 and 1 in two earlier runs. `/dev/cpu_dma_latency` held at 0 (no deep C-states; C3 exit is
  350 us here): no clear effect (idle 0 and 46, load 188 against 126-1506): the 256 queued transfers (~10 ms)
  already cover the wake-up. These are the settings w1700k-sdr tunes (loss 2.1 % -> under 0.1 % there).
- **The Receiver's worker now asks for SCHED_FIFO 10, else nice -10** (Linux). An ordinary user has neither
  (Ubuntu: `ulimit -r` and `-e` 0), so it takes `setcap cap_sys_nice+ep` on the program (not on a nosuid
  mount) or an rtprio limit; without them the thread stays as it was and stderr says so once. With the
  capability, under the same load: 0 / 0 / 0 drops, the oldest bank 0.3-3.2 ms; without, 0 / 135 / 28,
  7-18 ms (another session's MT7922 SDR ran beside both arms).
- **Against it.** The sink runs on that thread, so a sink that does real work at SCHED_FIFO takes a CPU from
  everything else below it; the sink contract (copy and return) already asks for that. Not run: an AppImage
  (setcap does not survive it), phones (Android's own thread priorities), the 8812CU path, macOS.

### Unknowns (Phase 2 exit list)
1. Does dbg port 0x8fc = 0 give a live bus on *our* unit? devourer reports dbg_port 0 as dead and uses
   0x880 (`docs/la-capture.md`). Conflicting; test both. **Resolved (8822B):** both are live.
2. Does the free-running ring stay fresh with devourer's bring-up (DIG/watchdog threads touching BB regs)?
   **Resolved (8822B):** live, ≈1 % identical between reads. Long-run disturbance is not yet measured.
3. Gain: no manual AGC freeze path known (ac54 open item; devourer has IGI control — test pinning it).
   **Resolved (8822B):** the fixed-gain recipe above. The 8822C is untested.
4. The TX-SRAM→C2H address alias (bank bases 0x16000/0x6000) — empirical on one ASUS unit; confirm here.
   **Resolved (8822B):** both aliases deliver on our cut; the remaining blocker is the 16 KiB wedge.
5. Linux usbfs tail latency vs WinUSB RAW_IO — whether 20 Msps holds and where 40 Msps breaks.
   **Open:** the 16 KiB wedge is the immediate blocker; a USB2 run and a host-stack comparison are the
   next tests (handoff note). The measured on-chip latency is inside the 40 Msps window, so tail
   latency is not the current limiter.
6. Whether the MIPS16e2-only / 0x230 splice behaviour holds on our cut (same die/cut 3 as ac54: likely).
   **Partly resolved:** code spliced at 0x230 runs on our unit; the implemented MIPS16e2 subset is
   characterized above.
7. 8822C: custom-code entry without vectors (ROM), EMEM layout, C2H register/addresses, LA ring at
   0x20000..0x40000 (devourer: same window), the 7.4-sample A/B skew, USB-2 bandwidth.
8. BW40/80 taps (80/160 Msps?) and dma_type 4–15 formats (dual-path packing) — undecoded.
   **Partly resolved (8822B):** dma 4 is A + B, 12-bit each, in one word (above); BW40/80 taps in
   `notes/wide-tap.md`. dma 6–10 are still inferred only.
