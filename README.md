# wifi-sdr

Realtek 88x2 USB Wi-Fi adapters as raw-IQ receivers.

The RTL8822B and RTL8822C baseband has a logic-analyser (LA) tap that writes 12-bit ADC samples into a
ring in the chip's TX FIFO. wifi-sdr keeps that ring free-running and loads a small MIPS16e2 program onto
the chip's embedded CPU (RAM only). The program ships every 64 KiB ring bank to the host over the USB
bulk-IN (C2H) path. On the host, the banks are reassembled, checked for gaps and staleness, and
offered as an SDR stream. Chip bring-up (firmware, RF, tuning) comes from
[devourer](https://github.com/OpenIPC/devourer), a userspace libusb driver.

Status: **experimental, receive only**, plus two experimental transmitters: [analog video](#experimental-analog-video-tx)
as a test source for the receive side, and any I/Q with the MT7922. Every number here was measured on two bench units on one host.
The evidence is under [`evidence/`](evidence/), and the details are in [FINDINGS.md](FINDINGS.md).

## What works

| Adapter | Chip | Link | Continuous IQ | Gapped (spectrum only) | Paths |
|---|---|---|---|---|---|
| RTL8812BU `0bda:b812` | RTL8822B (Jaguar2) | USB 2 | 2.5, 5 MS/s³ | up to 80 MS/s | A + B² |
| RTL8812BU `0bda:b812` | RTL8822B (Jaguar2) | USB 3 | 2.5 – 40 MS/s | 80 MS/s | A + B |
| RTL8812CU `0bda:c812` | RTL8822C (Jaguar3) | USB 2 only¹ | 2.5, 5 MS/s | up to 40 MS/s | A + B, coherent |
| RTL8812EU `0bda:a81a` | RTL8822E (Jaguar3) | USB 2 | 2.5, 5 MS/s | up to 40 MS/s | A + B |
| MT7922 `14c3:0616`⁴ | MT7922 | PCIe | 40 MS/s (A + B), 80 MS/s (A or B) | 160 MS/s (A or B) | A + B |
| MT7921 `14c3:7961`⁵ | MT7921 | PCIe | 40 MS/s (A + B), 80 MS/s (A or B) | – | A + B |

¹ The efuse on this 8812CU board disables USB 3.
The 8812EU runs the 8822C code unchanged (same firmware entry stub, LA ring, C2H map and streamer; 20 s
runs at 5 MS/s with zero faults, `evidence/phase6/`). Its board has no 2.4 GHz front end: the chip tunes
there, but streams the ADC floor. Use it on 5 GHz.
² Same chip setting as on USB 3; the two-path measurements were made on USB 3.
³ 5 MS/s needs a host that takes 40 MB/s of bulk-IN: a 64 KiB bank ships in 1465 µs (p99 1474) of its
1618 µs on a desktop xHCI's USB 2 port, but in 1694–1733 µs on the Cardputer Zero's dwc2, which therefore
streams 2.5 MS/s (5 MS/s gapped). The Receiver measures this when it opens an adapter on USB 2 (a short
gapped run; `RxCaps::min_rate_sel`, `ship_us`), or takes `Receiver::limit_continuous()`. Packing samples on
the chip cannot close that gap: the chip's CPU and its USB DMA cannot use the same ring bank at once
(FINDINGS "One master per ring bank").
⁴ Through `wsdr::Receiver` (`--pid 0x0616`; `src/receiver_mt7922.cpp`) and the Soapy module (`pid=0x0616`): an internal M.2 card in SDR mode
under the separate mt-wifi-sdr kernel module, which takes the host's Wi-Fi and Bluetooth until switched back.
Use mt-wifi-sdr 0228e70 or later: older ones refuse centres between 5850 and 5925 MHz (the MT7921: above 5850), which ends the Receiver with an error, and the MT7922 hears nothing at some centres from 5806 to 5850. Before 9084a3b
a busy host also makes the card lose samples, and the Receiver restarts the stream.
The banks have the 8812BU's layout (chain 0 as path A, chain 1 as path B; where only one chain streams, at 80 and 160 MS/s, `RxSettings::chain`
picks it and it comes as path A; a SoapySDR stream of channel 1 alone does that by itself); the tools that open adapters
directly over USB (`wsdr_probe`, `wsdr_tcp`) do not take it.
⁵ As the MT7922 (`--pid 0x7961`), on 2.4 and 5 GHz, receive only, up to 5945 MHz; mt-wifi-sdr as above; not in a PC that also has an MT7922. Through the Receiver 40 MS/s on both chains and
80 MS/s on one run without a loss, on a Celeron J4125 too. The Soapy module needs more CPU: there its DC removal (on by default) left 37 of 40 MS/s on two
channels and 43 of 80 on one; switched off (`setDCOffsetMode`), 80 MS/s still gave 78. At 40 MS/s strong signals from outside the 40 MHz fold in
(LOG 2026-12-20).

Below 20 MS/s the 8812BU tunes a 10 MHz channel (10 MS/s) or a 5 MHz one (5 and 2.5 MS/s): the channel
width is the anti-alias filter, 4.8 dB lower floor than the 20 MHz channel folded down (FINDINGS
"Narrowband widths"; `RxSettings::narrow = false` for the old 20 MHz channel).

OEM-branded 8812BU: the **TP-Link Archer T3U Plus** (`2357:0138`), **Archer T4U v3** (`2357:0115`, tested in
[kepyur](https://github.com/gilankpam/kepyur)) and **Archer T3U** (`2357:012d`, reported working in [#23](https://github.com/snokvist/wifi-sdr/issues/23): 2.5 MS/s on
USB 2 and 40 MS/s continuous on USB 3, Intel Alder Lake xHCI) are RTL8812BUs under TP-Link's vendor id and work as the
8812BU rows above. Select them as `--pid 0xb812` (the
alias table in `src/session.h`), not by the id that `lsusb` shows; each needs its own line in `tools/70-wsdr.rules`.

Not supported: the **RTL8812AU** (`0bda:8812`, RTL8812A, Jaguar1) and the RTL8821AU have no LA block
(`0x7c0` never latches the arm bits; devourer reports `no_la_block`, `external/devourer/docs/la-capture.md`),
and their on-chip CPU is not the MIPS core the streamer is written for. They still work under devourer as
packet receivers or as a `txdemo` test source. Of the Jaguar1 parts only the RTL8814AU has an LA block
(64 KB TXFF window); it is not ported. The MT7612U has no raw-IQ path either (`notes/mt7612u-sdr.md`).

- **Continuous** means every sample with zero faults over 60 s runs. A separate offline check
  (`tools/stream_check.py`) confirms this: beacons sit on the 102.4 ms grid, with no slips or duplicate
  banks.
- **Gapped** means each 8192-sample bank is a complete capture, with ~1.5 ms gaps between banks. FFT
  within a bank for wide-span spectrum and waterfall views. Do not use it for continuous recording.
- **Bandwidth:** ~18.4 MHz (−3 dB) at 20 MHz channel width. At 40 MS/s the radio switches to 40 MHz
  width (on the 8822B, also the vendor BW40 RX DFIR), so the full ±20 MHz is real. The 8822B at 20 MS/s
  also tunes a 40 MHz channel but keeps the BW20 DFIR (±10 MHz): at 20 MHz width its OFDM CCA/AGC froze
  the capture in 120-sample runs (~7000/s with a strong analog FPV signal). At the ends of 5 GHz (where
  a 40 MHz centre would leave the frequency at fs/2) it stays at 20 MHz. On the 8822B, 80 MS/s
  (~77 MHz) exceeds the ~391 MB/s C2H ceiling, so it runs gapped only (below).
- **Gain:** fixed-gain mode with OFDM carrier sense off and IGI pinned gives ~0.95 dB per step over
  ~45 dB on the 8822B and ~1.0 dB per step on the 8822C. Alternatively, the chip's own AGC can run.
  On the 8822B a gain change takes effect while the stream runs (about 6 banks, no restart; each bank
  says the gain it was captured at, `BankMeta::gain_db`, or -1 while a change is part-way through it);
  on the 8822C it restarts the stream (~150 ms).
- **Tuning:** 2.4 GHz ch 1–14 and 5 GHz ch 16–233 on the 5 MHz synthesizer grid, including the ch 65–99
  gap between the UNII-2 groups (see FINDINGS). The residual (≤ 2.5 MHz) is shifted out digitally.
  `RxSettings::max_shift_hz` lets a dragged frequency keep the running centre for longer (the Soapy module
  uses fs / 8) instead of restarting the stream at each 5 MHz step.
- **Two paths on both adapters:** paths A and B come from the same LA word (the 8812BU streams LA
  dma_type 4 for that, at no extra USB cost). B leads A by ~146 ns on the 8812BU and ~370–400 ns on
  the 8812CU, which the stream does not compensate. On the 8812BU the paths are coherent at 40 MS/s,
  at 20 MS/s at 20 MHz width (the 40 MHz width it now uses there: not measured yet), and gapped at 40
  and 80 MS/s; its lower rates select samples without a
  filter, so there A and B are two separate receivers.
- **80 MS/s on the 8812BU, gapped:** ~77 MHz (−6 dB) per bank at 80 MHz width. About a third of the
  time is captured over USB 3 (each 102.4 µs bank, then ~0.2 ms to ship it and re-arm), 6 % over USB 2
  (~1.5 ms). Too fast to stream; for wide spectrum views and
  sweeps (`RxSettings{.rate_sel = 0, .allow_gapped = true}`; `evidence/gapped-80msps.txt`).
- **USB 3 depends on the host port:** one of this host's xHCI controllers (AMD `1022:15b9`) wedges
  large C2H packets. Another (`1022:15c0`) runs flawlessly. The 8812BU comes up at USB 2 after a cold
  plug. `wsdr::request_usb3()` switches it to USB 3, as rtw88 does at probe; `request_usb2()` switches it
  back without a replug (`build/wsdr_usbmode --bus N --port P --to 2|3`).

The Realtek chips have no arbitrary-IQ transmit path (see `notes/tx-feasibility.md`). The MT7922 can send any I/Q, continuously or as
packets with silence between them (`Receiver::tx_start`, and a TX channel in the Soapy module; `tools/soapy_tx.py`): 50 kS/s to 5.85 MS/s.
It needs an mt-wifi-sdr with `MT7921_SDR_TX_START`, whose kernel module allows only 2422, 2437, 2452, 5745, 5765, 5785, 5805 (the default) and 5825 MHz (older ones fewer), from the lowest power (the default) to 9.5 dB above it (measured at 5805 MHz), and only when loaded with `SDR_TX=1 tools/sdr-up.sh`. For approved tests.

## Front ends

- **SoapySDR module `wsdr`**: works with gqrx, SDR++ and GNU Radio, for every receiver above. It uses true
  5 GHz frequencies and outputs CS16 or CF32 at native LA rates with no resampling. It exposes two
  channels (paths A and B).
- **`wsdr_tcp`**: an rtl_tcp server for the 8812BU on USB 2. It resamples to any client rate.
- **In a browser** ([web/](web/README.md)): the Receiver as WebAssembly over WebUSB, with a test page that
  streams and shows a spectrum, in Chrome or Edge with nothing installed. 40 MS/s on USB 3 drops about 0.04 % of the
  banks on Linux.
- **Recorders**: `wsdr_probe stream --out` (8812BU) and `wsdr_cu stream --out` (8812CU) write
  `PREFIX.cs16` (int16 I,Q, 12-bit << 4) plus `PREFIX.json`; `--raw` writes the LA words packed
  losslessly instead (`PREFIX.pk48`, every path, 2.8x smaller on the 8812BU), `--format sigmf` one path
  as SigMF. Both tools write through the library's recorder ("Recording format").
- **`wsdrcore` library / `wsdr::Receiver`** ([src/receiver.h](src/receiver.h)): the app-facing API. It
  opens, tunes, streams, restarts on faults and hands each bank to a sink. A bank the host collected too
  late (a pause) is dropped instead of a restart: `BankMeta::gap` counts the banks missing before a bank, and
  `RxStatus::drops` all of them; `BankMeta::stale` flags a bank the chip sent before the ADC had rewritten it (a host too
  slow to collect it; blank or drop it), counted in `RxStatus::stale` (the Soapy module does not
  mark such banks; a recording does in its bank index); `RxStatus::gave_up` says why a receiver stopped for good. `wsdr::Recorder`
  ([src/recording.h](src/recording.h)) records those banks in any of the formats below from a sink.
  [wsdr-studio](https://github.com/snokvist/wsdr-studio), the desktop app, consumes it as a CMake
  subproject.

## Building

Requirements:
- CMake ≥ 3.21 and a C++20 compiler.
- libusb-1.0 headers.
- `binutils-mipsel-linux-gnu` and `xxd`, which assemble the on-chip programs.
- Optional: `libsoapysdr-dev` for the SoapySDR module.
- Optional: python3 with numpy and matplotlib for `tools/`.

```sh
git submodule update --init external/devourer   # pinned devourer; not --recursive (its submodules are reference trees)
cmake -S . -B build && cmake --build build -j
```

This builds `wsdr_probe`, `wsdr_cu`, `wsdr_tcp`, `wsdr_rxtest`, `wsdr_usbmode`, `wsdr_hop` (sweep-step timing, FINDINGS), `iqdsp_test` and `recording_test`
(offline: every recording format, written and read back). To use a devourer
tree other than the submodule, pass `-DDEVOURER_DIR=/path/to/devourer`.

The SoapySDR module is opt-in, because it rebuilds the core as position-independent code:

```sh
cmake -S . -B build-soapy -DWSDR_SOAPY=ON && cmake --build build-soapy -j --target wsdrSupport
SOAPY_SDR_PLUGIN_PATH=$PWD/build-soapy SoapySDRUtil --find=driver=wsdr
```

## Running

**1. Keep the kernel drivers off the adapters.** rtw88 probes these dongles on every enumeration and
loads its own firmware. The guard adds a temporary modprobe blacklist and unloads the modules. It
lists only the per-chip USB modules, so the host's own Wi-Fi is unaffected:

```sh
sudo tools/rtw88_guard.sh on      # then replug the adapter
sudo tools/rtw88_guard.sh off     # restore the normal drivers when done
```

**2. USB access.** Either run the tools as root, or install the udev rule so that SoapySDR clients
work without root:

```sh
sudo cp tools/70-wsdr.rules /etc/udev/rules.d/ && sudo rm -f /etc/udev/rules.d/99-wsdr.rules && sudo udevadm control --reload   # then replug
```

(`99-wsdr.rules` is the rule's old name: numbered 99 it ran after `73-seat-late.rules`, where `uaccess`
is turned into an ACL, so only `plugdev` members could open the adapters.)

**Busy hosts.** The Receiver's stream thread asks for real-time priority (`SCHED_FIFO` 10, else nice -10). Root
gets it. A program run as a user needs `sudo setcap cap_sys_nice+ep PROGRAM` (for a SoapySDR client, the
client's own binary; not on a filesystem mounted `nosuid`) or an rtprio limit, else it says so once on stderr.
Do not set it on a shared interpreter such as `python3` (every script would get it; a program with a file
capability also ignores `LD_LIBRARY_PATH` / `LD_PRELOAD`): for those, give the user an rtprio limit instead
(`/etc/security/limits.d`, e.g. `@audio - rtprio 20`).
Without it, 40 MS/s on a host with every CPU busy drops some banks (FINDINGS "The stream thread's priority").
On a small board `WSDR_REST_US=1000` lets the receivers sleep 1 ms at a time and take the samples in batches: 2.6 instead of
3.1 of 4 cores on a Celeron J4125 with an 8812BU and an MT7921 at 40 MS/s (with wsdr-studio's spectrum).

**3. Pick a front end.**

```sh
# gqrx via SoapySDR (pid=0xc812 selects the 8812CU, pid=0xa81a the 8812EU, pid=0x0616 the MT7922, pid=0x7961 the MT7921; the 8812BU is the default)
SOAPY_SDR_PLUGIN_PATH=$PWD/build-soapy gqrx          # device string: soapy=0,driver=wsdr
# MT7922 in gqrx: soapy=0,driver=wsdr,pid=0x0616 at 40 or 80 MS/s

# SDR++ via SoapySDR: the official builds leave its SoapySDR module out (upstream calls it deprecated), so build SDR++
# yourself with -DOPT_BUILD_SOAPY_SOURCE=ON, then pick Source "SoapySDR" and the device by name
SOAPY_SDR_PLUGIN_PATH=$PWD/build-soapy sdrpp

# rtl_tcp: rtl_tcp sends frequency as a u32, so use an offset and set gqrx's LNB LO to 5000 MHz
sudo build/wsdr_tcp --pid 0xb812 --freq-offset 5e9   # gqrx device: rtl_tcp=127.0.0.1:1234, tune 5180 MHz

# Record 60 s and check continuity offline
sudo build/wsdr_probe stream --pid 0xb812 --rate 5 --seconds 60 --out captures/s5m
python3 tools/stream_check.py captures/s5m

# 8812BU: both paths at 40 MS/s (written from a separate thread; then the two-path checks)
sudo build/wsdr_probe stream --pid 0xb812 --channel 36 --bw 40 --rate 1 --dfir 40 --dma 4 --path ab --seconds 3 --out captures/ab
python3 tools/bu_twopath.py captures/ab; python3 tools/bu_ab_delay.py captures/ab

# 8812CU (8812EU: --pid 0xa81a): both paths, or gapped 40 MS/s at 40 MHz width
sudo build/wsdr_cu stream --pid 0xc812 --rate 4 --seconds 10 --path ab --out captures/cu
sudo build/wsdr_cu stream --pid 0xc812 --rate 1 --gapped --bw 40 --seconds 5

# Exercise the Receiver API (status JSON once a second; optional retune or sweep)
sudo build/wsdr_rxtest --pid 0xb812 --freq 5190e6 --rate 1 --seconds 10 --retune 5230e6
```

## Recording format

`wsdr_probe stream --out PREFIX` and `wsdr_cu stream --out PREFIX` write through
[src/recording.h](src/recording.h) (`wsdr::RecFile`; `wsdr::Recorder` adds a preallocated ring and a writer
thread, for a stream sink). Choose the format with `--format pk48|u64|cs16|sigmf` (`--raw` = pk48,
`--raw-u64` = u64; cs16 by default):

| Format | Files | Contents |
|---|---|---|
| cs16 | `PREFIX.cs16` (+ `PREFIX-b.cs16`) + `PREFIX.json` | path A (or B with `--path b`; both with `--path ab`): int16 I, Q interleaved, the 12-bit LA value << 4 |
| sigmf | `PREFIX.sigmf-data` + `PREFIX.sigmf-meta` | one path (`--path a` or `b`) as SigMF `ci16_le` (12-bit << 4), for other SDR tools |
| pk48 | `PREFIX.pk48` + `PREFIX.json` | the LA words packed losslessly, every path: 2.8x smaller than the words on the 8812BU (writer 18 % of a core), 2.4x (fixed gain) and 1.7x (AGC) on the 8812CU (`evidence/pk48.txt`) |
| u64 | `PREFIX.u64` + `PREFIX.json` | the LA words as shipped, little-endian u64: path A I/Q [11:0]/[23:12]; path B I/Q [35:24]/[47:36] on the 8812BU (dma 4/5), [55:44]/[43:32] on the 8812CU; 12-bit signed |

`PREFIX.json`: `format`, `layout`, `sample_rate`, `centre_hz`, `chip`, `paths`, `path`, `bank_samples`, `gain`,
`hw`, `recorder`, `datetime`, `banks`, `samples`, `iq_bytes` (the data files' size), `error` if writing failed,
and the tool's keys (`dma`, `channel`, `igi`, `result`; in a SigMF file under `wsdr:extra`). Every file is
written behind (bounded writeback), ends on a whole sample, and is fsynced; the metadata goes through a temp
file and a rename. The tools stream through `wsdr::Recorder`: the stream callback only copies into a 128 MiB
ring. A disk that falls a whole ring behind ends the file at the first lost bank, so a recording never has
a gap (`note` in the metadata).

**Bank index** (`RecOpts::index`; pk48, u64 and cs16): `PREFIX.banks` gets one 32-byte little-endian entry per
bank written, entry *i* for bank *i* of the data file:

| Bytes | Field | |
|---|---|---|
| 0 | u64 `seq` | `BankMeta::seq`: `seq × bank_samples` is the bank's first sample within its stream run |
| 8 | f64 `t_utc` | `BankMeta::t_utc`: when that sample was captured (system clock, s since the Unix epoch) |
| 16 | u32 `gen` | `BankMeta::gen`: the stream run (a restart starts a new one, and `seq` again from 0) |
| 20 | f32 `gain_db` | `BankMeta::gain_db` |
| 24 | u32 flags | bit 0: `BankMeta::stale` |
| 28 | u32 | 0 |

With the index a recording goes on through lost banks and restarts (`Recorder::push(bank, bytes, meta)` from a
Receiver sink): a hole is where `seq` does not follow the entry before by 1, or `gen` changes. `PREFIX.json`
then also has `index` (the entry layout), `t_utc` (the first bank's) and, where the program gives it, `mac`
(the adapter's efuse MAC). `wsdr_rxtest --rec PREFIX [--rec-format pk48|u64|cs16]` records this way.

**Two adapters at once:** one `wsdr_rxtest --rec` per adapter (`--bus`, `--port`), or two Receivers with a
Recorder each in one program. The recordings are tied together by `t_utc` alone: on one host the same
sample's `t_utc` agrees between two 8812BUs to ±26 µs (FINDINGS "Two adapters at once").
`tools/pair_check.py PREFIX_A PREFIX_B` measures that on two cs16 recordings of a channel with traffic,
and the adapters' relative crystal offset.

**pk48** ([src/pk48.h](src/pk48.h)): a 12-byte file header (`PK48`, u16 version 2, u16 word layout, u32
words per bank; version 1 files are layout 0), then per bank a u32 header (bit 31: the bank's words follow
unchanged; bits [30:0]: the payload's bytes) and the payload. The layout lists the word's fields: 0, the
8812BU's four 12-bit samples (a bank with any of bits [63:48] set is stored raw); 1, the 8812CU's four
samples plus its two flag bytes, [31:24] (receive state) and [63:56] (a constant 0x20 tag, more bits under
AGC). A bank that would not pack below its words' size is stored raw too. Each field is cut into blocks of 32 values stored at the bit width of the block's largest: samples
zigzagged, flag bytes XORed with the bank's most common value (one base byte per flag field per bank).
The payload is the base bytes, the widths as nibbles (field-major, low nibble first), then the blocks, LSB
first, 4w bytes each.

`wsdr_probe pack IN.u64 OUT.pk48 [cu]` and `wsdr_probe unpack IN.pk48 OUT.u64` convert between the two (`cu`:
8812CU words).
`tools/pk48.py` reads `.pk48` from Python (`Pk48File(path).words(start, count)`, `iq(words)`), with
`build/libpk48.so` through ctypes (2.2 GB/s of words) or numpy alone (~150 MB/s; both reject a malformed bank);
`python3 tools/pk48.py PREFIX` summarises a recording and `--selftest` checks the round trip.

`--rate N` selects fs = 80 MHz >> N: 5 = 2.5, 4 = 5, 3 = 10, 2 = 20, 1 = 40 and 0 = 80 MS/s (gapped
only). `--channel` is the primary 20 MHz channel, so the centre is ch+2 at 40 MHz width and ch+6 at
80 MHz (from any primary, measured; `Receiver::centre_of_primary`). Each tool's source header documents its subcommands and
options: [src/wsdr_probe.cpp](src/wsdr_probe.cpp), [src/wsdr_cu.cpp](src/wsdr_cu.cpp),
[src/wsdr_tcp.cpp](src/wsdr_tcp.cpp) and [src/soapy/SoapyWsdr.cpp](src/soapy/SoapyWsdr.cpp).

Live views: `tools/cu_live.py` shows the 8812CU's A/B spectrum, waterfall and coherence via SoapySDR.
`tools/soapy_check.py` is a headless check of the Soapy module.

## Using the library

`wsdrcore` builds as a subproject. When wifi-sdr is not the top-level project, the tools, tests and
Soapy module are skipped.

```cmake
add_subdirectory(external/wifi-sdr)
target_link_libraries(myapp PRIVATE wsdrcore iqdsp)
```

```cpp
wsdr::Receiver rx(std::make_shared<Logger>());
rx.open(wsdr::kPid8812bu, {.freq = 5190e6, .rate_sel = 1});   // blocking, ~5 s bring-up
rx.start([](const uint8_t *bank, size_t n, const wsdr::BankMeta &m) {
  // Runs on the libusb event thread: copy and return. Unpack (la_i/la_q), DC-remove and
  // shift by m.shift_hz on your own thread; reset DSP state when m.gen changes. m.gap > 0: that
  // many banks are missing just before this one (the host fell behind); m.seq and m.t_utc skip them.
  // A wsdr::Recorder fed from here: rec.push(bank, n, m.gap) ends the file before a gap.
});
rx.set(new_settings);   // applied between stream runs; a same-step retune does not restart
```

## Experimental: analog video TX

An RTL8812BU can send analog FM video (NTSC, black and white unless `--colour`) as a test source for the
receive side: one adapter transmits a known picture or video, a second one decodes it (for example
wsdr-studio's video tap). The embedded CPU rotates the RF LO-leak IDAC vector at 5 MS/s (single-sideband FM);
frames are uploaded over bulk OUT and copied in during vertical blanking. Expect a recognisable, grainy picture
(258 x 230, 60 fields/s, up to 60 new frames/s; ~92 % of lines locked at 1 m, gain 20); with `--colour`, pale
and textured colour. Analog FPV goggles lock with occasional tears at up to 30 frames/s (more at 60), sharper in
black and white; `--mid-grey` gave a cleaner colour picture in wsdr-studio, but goggles do not lock to it.
Details and measurements: [tx_research/fmvideo/README.md](tx_research/fmvideo/README.md).

**Transmitting needs a licence in many places; you choose the channel, the gain and how long.**

```sh
wsdr_vtx --channel 161 --testcard --seconds 10
ffmpeg -re -i clip.mp4 -vf "fps=30,crop=ih*4/3:ih,scale=258:230" -pix_fmt rgb24 -f rawvideo - |
  wsdr_vtx --channel 161 --raw - --seconds 30
```

In code: `wsdr::VideoTx` (`src/vtx.h`) plays a `VtxField` made by `wsdr::NtscComposer` (`src/ntsc_compose.h`)
on a `Session` opened with `thermal_track = false`, and `frame()` updates the picture. The adapter must be
on USB 3 (`wsdr_usbmode --to 3`).

## Repository map

| Path | Contents |
|---|---|
| `src/` | The host core: `Session` (devourer bring-up), `la88xx` (LA ring), `cpu88xx`/`cpu8822c` (on-chip loaders), `c2h88xx`, `stream88xx`/`stream_cu` (streamers), `receiver`, `usbmode`, `iqdsp`; the experimental video transmitter `vtx` + `ntsc_compose`. Also the CLI tools. |
| `src/fw/` | The on-chip MIPS16e2 programs: marker, C2H bench, LA timing and the streamers, for each chip. |
| `src/soapy/` | The SoapySDR module. |
| `web/` | The web build: Emscripten CMake, libusb's WebUSB backend, `wsdr_web.cpp` and the test page (`web/site/`). |
| `src/mt76sdr/` | MT7612U probe. That chip has no raw-IQ path (`notes/mt7612u-sdr.md`). |
| `tools/` | Analysis and check scripts, the rtw88 guard, the udev rule, and vendor-firmware extraction and RE helpers. |
| `notes/` | Design and research notes: wide tap, 8822C custom code, firmware disassembly, TX feasibility, and more. |
| `evidence/` | Small derived artifacts (JSON, CSV, PNG, logs) behind every claim. Raw captures go to `captures/` (not in git). |
| `external/devourer` | The pinned devourer submodule. |
| `external/libusb` | libusb v1.0.29, for the web build only (its Emscripten backend). |

## Documents

- [FINDINGS.md](FINDINGS.md): the measured facts, including the sample layout, the firmware and CPU,
  the C2H transport, streaming and gapped mode. Start here for "why".
- [REPORT.md](REPORT.md): a phase-by-phase progress report, with reproduction steps and licensing.
- [STATUS.md](STATUS.md) and [HANDOVER.md](HANDOVER.md): the current state, the bench hardware and
  ports, and next steps.
- [LOG.md](LOG.md): the chronology. [NEEDS.md](NEEDS.md): open hardware and decision requests.
- [HUMAN-INVESTIGATION.md](HUMAN-INVESTIGATION.md): a guided map of the workspace.

## Safety

- The tools only receive, except `wsdr_vtx`, the Soapy module's TX channel (`soapy_tx.py`) and the research probe `wsdr_txprobe` (bench rules:
  `lab/`). On-chip code lives in RAM and is gone after a power cycle.
- The tools never write to efuse or flash, and never change the VID/PID. The registers they touch are
  snapshotted and restored.
- If an adapter hangs, a physical replug recovers it.

## License

The code in `src/` and `tools/` is GPL-2.0-only, matching devourer, which it links. Vendor firmware and
driver files are extracted locally into `vendor/` by `tools/extract_vendor_fw.sh` and are never
committed. ac54_sdr has no license, so it served only as documentation of the
technique: no code was copied from it.
