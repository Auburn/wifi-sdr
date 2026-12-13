# FM analog video from the RTL8812BU (8822B): B/W and colour NTSC

Research notes and tools, 2026-12-10. Radiated bench: ch 161 only, bursts of 10 s or less, TX gain 0 (gain 0..31
in the sweep below, with the owner's OK), TX 8812BU 8-1, RX 8812BU 2-1, about 1 m apart.

## How it works
- With LO injection off, the TX output is the LO-leak IDAC vector, RF 0x58 (I [19:14], Q [13:8]). Writes only
  take effect with RF 0xDF[4]=1. Rotating the vector on a circle gives single-sideband FM.
- The WCPU (`src/fw/txvid8822b.S`) plays a run list. Each sample adds a phase step and writes one LSSI word.
  - Run word: [31:23] n, [22] pixel, then [15:0] step (const run) or [21:0] address (pixel run).
- `wsdr_txprobe fwvid --vid-bin F` plays a field composed on the host (`vidcomp.py`, `colour_field.py`).

## Chip timing (measured on hardware)
- **Writes:** 200.0 ns each (5.000 MS/s), the bus write limit. MCUFW_CTRL [13:12]=1 halves the CPU and slows
  writes; 2 or 3 leave the chip unable to boot firmware until [13:12] is cleared (`fix80.cpp`).
- **Run switches:** const→const costs 0. The const→pixel plus pixel→const pair costs 0.3055 µs. Pixel→pixel
  costs 0.3375 µs. The split of the two pixel→pixel switches inside a line varies by about 25 ns between runs,
  so keep the burst and the picture in one pixel run.
- **IMEM:** pixel bytes cost about 25 ns more each, so IMEM can't hold pixels.
- **DMEM:** holds data below 0xC000 only (48 KB; `fb.verify`); addresses wrap at 64 KiB.
- **Host access:** any host DMEM access during play stretches one line by about 1 µs, so nothing is polled now.

## Colour NTSC (`colour_field.py`)
- **Line:** [A: front porch, sync, breezeway (shared)][B: burst 12, porch 8, picture W (one buffer per line)],
  313 writes, 63.2765 µs measured = 226.5 subcarrier cycles. The subcarrier flips 180° each line, fsc
  3.579528 MHz.
- **Field:** 262 equal lines, progressive, 60.32 Hz.
- **Memory:** test cards dedupe to about 6 KB. Pictures fit at 156 px × 230 lines.
- **Decoding:** kepyur and studio report NTSC, colour, about 94 % of lines locked. Hue is right to within about
  4°, repeatable across runs. Whether a digital decoder acquires colour at all depends on the circle centre
  (Colour in a digital decoder, 2026-12-13).
- **Chroma gain G:** saturation is ×0.69 at G=1.3, the best compromise. The 1.42 MHz alias, an inherent 5 MS/s
  image of the 3.58 MHz chroma, drives luma past the decoder's clamp at high G (fable-colour-review.md). Below
  G≈0.7 the burst is too noisy at gain 0 and the colour killer turns colour off.
- **Circle centre:** measured null ≈ I 15.0, Q 20.86 (`--lok-i0 15 --lok-q0 20.86`). The residual carrier
  went from −19 dB to below −32 dB against the tone. Re-measured 2026-12-11 (mono, gain 20): `--centre 15.2,21.2`
  -33 dB on both runs, against -20 / -24 dB for the default (the LOK value, which varies between starts) and
  -27 dB at 15,20.86; brightness noise 1.1-2.6 dB lower than the default, the diagonal hatch gone. Per card, so
  not a default: pass it with this card. It also decides whether a digital decoder acquires colour (Colour in a
  digital decoder).

## TX gain (RF 0x00[4:0])
The IDAC tone goes through the TX gain chain. `fwlok` tone (312.5 kHz, radius 14), RX 20 MS/s IGI 0x30, 1 m:

| gain | tone over RX floor | TX noise rise near tone (1-4 MHz) | tone minus noise rise |
|---|---|---|---|
| 0  | 42.7 dB | (below the off reference) | - |
| 6  | 51.8 dB | 0 dB | 52 dB |
| 12 | 54.8 dB | 1.8 dB | 53 dB |
| 16 | 57.1 dB | 2.7 dB | 54.4 dB |
| 20 | 60.1 dB | 4.5 dB | 55.6 dB |
| 24 | 61.2 dB | 5.4 dB | 55.8 dB |
| 28 | 62.0 dB | 8.1 dB | 53.9 dB |
| 31 | 62.2 dB | 9.0 dB | 53.2 dB |

Steps come in pairs (2≈4, 6≈8≈10). Above 24 the TX noise floor rises faster than the tone, so **gain 20 is the
sweet spot**: about +10 dB usable SNR over gain 0. RX peak stayed at 15k of 32k counts (no clipping).

Colour bars (`mg*.vidb`), kpcol + huemeas, 4 s each:

| TX gain, G | burst_err | sat | white-bar luma noise | hue |
|---|---|---|---|---|
| 0, 1.3  | 0.25  | ×0.70 | 0.060 | +3.7° |
| 20, 1.3 | 0.145 | ×0.75 | 0.038 | +4.0° |
| 20, 1.0 | 0.21  | ×0.79 | 0.042 | +4.7° |
| 20, 0.7 | 0.38  | ×0.79 | 0.062 | +5.4° |
| 20, 0.5 | 0.39  | ×0.33 | 0.084 | +9.9° |

Lock stays about 94 % (beacon tears and the line rate, not noise). Lower G no longer kills colour at 0.7, but
the decoder scales chroma by the burst, so a weak burst shows as chroma noise: G 1.0-1.3 stays best. Live in
studio at gain 20 the testsrc2 photo held colour for the whole 9 s burst (it flickered at gain 0):
`results/studio-colour-testsrc2-gain20.png`.

## Full width and moving pictures (2026-12-10, evening)
- **Full width:** the black right part of the screen was front-porch padding, not memory: a 156 px picture left
  ~110 samples of the 313-sample line unused. `--width 258` fills the active line (front porch 8 samples). Such
  a line needs 278 bytes, so `--share 2` lets lines l and l+2 (same subcarrier phase) share one buffer:
  115 buffers, 32 KB, 230 picture lines. Decodes on hardware: NTSC colour, 94 % lock.
- **Input:** any image (`--img`, `--crop43` for the 4:3 screen shape) or any ffmpeg input (`--video FILE` or
  `--video lavfi:testsrc2`, `--fps`, `--nframes`, `--ss`), which writes `X.vidf` next to `X.vidb`.
- **Playback:** `fwvid --vid-bin X.vidb --vid-frames X.vidf`. The field loop starts at line 10 (after vertical
  sync); the picture starts after an 18-line copy slot. Per frame the host stages 32 KB in the packet buffer
  (3.9 ms over USB), then arms DDMA ch0 without OWN; the firmware starts the copy at its next field start
  (1084 us), acks it (CTRL = 0), pads to the slot with a blank-level run of T - 5 * copy_us samples, and resumes
  at line 28. Measured from the capture, the first sync after a slot lands within 1 us of the grid (std 0.4 us).
  Up to 30 frames/s runs with no late frames (one copy per field is the hard limit, 60/s).
- **Stalls:** every host write through the register window stalls the embedded CPU ~5.4 ns per byte (~2.7 us per
  504-byte control transfer, ~173 us per 32 KB frame), wherever it lands. The DDMA into DMEM stalls it for the
  whole copy, which is why the copy sits in the slot. The staging burst (~62 lines) still lands in the picture:
  kepyur loses the line grid where two stalls land in one line, a torn band in some fields.
  | staging | lock (15 fps) |
  |---|---|
  | 504-byte transfers back to back | 87 % |
  | 128-byte transfers | 79 % |
  | 64-byte transfers | 69 % |
  | 504-byte transfers paced 130 / 250 us apart | 72 % / 58 % |
  Spreading the stalls breaks more lines; back to back is least bad. Lock: still 94 %, 15 fps 87 %, 30 fps 79 %.
- **Live:** studio shows the zooming photo at 15 frames/s, NTSC colour, 88 % locked
  (`results/studio-moving-15fps.png`).
- **Bulk staging fixes it (`--vid-bulk`):** the vendor firmware-download path (fable-speed-review.md). One
  bulk-OUT packet per frame (48-byte TX descriptor, QSEL beacon 0x10, first bulk-OUT endpoint 0x05) lands in the
  TX FIFO at beacon head page 0x1E0 (REG 0x0204 = page | 0x8000; 0x0205 bit 7 = valid), with 0x0550 bit 3 off /
  bit 4 on, 0x0101 bit 0 (ENSWBCN) and 0x0422 bit 6 (EN_BCNQ_DL) off; all four are restored at the end. The DDMA
  then copies from 0x1878F030. Staging takes 0.32 ms per frame and adds no measurable stall (field length equals
  a still's).
  | frames/s | register-window staging | bulk staging |
  |---|---|---|
  | still | 94 % | 94 % |
  | 15 | 87 % | 93 % |
  | 30 | 79 % | 92 % |
  | 60 (a new frame every field) | - | 90 % (the 18 slot lines per field have no sync) |
  The torn bands are gone; studio shows the zooming photo at 30 frames/s, NTSC colour, 92 % locked
  (`results/studio-moving-30fps-bulk.png`).

## Limits
- **Grain:** at gain 20 about half is thermal FM noise and about half a beat with a leftover carrier at
  each level's own frequency (2026-12-11). Gain 0 -> 20 lifts the RF CNR only 8 dB (15 -> 23 dB in 20 MHz),
  as the TX noise rises with the tone, so picture noise falls only about 4 dB. Frame copies and the 6-bit
  rounding are not causes; the card's measured null (`--centre 15,20.86`) helps only about 1.3 dB.
- **Saturated colours:** at G 1.3 they swing down to the sync tip (ffmpeg testsrc2: 43 % of pixels below
  -20 IRE) and studio's decoder lost line lock on it, twice (the goggles held it); black and white held lock
  (below).
  On 2026-12-13 neither fpvDROID's nor kepyur's decoder acquired the colour test card with the centre read at
  start; with this card's `--centre` they did (Colour in a digital decoder, below).
- **Deviation:** sync tip to white 2.0 MHz in black and white, 2.2 with `--colour`, 2.5 with `--mid-grey`;
  a real VTX has about 8 MHz.
- **Stripes:** the 1.42 MHz alias shows on coloured areas. Only a faster write clock would cure it, and none was
  found.
- **Goggles:** lock with occasional tears and faded colour, only with the sync tip on the carrier (below).
- **5 MHz ripple (model, fable-quality-review.md):** the zero-order hold puts a pixel-clock ripple on the
  discriminator output of 2.2 x the level's offset from 0 Hz; part of the grey texture, coloured grain and green
  white. No transmit-side filtering helped in the model; a 1.42 + 5 MHz notch in a bench decoder took
  saturation from x0.73 to x0.98.

## The library form (2026-12-10)
- `src/vtx.{h,cpp}` (`VideoTx`), `src/ntsc_compose.{h,cpp}` (`NtscComposer`, byte-identical to
  `colour_field.py --G 1.3 --width 258 --lines 230 --share 2 --dev 2.2 --zero -40` on a test frame, also with
  `--invert`, and with `--dev 2.5 --zero 30` for `mid_grey`, before the 2026-12-11 line layout; see Goggles)
  and `src/wsdr_vtx.cpp`.
  `wsdr_txprobe fwvid` is now a thin front end over `VideoTx` for `.vidb`/`.vidf` files from the Python composer
  (still gated by `lab/`); its register writes are no longer in txprobe's journal.
- Plan review (fable-plan-review.md) changes taken: `frame()` waits for the pending copy (no drops at 60/s);
  one teardown that halts the CPU before any host DDMA; RF 0x58 bit 1 is no longer set at arming (it radiated
  the carrier until the first circle word); thermal tracking off is checked; DMEM read-back mismatch throws.
- Acceptance on hardware (final code, USB 3, gain 20, 1 m): test card NTSC colour 94.1 % lock; ffmpeg pipe
  at 30 frames/s 90.6 %; unpaced input 303 frames in 303 fields (one copy per field, none failed) 88.8 % (piped then; a pipe now
  skips to its newest frame, so unpaced input needs `--raw FILE`); no
  carrier before the first field (carrier bins at background, total power flat until the field starts);
  Ctrl-C: exit 0, status printed, power back to the floor. At USB 2 the DMEM load read back 92 of 33468 bytes
  wrong, so `VideoTx` requires USB 3.

## Goggles (2026-12-10, analog FPV goggles on band A ch 4 = 5805 MHz, ~1 m, gain 20)
Between two IDAC writes the phase stands still, so a fast analog discriminator reads the carrier frequency
(0 Hz) for most of each 200 ns, plus a pulse at each write: a 5 MHz ripple that grows with a level's distance
from the carrier. With mid-grey on the carrier the sync tip rides on a ripple larger than the sync pulse and the
goggles' sync separator cannot find it; our digital decoder filters the ripple and locks. Putting the sync tip
on the carrier (`colour_field.py --zero -40`) gives clean sync pulses.

| Signal (`colour_field.py`) | Goggles |
|---|---|
| mid-grey on carrier (`--zero 30`), colour, dev 2.5 / 3.5, normal or `--invert` | no lock: picture faint under shape-changing noise; 10 dB more signal changed nothing |
| B/W, blanking on carrier (`--zero 0`, dev 3.4) | locked, then lost it (blue screen) |
| **B/W, sync tip on carrier (`--zero -40`), dev 2.3 or 1.6** | **lock, some tearing** (the same at both deviations) |
| the same, `--invert` | breaks up a lot |
| **colour, sync tip on carrier, dev 1.8 / 2.2** | **lock, some tearing, faded colour** |
| the same, `--bob` (two 263-line fields, second picture one line lower) | no visible difference; dropped |
| `wsdr_vtx` moving clip from ffmpeg, 30 frames/s | holds lock, tearing as on the test card |
| the same at 60 frames/s (a copy in every field; 605 copies in 10 s, none failed) | much more tearing |
| colour card, sync tip on carrier, dev 2.2 (the default; burst 1 of the session below) | best overall |
| carrier at -30 IRE, dev 2.2 / dev 1.7 at -40 (fable-goggles-review.md proposals) | no better than the default |
| carrier at -20 IRE, dev 2.2 | black and white: the goggles drop the colour |
| 60 frames/s with the field loop starting at line 4 (`colour_field.py --loop-start 4`) | judders a lot (worse than line 10) |
| 30 frames/s, loop at line 4 | ok, no better than line 10 |
| `wsdr_vtx` colour against black and white, clip and testsrc2, default and measured centre (2026-12-11, two runs) | all much alike with some tearing; black and white clearly sharper; centre no visible difference; colour held lock on testsrc2 |
| `wsdr_vtx` with the run switches at the sync's edges, against the old layout (2026-12-11, three bursts each, DVR recordings) | far less tearing (below) |

**The tearing came from the run switches.** Each switch between a line's two pixel runs holds the phase for 0.3375 µs at the carrier: the sync
tip. In the old layout one such hold sat 2 µs before every sync, after the last pixel, so a sync separator took
it for the sync edge on some lines and not on others, depending on how bright the picture's right edge was:
those lines shifted 2 µs. The library now puts both switches at the sync's edges, [A: sync 20][B: breezeway 5,
burst 12, porch 8, picture 258, front porch 10], where the holds only lengthen the sync to 4.675 µs.
- **Goggles' DVR** (hdz_0105 to 0110; a white line drawn down the picture, its position measured per row):
  torn rows per frame, median, from 1.6 to 2.4 % down to 0 to 0.3 %; rows off by more than 20 px from 2.3 to
  3.2 % down to 1.1 to 1.6 %. The old tears clustered at the top; the rest is even over the height.
- **What remains:** about 1 frame in 8 still shows a thin noise band with the picture below it shifted, roughly
  every 100 ms. That fits beacons on the channel; not confirmed.
- **Bench decode** (kepyur, gain 20, `results/sync-runs-ab.png`): lock unchanged (0.92 in black and white and in
  colour; centre not recorded, see Colour in a digital decoder); colour hue and saturation unchanged.
  `--mid-grey --colour` drifts in hue in both layouts.
- **Cost:** the picture region grows to 33,988 bytes (copy 1142 µs), so the copy slot is 19 lines.
- Line timing was never the cause: on our RX the sync edges jitter about 22 ns.

60 frames/s is worse because of the frame copy: while it runs (~1.1 ms) the CPU waits and the output holds
at 0 Hz, which in this mode is the sync tip. Each copy field so gets about 17 lines (18 since the 2026-12-11
layout) of continuous sync level and no line sync right after the equalising pulses; at 30 frames/s only every other field does. **Feed goggles
at most 30 frames/s.** A split copy would not help (a 9-line hold in every field), and starting the copy at
vertical sync so the hold merges with it made the goggles judder (table). Our own decoder also counts each
copy's hold as a second vertical sync at 60 frames/s (108 fields where 54 were sent), and not with the loop at
line 4; that does not help the goggles.

The burst number can be drawn into the picture with `colour_field.py --label N`, which made the session above
readable on goggles.

**Studio can have both (fable-goggles-review.md).** The grain on the goggles signal is the 5 MHz ripple alone
(white sits 140 IRE from the carrier instead of 70). A 5 MHz notch on the decoder's discriminator output
removes it: on hardware captures of the same card, saturation x0.51 -> x0.67 for the goggles signal and
x0.65 -> x0.66 for mid-grey (`results/notch-compare.png`, kepyur with `KP_N5=5.0`). It belongs in the
decoder (wsdr-studio), NTSC only (it would cut PAL's 4.43 MHz chroma).

The library and `wsdr_vtx` therefore default to the sync tip on the carrier with 2.2 MHz (the most that fits
below 2.5 MHz with colour; `wsdr_vtx` now sends black and white unless `--colour`, below). In wsdr-studio
this is grainier and paler (94 % locked, saturation about x0.36 against x0.73); `wsdr_vtx --mid-grey --colour`
(`NtscOpts::mid_grey`) restores the old signal for a digital receiver (`results/studio-goggles-vs-midgrey.png`:
default left, `--mid-grey` right; `results/studio-goggles-moving.png`).

## RTL8812CU (8822C): tried and dropped (2026-12-11)
- The CPU's register stores take 262.5 ns each (`wsdr_cu rfrate`), to RF 0x58 and to any BB register alike:
  slower than the 8822B's 200 ns, so the IDAC method would be worse there.
- The IQK engine's calibration tone (`wsdr_cu nctltone`) is a 5.89 ms one-shot; its frequency is
  `0x1b2c[11:0]` x 156.25 kHz. Holding or steering it is untested; the best case is B/W at 3.81 MS/s.
- Source review, results and the untested leads: `fable-8822c-review.md`. The 8822B stays the transmitter.

## Black and white (the `wsdr_vtx` default, 2026-12-11; `--colour` for colour)
No burst or chroma (G = 0); line sharing and 2.0 MHz white (below) come with it, chosen for what also helps
goggles. On goggles it looked much like colour but clearly sharper (table above), so it is the default. Bench A/B at ch 161, decoded by studio's kepyur: `results/mono-ab.png`
(against colour), `results/mono-improve.png` (below).
- **Against colour:** held lock (0.93) on testsrc2, where colour lost it; sharper, no colour fringes or speckle.
  The diagonal hatch, plainer in mono, is the leftover carrier's beat; kepyur low-passes brightness either way.
- **Adjacent lines share a buffer** (l, l+1 instead of l, l+2, which only colour's subcarrier phase needs):
  diagonal edges no longer stair-step; same buffers and copy time.
- **White at 2.0 MHz instead of 2.2:** at gain 0, FM clicks on white about 4x fewer (13 to 3.5 per ms, twice),
  for ~0.8 dB more noise; no visible change in studio at gain 20.
- **Circle centre:** the leftover carrier causes the hatch; see Colour NTSC for this card's `--centre`.

## Colour in a digital decoder (2026-12-13)
- **Symptom:** `wsdr_vtx --colour` (G 1.3) with the test card, the circle centre read at start (the default):
  fpvDROID's decoder (wsdr-studio's since studio #73) and kepyur 43406cd acquired it in 1 of 13 bursts at G 1.3
  (ch 161, ~1 m, gain 20; 20 and 40 MS/s, carrier centred or 10 MHz off). Black and white locked (84-97 %).
- **With this card's `--centre 15.2,21.2`:** 4 of 5, at 20 and 40 MS/s alike, 96 % of lines locked, in colour,
  acquired 1-3.5 s into each burst. The earlier colour results (94 % above, 0.92 after the run switches
  moved, the live check of 2026-12-11) did not record their centre; a good one would explain them.
- **Mechanism:** saturated chroma and its 1.42 MHz alias get through the sync path's 1 MHz low-pass and dip
  below the sync threshold (halfway from tip to blanking) for about an hsync's width: 1,200-1,600 such pulses
  per 60 ms against about 950 lines, so the line-spacing score falls to 0.1-0.3. With the carrier off-centre
  the dips also made a histogram peak at -0.85 MHz, below the tip, and the threshold went under every sync.
- **Not explained:** the chip model (`vidsim.py`) of the same field decodes in colour down to 11 dB CNR, and with
  a carrier added it fails only near -10 dB, far above this card's -20 to -24 dB; so why the leftover carrier
  matters this much on air is not known. Not the cause: the run layout (783b360 reverted, 0 of 3), the rate.
- **Chroma gain** (a scratch build; default centre), decoder: G 1.0 1 of 2, 0.7 2 of 2, 0.5 and 0.3 1 of 1. On
  HDZero goggles in analog mode (judged on their DVR, numbered bursts, `--centre`): G 1.3 and 1.0 as much
  colour as these goggles show from this transmitter (still paler than a real VTX); 0.7 paler, and once in 3
  black and white (G scales the burst too, and their colour killer dropped it). Hue drifts down the picture.
- **G stays 1.3:** goggles need the burst, and 1.0 gained the decoder too little (one or two bursts per
  setting, so a thin choice). For a digital decoder pass the card's `--centre`, or send black and white (the
  default); `--mid-grey --colour`, the earlier signal for a digital receiver, was not tried here.
- **Goggles and the centre** (DVR): with the centre read at each start, 2 of 5 bursts were heavily speckled and
  torn, one at the same G as a clean one; with `--centre`, none of 9.

## Next steps
- Goggles at 60 frames/s would need line sync during the frame copy (the CPU waits on the DDMA today);
  the split copy and the line-4 loop start did not help.
- Better colour on goggles without losing lock (fable-goggles-review.md); check whether the remaining tears
  are beacons on the channel.

## Tools
- `wsdr_vtx` (src/wsdr_vtx.cpp): the tool; test card or RGB24 frames from ffmpeg; `--mid-grey`, `--invert`, `--colour`.
- `colour_field.py`: the research composer; defaults to the mid-grey signal (`--zero 30 --dev 2.5`) that the
  measurements above it used.
- `vidsim.py`: the chip model.
- `kpcol.cpp`: kepyur offline colour decode; `KPLP_MHZ` sets a channel filter.
- `huemeas.py`: per-bar hue and saturation.
- `colsim.py`: ideal-composite simulation.
- `run_lok.py`: TX plus RX capture.
- `studio_tap.mjs`, `studio_cmd.mjs`: drive a running wsdr-studio.
