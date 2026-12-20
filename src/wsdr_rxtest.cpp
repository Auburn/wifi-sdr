// SPDX-License-Identifier: GPL-2.0-only
// wsdr_rxtest — hardware check of wsdr::Receiver (the app-facing API):
//   wsdr_rxtest --pid 0xb812|0xc812|0xa81a|0x0616|0x7961 [--freq 5190e6] [--rate 1] [--seconds 10] [--retune 5230e6] [--gapped]
//               [--sweep 5190e6:5830e6:40e6 --dwell-ms 280]   (--sweep replaces --retune)
//               [--gain DB] [--gain-hop DB:MS] [--wide20] [--dump FILE]
//   --gain-hop alternates the gain between --gain and DB every MS and prints, per stretch, the quietest
//   bank's rms (path A, every 8th sample): on an 8812BU the level must follow with "restarts" at 0. At the
//   end, per gain BankMeta::gain_db named (and -1: changing), the banks' rms on each path: min/median/p99/max.
//   --grid-ms P (with --sweep): Receiver::sweep on a UTC grid of P ms (SweepGrid; --gap-ms G, default 0)
//   instead of set() per dwell; the summary's "grid" says how late each step's first sample was after its
//   slot started (min/median/max), the time without samples between one step's last sample and the next
//   one's first (dead: tune, restart and the wait for the slot), and the share of the slots listened to. --t0 S: the grid's start
//   (UTC s; default the second after next): two processes given the same one step together.
//   --wide20: the 20 MHz channel below 20 MS/s instead of the narrowband widths (RxSettings::narrow).
//   --dump FILE: path A of the first stream run as int16 I/Q pairs (up to --seconds, at most 60 s, and up to the
//   run's first gap: BankMeta::gap), for a PSD.
//   --rec PREFIX [--rec-format pk48|u64|cs16]: record every bank through wsdr::Recorder with its bank index
//   (PREFIX.banks: seq, gen, t_utc per bank; README "Recording format"), holes and restarts included. Two
//   adapters at once: one process each (--bus/--port), then tools/pair_check.py on the two prefixes.
//   --chain 0|1: the MT7922's or MT7921's chain at 80 and 160 MS/s (RxSettings::chain), as path A.
//   --gapped allows rates the link cannot stream (RxSettings::allow_gapped), e.g. --rate 0 (80 MS/s).
//   --sink-stall MS:EVERY_MS: the sink sleeps MS every EVERY_MS (it runs on the libusb event thread, so the
//   host stops collecting: banks go out late, as on a host that pauses now and then). The summary counts the
//   banks dropped (RxStatus::drops) and the gaps the sink saw (BankMeta::gap; seq and t_utc must step over them).
// Opens the adapter, streams, optionally retunes half-way, and prints status JSON once a second plus a
// summary: banks, restarts, settings generations seen, the capture time stamps (BankMeta::t_utc: largest
// error of consecutive continuous banks against one bank's length (1 + BankMeta::gap of them), and the largest age of a bank's last
// sample at the sink: the host's delay), sink time per bank (must stay tiny: it runs on
// the libusb event thread). --sweep retunes over [first, last] every dwell (the wsdr-studio Spectral Map
// shape) and prints every stream restart with its error. Continuous runs: "holes", the time without samples
// across each run change (a restart, or a settings change), from the capture stamps.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "receiver.h"
#include "recording.h"
#include "stream88xx.h"
#include "stream_cu.h"

using namespace wsdr;
using clk = std::chrono::steady_clock;

