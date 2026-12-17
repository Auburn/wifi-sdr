// SPDX-License-Identifier: GPL-2.0-only
// Scratch: a Soapy-style smooth drag through wsdr::Receiver::set(); measures stream holes and restarts.
// drag BUS PORT AMP_MHZ PERIOD_S SECONDS F0 MAX_SHIFT_MHZ   (then holds 1.5 s at F0 + 3 MHz)
#include "receiver.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
using namespace wsdr;
int main(int argc, char **argv) {
  const int bus = std::atoi(argv[1]);
  const std::string port = argv[2];
  const double amp = std::atof(argv[3]) * 1e6, period = std::atof(argv[4]), secs = std::atof(argv[5]);
  const double f0 = std::atof(argv[6]);
  const double max_shift = std::atof(argv[7]) * 1e6;
  Receiver rx(std::make_shared<Logger>());
  RxSettings s;
  s.freq = f0;
  s.rate_sel = 1;
#ifdef HYST
  s.max_shift_hz = max_shift;
#else
  (void)max_shift;
#endif
  rx.open(0xb812, s, bus, port);
  struct B { double t; uint32_t gen; double centre, shift; };
  std::vector<B> banks;
  banks.reserve(200000);
  std::mutex m;
  rx.start([&](const uint8_t *, size_t, const BankMeta &bm) {
    std::lock_guard<std::mutex> l(m);
    banks.push_back({bm.t_utc, bm.gen, bm.centre_hz, bm.shift_hz});
  });
  std::this_thread::sleep_for(std::chrono::seconds(2)); // settle
  const auto t0 = std::chrono::steady_clock::now();
  size_t first;
  { std::lock_guard<std::mutex> l(m); first = banks.size(); }
  int sets = 0;
  for (;;) {
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (t >= secs) break;
    s.freq = f0 + amp * std::sin(2 * M_PI * t / period);
    rx.set(s);
    sets++;
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  size_t drag_end;
  { std::lock_guard<std::mutex> l(m); drag_end = banks.size(); }
  s.freq = f0 + 3e6;
  rx.set(s);
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  rx.stop();
  std::lock_guard<std::mutex> l(m);
  const double bank_s = 8192.0 / 40e6;
  double holes = 0, longest = 0, maxshift = 0;
  int nhole = 0;
  std::vector<uint32_t> gens;
  B last = banks.back();
  for (size_t i = first; i < drag_end; i++) {
    if (gens.empty() || gens.back() != banks[i].gen) gens.push_back(banks[i].gen);
    maxshift = std::max(maxshift, std::abs(banks[i].shift));
    if (i + 1 < drag_end) {
      const double h = banks[i + 1].t - banks[i].t - bank_s;
      if (h > 50e-6) { holes += h; nhole++; longest = std::max(longest, h); }
    }
  }
  const size_t n = drag_end - first;
  std::printf("{\"amp_mhz\":%.2f,\"period_s\":%.2f,\"wall_s\":%.2f,\"sets\":%d,\"banks\":%zu,\"covered\":%.3f,"
              "\"runs\":%zu,\"holes\":%d,\"hole_s\":%.3f,\"longest_ms\":%.1f,\"max_shift_mhz\":%.2f,"
              "\"hold_centre\":%.1f,\"hold_shift_mhz\":%.2f}\n",
              amp / 1e6, period, wall, sets, n, n * bank_s / wall, gens.size(), nhole, holes, longest * 1e3,
              maxshift / 1e6, last.centre / 1e6, last.shift / 1e6);
  return 0;
}
