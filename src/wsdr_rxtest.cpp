// SPDX-License-Identifier: GPL-2.0-only
// wsdr_rxtest — hardware check of wsdr::Receiver (the app-facing API):
//   wsdr_rxtest --pid 0xb812|0xc812|0xa81a [--freq 5190e6] [--rate 1] [--seconds 10] [--retune 5230e6] [--gapped]
//               [--sweep 5190e6:5830e6:40e6 --dwell-ms 280]   (--sweep replaces --retune)
//               [--gain DB] [--gain-hop DB:MS]
//   --gain-hop alternates the gain between --gain and DB every MS and prints, per stretch, the quietest
//   bank's rms (path A, every 8th sample): on an 8812BU the level must follow with "restarts" at 0. At the
//   end, per gain BankMeta::gain_db named (and -1: changing), the banks' rms on each path: min/median/p99/max.
//   --gapped allows rates the link cannot stream (RxSettings::allow_gapped), e.g. --rate 0 (80 MS/s).
// Opens the adapter, streams, optionally retunes half-way, and prints status JSON once a second plus a
// summary: banks, restarts, settings generations seen, sink time per bank (must stay tiny: it runs on
// the libusb event thread). --sweep retunes over [first, last] every dwell (the wsdr-studio Spectral Map
// shape) and prints every stream restart with its error.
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
#include "stream88xx.h"
#include "stream_cu.h"

using namespace wsdr;
using clk = std::chrono::steady_clock;

int main(int argc, char **argv) {
  uint16_t pid = 0;
  RxSettings set;
  set.rate_sel = 5;
  double seconds = 10, retune = 0, sw0 = 0, sw1 = 0, swstep = 0;
  int dwell_ms = 280;
  double hop_db = -1;
  int hop_ms = 0;
  int bus = -1;
  std::string port;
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
    else if (k == "--dwell-ms") dwell_ms = std::atoi(v), i++;
    else if (k == "--agc") set.agc = true;
    else if (k == "--gapped") set.allow_gapped = true;
    else if (k == "--bus") bus = std::atoi(v), i++;
    else if (k == "--port") port = v, i++;
    else { std::fprintf(stderr, "unknown arg %s\n", k.c_str()); return 2; }
  }
  if (dwell_ms <= 0) {
    std::fprintf(stderr, "--dwell-ms must be > 0\n");
    return 2;
  }
  if (!pid) {
    std::fprintf(stderr, "usage: wsdr_rxtest --pid 0xb812|0xc812|0xa81a [--freq HZ] [--rate 0..5] [--seconds N] [--gapped]\n"
                         "                   [--depth URBS] [--retune HZ | --sweep FIRST:LAST:STEP [--dwell-ms MS]]\n");
    return 2;
  }
  Receiver rx(std::make_shared<Logger>());
  try {
    rx.open(pid, set, bus, port);
  } catch (const OpenError &e) {
    std::printf("{\"ev\":\"open\",\"ok\":0,\"kind\":%d,\"error\":\"%s\"}\n", static_cast<int>(e.kind), e.what());
    return 3;
  } catch (const std::exception &e) {
    std::printf("{\"ev\":\"open\",\"ok\":0,\"error\":\"%s\"}\n", e.what());
    return 3;
  }
  const RxCaps c = rx.caps();
  std::printf("{\"ev\":\"open\",\"ok\":1,\"chip\":\"%s\",\"cu\":%d,\"superspeed\":%d,\"min_rate_sel\":%d,\"paths\":%d,"
              "\"gain_max\":%.1f}\n", c.chip.c_str(), c.cu, c.superspeed, c.min_rate_sel, c.paths, c.gain_max);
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
  rx.start([&](const uint8_t *bank, size_t n, const BankMeta &m) {
    const auto t = clk::now();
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
    if (m.gen != last_gen.exchange(m.gen))
      gens++;
    banks++;
    const uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(clk::now() - t).count();
    sink_ns += ns;
    if (ns > sink_max_ns)
      sink_max_ns = ns;
  });
  const auto t0 = clk::now();
  bool retuned = false;
  if (swstep > 0) {
    uint64_t steps = 0, restarts = 0;
    auto next = t0;
    double f = sw0;
    while (std::chrono::duration<double>(clk::now() - t0).count() < seconds) {
      if (clk::now() >= next) {
        RxSettings s = rx.settings();
        s.freq = f;
        rx.set(s);
        steps++;
        f = f + swstep > sw1 + 1 ? sw0 : f + swstep;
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
      if (st.state == RxState::Lost || st.state == RxState::Error)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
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
      if (st.state == RxState::Lost || st.state == RxState::Error)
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
    std::printf("{\"ev\":\"status\",\"state\":\"%s\",\"banks\":%llu,\"restarts\":%llu,\"channel\":%d,\"width\":%d,"
                "\"centre\":%.0f,\"fs\":%.0f,\"error\":\"%s\"}\n", rx_state_name(st.state),
                static_cast<unsigned long long>(st.banks), static_cast<unsigned long long>(st.restarts), st.channel,
                st.width, st.centre_hz, st.fs, st.error.c_str());
    std::fflush(stdout);
    if (st.state == RxState::Lost || st.state == RxState::Error)
      break;
  }
  const double el = std::chrono::duration<double>(clk::now() - t0).count();
  rx.stop();
  const RxStatus st = rx.status();
  if (hop_ms) { // the banks of each gain must sit at its level on both paths; -1: a change was under way
    for (const double g : {set.gain_db, hop_db, -1.0}) {
      const double q = g < 0 ? -1 : Receiver::gain_of(Receiver::igi_for(g, c.cu), c.cu); // as BankMeta has it
      std::vector<double> a, b;
      for (const Lvl &l : lvls)
        if (l.gain == q)
          a.push_back(l.a), b.push_back(l.b);
      std::sort(a.begin(), a.end());
      std::sort(b.begin(), b.end());
      const auto pc = [](const std::vector<double> &v, double p) { return v.empty() ? 0 : v[(v.size() - 1) * p]; };
      std::printf("{\"ev\":\"levels\",\"gain\":%.1f,\"banks\":%zu,\"a\":[%.1f,%.1f,%.1f,%.1f],\"b\":[%.1f,%.1f,%.1f,%.1f]}\n",
                  g, a.size(), pc(a, 0), pc(a, .5), pc(a, .99), pc(a, 1), pc(b, 0), pc(b, .5), pc(b, .99), pc(b, 1));
    }
  }
  std::printf("{\"ev\":\"rxtest\",\"banks\":%llu,\"msps\":%.2f,\"gens\":%llu,\"restarts\":%llu,\"rxdma_stalls\":%u,"
              "\"rxdma_pulses\":%llu,\"sink_mean_us\":%.2f,\"sink_max_us\":%.1f,\"state\":\"%s\",\"error\":\"%s\","
              "\"last_fault\":\"%s\"}\n",
              static_cast<unsigned long long>(banks.load()), banks * 8192.0 / el / 1e6,
              static_cast<unsigned long long>(gens.load()), static_cast<unsigned long long>(st.restarts),
              st.rxdma_stalls, static_cast<unsigned long long>(st.rxdma_pulses),
              banks ? sink_ns / 1e3 / banks : 0.0, sink_max_ns / 1e3, rx_state_name(st.state), st.error.c_str(), st.last_fault.c_str());
  rx.close();
  return st.state == RxState::Lost || st.state == RxState::Error ? 1 : 0;
}