int main(int argc, char **argv) {
  uint16_t pid = 0;
  RxSettings set;
  set.rate_sel = 5;
  double seconds = 10, retune = 0, sw0 = 0, sw1 = 0, swstep = 0;
  int dwell_ms = 280, grid_ms = 0;
  double grid_t0 = 0, gap_ms = 0;
  double hop_db = -1;
  int hop_ms = 0;
  double stall_ms = 0, stall_every_ms = 0;
  int bus = -1;
  std::string port;
  std::string dump, rec_prefix;
  RecFormat rec_format = RecFormat::pk48;
  for (int i = 1; i < argc; i++) {
    std::string k = argv[i];
    const char *v = i + 1 < argc ? argv[i + 1] : "0";
    if (k == "--pid") pid = static_cast<uint16_t>(std::strtoul(v, nullptr, 0)), i++;
    else if (k == "--freq") set.freq = std::strtod(v, nullptr), i++;
    else if (k == "--rate") set.rate_sel = std::atoi(v), i++;
    else if (k == "--depth") set.depth = std::atoi(v), i++;
    else if (k == "--seconds") seconds = std::strtod(v, nullptr), i++;
    else if (k == "--retune") retune = std::strtod(v, nullptr), i++;
    else if (k == "--sweep") {
      if (std::sscanf(v, "%lf:%lf:%lf", &sw0, &sw1, &swstep) != 3 || swstep <= 0 || sw1 < sw0) {
        std::fprintf(stderr, "--sweep first:last:step (Hz)\n");
        return 2;
      }
      i++;
    }
    else if (k == "--gain") set.gain_db = std::strtod(v, nullptr), i++;
    else if (k == "--gain-hop") {
      if (std::sscanf(v, "%lf:%d", &hop_db, &hop_ms) != 2 || hop_db < 0 || hop_ms <= 0) {
        std::fprintf(stderr, "--gain-hop DB:MS\n");
        return 2;
      }
      i++;
    }
    else if (k == "--sink-stall") {
      if (std::sscanf(v, "%lf:%lf", &stall_ms, &stall_every_ms) != 2 || stall_ms <= 0 || stall_every_ms <= stall_ms) {
        std::fprintf(stderr, "--sink-stall MS:EVERY_MS (EVERY_MS > MS > 0)\n");
        return 2;
      }
      i++;
    }
    else if (k == "--dwell-ms") dwell_ms = std::atoi(v), i++;
    else if (k == "--grid-ms") grid_ms = std::atoi(v), i++;
    else if (k == "--t0") grid_t0 = std::strtod(v, nullptr), i++;
    else if (k == "--gap-ms") gap_ms = std::strtod(v, nullptr), i++;
    else if (k == "--agc") set.agc = true;
    else if (k == "--chain") set.chain = std::atoi(v), i++;
    else if (k == "--gapped") set.allow_gapped = true;
    else if (k == "--wide20") set.narrow = false;
    else if (k == "--dump") dump = v, i++;
    else if (k == "--rec") rec_prefix = v, i++;
    else if (k == "--rec-format") {
      if (!rec_format_parse(v, rec_format) || rec_format == RecFormat::sigmf) {
        std::fprintf(stderr, "--rec-format pk48|u64|cs16\n");
        return 2;
      }
      i++;
    }
    else if (k == "--bus") bus = std::atoi(v), i++;
    else if (k == "--port") port = v, i++;
    else { std::fprintf(stderr, "unknown arg %s\n", k.c_str()); return 2; }
  }
  if (dwell_ms <= 0) {
    std::fprintf(stderr, "--dwell-ms must be > 0\n");
    return 2;
  }
  if (grid_ms && swstep <= 0) {
    std::fprintf(stderr, "--grid-ms needs --sweep\n");
    return 2;
  }
  if (gap_ms < 0 || (gap_ms > 0 && !grid_ms)) {
    std::fprintf(stderr, "--gap-ms must be >= 0, and needs --grid-ms\n");
    return 2;
  }
  if (grid_ms && grid_ms <= gap_ms + 50) {
    std::fprintf(stderr, "--grid-ms must be > --gap-ms + 50\n");
    return 2;
  }
  if (!pid) {
    std::fprintf(stderr, "usage: wsdr_rxtest --pid 0xb812|0xc812|0xa81a|0x0616|0x7961 [--freq HZ] [--rate -1..5] [--seconds N] [--gapped]\n"
                         "                   [--depth URBS] [--retune HZ | --sweep FIRST:LAST:STEP [--dwell-ms MS | --grid-ms MS]]\n");
    return 2;
  }
  Receiver rx(std::make_shared<Logger>());
  try {
    rx.open(pid, set, bus, port);
    set.rate_sel = rx.settings().rate_sel; // (as the adapter takes it)
  } catch (const OpenError &e) {
    std::printf("{\"ev\":\"open\",\"ok\":0,\"kind\":%d,\"error\":\"%s\"}\n", static_cast<int>(e.kind), e.what());
    return 3;
  } catch (const std::exception &e) {
    std::printf("{\"ev\":\"open\",\"ok\":0,\"error\":\"%s\"}\n", e.what());
    return 3;
  }
  const RxCaps c = rx.caps();
  std::printf("{\"ev\":\"open\",\"ok\":1,\"chip\":\"%s\",\"mac\":\"%s\",\"cu\":%d,\"superspeed\":%d,\"min_rate_sel\":%d,\"ship_us\":%.1f,\"paths\":%d,"
              "\"gain_max\":%.1f}\n", c.chip.c_str(), c.mac.c_str(), c.cu, c.superspeed, c.min_rate_sel, c.ship_us, c.paths, c.gain_max);
  std::atomic<uint64_t> banks{0}, gens{0}, sink_ns{0}, sink_max_ns{0};
  std::atomic<uint32_t> last_gen{0};
  std::atomic<uint64_t> quiet{UINT64_MAX}; // smallest bank energy since the last gain change
  // --gain-hop: every bank's rms per path, by the gain BankMeta says it has (sink thread only until stop())
  struct Lvl {
    double gain, a, b;
  };
  std::vector<Lvl> lvls;
  if (hop_ms)
    lvls.reserve(static_cast<size_t>(seconds * Receiver::rate_of(set.rate_sel) / 8192) + 1024);
  static uint8_t copy[65536];
  constexpr double kBank = Stream8822b::kBankSamples;
  // capture stamps (sink thread only until stop())
  double stamp_prev = 0, stamp_err_max = 0, stamp_age_max = 0, stamp_utc_first = 0;
  uint32_t stamp_gen = 0;
  // BankMeta::gap: banks missing, the banks that had some before them, and banks whose seq did not follow the
  // run's previous one by 1 + gap (must stay 0)
  uint64_t gap_banks = 0, gap_events = 0, seq_bad = 0, seq_prev = 0, stale_seen = 0;
  std::vector<double> holes; // continuous runs: from one run's last sample to the next run's first (a restart's hole)
  double prev_bank_s = 0; // the previous bank's length, mode and sweep step (sink thread only)
  bool prev_gapped = false;
  int prev_step = -1;
  holes.reserve(4096);
  auto stall_next = clk::now() + std::chrono::duration_cast<clk::duration>(std::chrono::duration<double>(stall_every_ms / 1e3));
  uint64_t stalls = 0;
  // --grid-ms: per step, the first sample's lateness after its slot's start and the time from its first
  // sample to its last (sink thread only until stop()). A step is a (pass, step): a fault restart inside
  // a slot does not start another.
  std::vector<double> centres;
  for (double f = sw0; swstep > 0 && f <= sw1 + 1; f += swstep)
    centres.push_back(f);
  const SweepGrid grid{grid_t0 > 0 ? grid_t0 : SweepGrid::default_t0(), grid_ms / 1e3};
  std::vector<double> late, listened, dead;
  late.reserve(static_cast<size_t>(grid_ms ? seconds * 1e3 / grid_ms : 0) + 16);
  listened.reserve(late.capacity());
  dead.reserve(late.capacity());
  double step_first = 0, step_last = 0;
  int64_t step_key = -1;
  const auto end_step = [&] {
    if (step_first > 0)
      listened.push_back((step_last - step_first) / grid.period_s);
  };
  std::vector<int16_t> iq; // --dump: the first run's path A (the sink thread fills it, until it is full)
  uint32_t dump_gen = 0;
  BankMeta dump_meta; // the dumped run's own centre and rate (a retune or sweep moves the receiver on)
  if (!dump.empty()) // (at most 60 s of it)
    iq.reserve(static_cast<size_t>(std::min(seconds, 60.0) * Receiver::rate_of(set.rate_sel)) * 2);
  Recorder rec;
  BankMeta rec_meta; // the last bank recorded (sink thread until stop())
  if (!rec_prefix.empty()) {
    RecOpts ro;
    ro.format = rec_format;
    ro.prefix = rec_prefix;
    ro.cu = c.cu;
    ro.paths = c.paths;
    ro.fs = Receiver::rate_of(set.rate_sel);
    ro.centre_hz = set.freq;
    ro.gain = set.agc ? "AGC" : std::to_string(static_cast<int>(set.gain_db)) + " dB";
    ro.hw = c.chip;
    ro.recorder = "wsdr_rxtest";
    ro.mac = c.mac;
    ro.index = true;
    try {
      rec.start(ro);
    } catch (const std::exception &e) {
      std::fprintf(stderr, "%s\n", e.what());
      return 3;
    }
  }
  rx.start([&](const uint8_t *bank, size_t n, const BankMeta &m) {
    const auto t = clk::now();
    if (!rec_prefix.empty() && rec.push(bank, n, m))
      rec_meta = m;
    std::memcpy(copy, bank, n); // what a real consumer does: copy, nothing else
    if (hop_ms) {
      uint64_t e = 0, eb = 0;
      for (size_t i = 0; i < n; i += 64) {
        uint64_t w;
        std::memcpy(&w, bank + i, 8);
        const int bi = path_b_i(w, m.cu), bq = path_b_q(w, m.cu);
        e += static_cast<uint64_t>(la_i(w) * la_i(w) + la_q(w) * la_q(w));
        eb += static_cast<uint64_t>(bi * bi + bq * bq);
      }
      if (e < quiet)
        quiet = e;
      if (lvls.size() < lvls.capacity())
        lvls.push_back({m.gain_db, std::sqrt(e / 1024.0), std::sqrt(eb / 1024.0)});
    }
    const double bank_s = kBank / m.fs;
    if (!m.gapped && m.gen == stamp_gen && stamp_prev > 0)
      stamp_err_max = std::max(stamp_err_max, std::abs(m.t_utc - stamp_prev - (1.0 + m.gap) * bank_s));
    if (m.gen == stamp_gen && stamp_prev > 0 && m.seq != seq_prev + 1 + m.gap)
      seq_bad++;
    if (m.gen != stamp_gen && stamp_prev > 0 && !m.gapped && m.step < 0 && !prev_gapped && prev_step < 0 &&
        holes.size() < holes.capacity())
      holes.push_back(m.t_utc - (stamp_prev + prev_bank_s)); // (the previous run's own bank length)
    prev_bank_s = bank_s;
    prev_gapped = m.gapped;
    prev_step = m.step;
    seq_prev = m.seq;
    gap_banks += m.gap;
    stale_seen += m.stale;
    gap_events += m.gap > 0;

    stamp_age_max = std::max(stamp_age_max, utc_now() - (m.t_utc + bank_s));
    if (!stamp_utc_first)
      stamp_utc_first = m.t_utc;
    stamp_prev = m.t_utc;
    if (grid_ms > 0 && m.step >= 0) {
      const int64_t key = static_cast<int64_t>(m.pass) << 16 | m.step;
      if (key != step_key) {
        end_step();
        if (step_last > 0)
          dead.push_back(m.t_utc - step_last);
        late.push_back(std::fmod(m.t_utc - grid.t0_utc, grid.period_s)); // after the start of the slot it is in
        step_first = m.t_utc;
        step_key = key;
      }
      step_last = m.t_utc + bank_s;
    }
    stamp_gen = m.gen;
    if (dump_gen == m.gen && m.gap) // the run lost banks: the dump (one contiguous stretch) ends before them
      dump_gen = UINT32_MAX;
    if (!dump.empty() && (dump_gen == 0 || dump_gen == m.gen) && iq.size() + n / 4 <= iq.capacity()) {
      if (dump_gen == 0)
        dump_meta = m;
      dump_gen = m.gen;
      for (size_t i = 0; i < n; i += 8) {
        uint64_t w;
        std::memcpy(&w, bank + i, 8);
        iq.push_back(static_cast<int16_t>(la_i(w)));
        iq.push_back(static_cast<int16_t>(la_q(w)));
      }
    }
    if (m.gen != last_gen.exchange(m.gen))
      gens++;
    banks++;
    const uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now() - t).count();
    sink_ns += ns;
    if (ns > sink_max_ns)
      sink_max_ns = ns;
    if (stall_ms > 0 && t >= stall_next) { // --sink-stall: after the sink's own time is taken
      std::this_thread::sleep_for(std::chrono::duration<double>(stall_ms / 1e3));
      stall_next = clk::now() + std::chrono::duration_cast<clk::duration>(std::chrono::duration<double>(stall_every_ms / 1e3));
      stalls++;
    }
  });
  const auto t0 = clk::now();
  bool retuned = false;
  if (swstep > 0) {
    // --grid-ms: the receiver steps itself on the grid; else a set() per dwell, as the Spectral Map does
    if (grid_ms > 0)
      rx.sweep(centres, 0, gap_ms / 1e3, grid);
    uint64_t steps = 0, restarts = 0;
    auto next = t0;
    size_t k = 0;
    while (std::chrono::duration<double>(clk::now() - t0).count() < seconds) {
      if (!grid_ms && clk::now() >= next) {
        RxSettings s = rx.settings();
        s.freq = centres[k];
        rx.set(s);
        steps++;
        k = (k + 1) % centres.size();
        next = std::max(next + std::chrono::milliseconds(dwell_ms), clk::now()); // no catch-up burst
      }
      const RxStatus st = rx.status();
      if (st.restarts != restarts) {
        restarts = st.restarts;
        std::printf("{\"ev\":\"restart\",\"t\":%.3f,\"n\":%llu,\"channel\":%d,\"error\":\"%s\"}\n",
                    std::chrono::duration<double>(clk::now() - t0).count(), static_cast<unsigned long long>(restarts),
                    st.channel, st.error.c_str());
        std::fflush(stdout);
      }
      if (!st.running && (st.state == RxState::Lost || st.state == RxState::Error)) // (running: a sweep step out of reach)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!grid_ms)
      std::printf("{\"ev\":\"sweep\",\"steps\":%llu}\n", static_cast<unsigned long long>(steps));
  }
  if (hop_ms) {
    const double base_db = set.gain_db;
    for (int k = 0; std::chrono::duration<double>(clk::now() - t0).count() < seconds; k++) {
      std::this_thread::sleep_for(std::chrono::milliseconds(hop_ms));
      const RxStatus st = rx.status();
      RxSettings s = rx.settings();
      // (the stretch's first ~6 banks are still at the gain before)
      std::printf("{\"ev\":\"gain\",\"t\":%.3f,\"gain\":%.1f,\"quiet_rms\":%.1f,\"restarts\":%llu,\"gen\":%u}\n",
                  std::chrono::duration<double>(clk::now() - t0).count(), s.gain_db,
                  std::sqrt(quiet.exchange(UINT64_MAX) / 1024.0), static_cast<unsigned long long>(st.restarts), st.gen);
      if (!st.running && (st.state == RxState::Lost || st.state == RxState::Error)) // (running: a sweep step out of reach)
        break;
      s.gain_db = k % 2 ? base_db : hop_db;
      rx.set(s);
      // the change (6 banks) and the banks on their way, before the next stretch is measured
      std::this_thread::sleep_for(std::chrono::microseconds(5000 + static_cast<long>(10 * 8192e6 / Receiver::rate_of(s.rate_sel))));
      quiet = UINT64_MAX;
    }
  }
  while (!hop_ms && swstep <= 0 && std::chrono::duration<double>(clk::now() - t0).count() < seconds) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    if (retune > 0 && !retuned && std::chrono::duration<double>(clk::now() - t0).count() >= seconds / 2) {
      RxSettings s = rx.settings();
      s.freq = retune;
      rx.set(s);
      retuned = true;
    }
    const RxStatus st = rx.status();
    std::printf("{\"ev\":\"status\",\"state\":\"%s\",\"banks\":%llu,\"restarts\":%llu,\"drops\":%llu,\"stale\":%llu,\"channel\":%d,\"width\":%d,"
                "\"centre\":%.0f,\"fs\":%.0f,\"gapped\":%d,\"ship_max_us\":%.1f,\"error\":\"%s\"}\n", rx_state_name(st.state),
                static_cast<unsigned long long>(st.banks), static_cast<unsigned long long>(st.restarts),
                static_cast<unsigned long long>(st.drops), static_cast<unsigned long long>(st.stale), st.channel,
                st.width, st.centre_hz, st.fs, st.gapped ? 1 : 0, st.ship_max_us, st.error.c_str());
    std::fflush(stdout);
    if (st.state == RxState::Lost || st.state == RxState::Error)
      break;
  }
  const double el = std::chrono::duration<double>(clk::now() - t0).count();
  rx.stop();
  if (!rec_prefix.empty()) {
    char x[160];
    std::snprintf(x, sizeof x, "\"hw_centre_hz\":%.0f,\"shift_hz\":%.0f,\"restarts\":%llu,\"chain\":%d", rec_meta.centre_hz, rec_meta.shift_hz,
                  static_cast<unsigned long long>(rx.status().restarts), rec_meta.chain); // (chain: what path A holds)
    const bool ok = rec.stop(x);
    const RecInfo ri = rec.info();
    std::printf("{\"ev\":\"rec\",\"ok\":%d,\"file\":\"%s\",\"samples\":%llu,\"dropped\":%llu,\"error\":\"%s\"}\n", ok, ri.path.c_str(),
                static_cast<unsigned long long>(ri.samples), static_cast<unsigned long long>(ri.dropped), ri.error.c_str());
  }
  if (!dump.empty()) {
    FILE *f = std::fopen(dump.c_str(), "wb");
    if (!f || std::fwrite(iq.data(), 2, iq.size(), f) != iq.size())
      std::fprintf(stderr, "cannot write %s\n", dump.c_str());
    if (f)
      std::fclose(f);
    std::printf("{\"ev\":\"dump\",\"file\":\"%s\",\"samples\":%zu,\"fs\":%.0f,\"centre\":%.0f}\n", dump.c_str(),
                iq.size() / 2, dump_meta.fs, dump_meta.centre_hz);
  }
  const RxStatus st = rx.status();
  // percentile p of a sorted list
  const auto pc = [](const std::vector<double> &v, double p) { return v.empty() ? 0 : v[(v.size() - 1) * p]; };
  if (grid_ms > 0) { // (the last step may have been cut short by the stop: left out)
    std::sort(late.begin(), late.end());
    std::sort(dead.begin(), dead.end());
    double sum = 0;
    for (const double l : listened)
      sum += l;
    std::printf("{\"ev\":\"grid\",\"period_ms\":%d,\"steps\":%zu,\"late_min_ms\":%.2f,\"late_med_ms\":%.2f,"
                "\"late_max_ms\":%.2f,\"dead_med_ms\":%.2f,\"dead_p95_ms\":%.2f,\"listened\":%.3f}\n",
                grid_ms, late.size(), pc(late, 0) * 1e3, pc(late, .5) * 1e3, pc(late, 1) * 1e3, pc(dead, .5) * 1e3,
                pc(dead, .95) * 1e3,
                listened.empty() ? 0 : sum / listened.size());
  }
  if (hop_ms) { // the banks of each gain must sit at its level on both paths; -1: a change was under way
    for (const double g : {set.gain_db, hop_db, -1.0}) {
      RxSettings gs = rx.settings();
      gs.gain_db = g;
      gs.agc = false;
      const double q = g < 0 ? -1 : rx.applied_gain_db(gs); // as BankMeta has it (on either kind of adapter)
      std::vector<double> a, b;
      for (const Lvl &l : lvls)
        if (l.gain == q)
          a.push_back(l.a), b.push_back(l.b);
      std::sort(a.begin(), a.end());
      std::sort(b.begin(), b.end());
      std::printf("{\"ev\":\"levels\",\"gain\":%.1f,\"banks\":%zu,\"a\":[%.1f,%.1f,%.1f,%.1f],\"b\":[%.1f,%.1f,%.1f,%.1f]}\n",
                  g, a.size(), pc(a, 0), pc(a, .5), pc(a, .99), pc(a, 1), pc(b, 0), pc(b, .5), pc(b, .99), pc(b, 1));
    }
  }
  if (!holes.empty()) { // (pc() sorts nothing: sort first)
    std::sort(holes.begin(), holes.end());
    std::printf("{\"ev\":\"holes\",\"n\":%zu,\"min_ms\":%.2f,\"med_ms\":%.2f,\"p95_ms\":%.2f,\"max_ms\":%.2f}\n", holes.size(),
                pc(holes, 0) * 1e3, pc(holes, .5) * 1e3, pc(holes, .95) * 1e3, pc(holes, 1) * 1e3);
  }
  std::printf("{\"ev\":\"rxtest\",\"banks\":%llu,\"msps\":%.2f,\"gens\":%llu,\"restarts\":%llu,\"drops\":%llu,\"gap_banks\":%llu,"
              "\"gap_events\":%llu,\"seq_bad\":%llu,\"stale\":%llu,\"stale_seen\":%llu,\"stalls\":%llu,\"rxdma_stalls\":%u,\"rxdma_pulses\":%llu,\"gain_retries\":%u,\"sink_mean_us\":%.2f,"
              "\"sink_max_us\":%.1f,\"stamp_err_max_us\":%.1f,\"stamp_age_max_us\":%.1f,\"t_utc_first\":%.6f,\"state\":\"%s\",\"gave_up\":\"%s\",\"error\":\"%s\",\"last_fault\":\"%s\"}\n",
              static_cast<unsigned long long>(banks.load()), banks * kBank / el / 1e6,
              static_cast<unsigned long long>(gens.load()), static_cast<unsigned long long>(st.restarts),
              static_cast<unsigned long long>(st.drops), static_cast<unsigned long long>(gap_banks),
              static_cast<unsigned long long>(gap_events), static_cast<unsigned long long>(seq_bad),
              static_cast<unsigned long long>(st.stale), static_cast<unsigned long long>(stale_seen),
              static_cast<unsigned long long>(stalls), st.rxdma_stalls, static_cast<unsigned long long>(st.rxdma_pulses),
              st.gain_retries,
              banks ? sink_ns / 1e3 / banks : 0.0, sink_max_ns / 1e3, stamp_err_max * 1e6, stamp_age_max * 1e6, stamp_utc_first, rx_state_name(st.state), rx_gave_up_name(st.gave_up), st.error.c_str(), st.last_fault.c_str());
  rx.close();
  return st.state == RxState::Lost || st.state == RxState::Error ? 1 : 0;
}
