// SPDX-License-Identifier: GPL-2.0-only
// Offline checks of src/recording.h (no adapter): every format, both chips' words, read back and compared
// with what went in; the Recorder's ring and its accounting. Exit 0 = all pass.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "mt_chip.h"
#include "pk48.h"
#include "receiver.h"
#include "recording.h"
#include "stream88xx.h"
#include "stream_cu.h"

using namespace wsdr;
namespace fs = std::filesystem;

namespace {

int fails = 0;
void check(const char *name, bool ok, const std::string &detail = "") {
  std::printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", name, detail.empty() ? "" : ": ", detail.c_str());
  fails += !ok;
}

constexpr size_t kN = 8192;

// Banks of noise-like samples; RTL8822C words also carry the 0x20 tag and some receive-state flags.
std::vector<uint64_t> banks(size_t nb, bool cu, uint32_t seed) {
  std::vector<uint64_t> w(nb * kN);
  uint32_t r = seed;
  auto s12 = [&](int amp) {
    r = r * 1664525u + 1013904223u;
    return static_cast<uint64_t>(static_cast<int>((r >> 8) % (2 * amp + 1)) - amp) & 0xFFF;
  };
  for (size_t i = 0; i < w.size(); i++) {
    const int amp = i % 5000 < 300 ? 2047 : 40; // a strong "frame" now and then
    if (cu)
      w[i] = s12(amp) | s12(amp) << 12 | s12(amp) << 32 | s12(amp) << 44 | uint64_t(0x20) << 56 |
             (amp > 40 ? uint64_t(0x83) << 24 | uint64_t(0xC0) << 56 : 0);
    else
      w[i] = s12(amp) | s12(amp) << 12 | s12(amp) << 24 | s12(amp) << 36;
  }
  return w;
}

std::string slurp(const std::string &p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

RecOpts opts(const std::string &prefix, RecFormat f, bool cu, RecPath path = RecPath::a) {
  RecOpts o;
  o.format = f;
  o.prefix = prefix;
  o.path = path;
  o.cu = cu;
  o.paths = 2;
  o.fs = 40e6;
  o.centre_hz = 5190e6;
  o.gain = "30 dB";
  o.hw = cu ? "RTL8822C \"test\"" : "RTL8822B";
  o.recorder = "recording_test";
  return o;
}

// The words back from a .pk48 / .u64 file.
std::vector<uint64_t> words_of(const std::string &path, RecFormat f) {
  const std::string d = slurp(path);
  std::vector<uint64_t> w;
  if (f == RecFormat::u64) {
    w.resize(d.size() / 8);
    std::memcpy(w.data(), d.data(), w.size() * 8);
    return w;
  }
  uint16_t layout = 0;
  const auto *p = reinterpret_cast<const uint8_t *>(d.data());
  const uint32_t n = pk48::read_file_header(p, d.size(), &layout);
  for (size_t o = pk48::kFileHeader; n && o < d.size();) {
    w.resize(w.size() + n);
    const size_t m = pk48::decode(p + o, d.size() - o, n, reinterpret_cast<uint8_t *>(w.data() + w.size() - n), layout);
    if (!m)
      return {};
    o += m;
  }
  return w;
}

void test_files(const fs::path &dir, bool cu) {
  const char *chip = cu ? "RTL8822C" : "RTL8822B";
  std::vector<uint64_t> w = banks(5, cu, cu ? 7 : 3);
  uint32_t r = 5;
  for (size_t i = 0; i < kN; i++) { // bank 3: words unlike the layout (they cannot pack: stored raw)
    r = r * 1664525u + 1013904223u;
    w[3 * kN + i] = uint64_t(r) << 32 ^ r * 2654435761u;
  }
  for (RecFormat f : {RecFormat::pk48, RecFormat::u64, RecFormat::cs16, RecFormat::sigmf}) {
    const RecPath path = f == RecFormat::cs16 ? RecPath::ab : f == RecFormat::sigmf ? RecPath::b : RecPath::a;
    const std::string prefix = (dir / (std::string(chip) + "-" + rec_format_name(f))).string();
    RecFile r;
    r.open(opts(prefix, f, cu, path));
    for (size_t b = 0; b < 5; b++)
      r.write(reinterpret_cast<const uint8_t *>(w.data() + b * kN));
    const bool closed = r.close("\"extra\":1");
    std::string name = std::string(chip) + " " + rec_format_name(f);
    if (f == RecFormat::pk48 || f == RecFormat::u64) {
      const std::vector<uint64_t> back = words_of(r.data_path(), f);
      const std::string meta = slurp(prefix + ".json");
      check(name.c_str(), closed && back == w && meta.find("\"banks\":5") != std::string::npos &&
                              meta.find("\"extra\":1}") != std::string::npos && meta.find(chip) != std::string::npos,
            std::to_string(r.bytes()) + " bytes, " + std::to_string(8.0 * w.size() / r.bytes()).substr(0, 4) + "x");
    } else { // one path per file as int16 I,Q << 4
      bool same = true;
      for (int pf = 0; pf < (f == RecFormat::cs16 ? 2 : 1); pf++) {
        const std::string d = slurp(f == RecFormat::sigmf ? prefix + ".sigmf-data" : pf ? prefix + "-b.cs16" : prefix + ".cs16");
        const bool b = f == RecFormat::sigmf || pf == 1;
        same = same && d.size() == 4 * w.size();
        for (size_t i = 0; same && i < w.size(); i++) {
          int16_t iq[2];
          std::memcpy(iq, d.data() + 4 * i, 4);
          same = iq[0] == (b ? path_b_i(w[i], cu) : la_i(w[i])) * 16 && iq[1] == (b ? path_b_q(w[i], cu) : la_q(w[i])) * 16;
        }
      }
      const std::string meta = slurp(prefix + (f == RecFormat::sigmf ? ".sigmf-meta" : ".json"));
      const bool escaped = !cu || meta.find("RTL8822C \\\"test\\\"") != std::string::npos; // (the hw string, JSON-escaped)
      check(name.c_str(), closed && same && escaped && meta.find("samples\":40960") != std::string::npos &&
                              meta.find("\"extra\":1") != std::string::npos);
    }
  }
}

void test_recorder(const fs::path &dir) {
  const std::vector<uint64_t> w = banks(40, false, 11);
  const auto bank = [&](size_t b) { return reinterpret_cast<const uint8_t *>(w.data() + b * kN); };
  Recorder rec(8);
  std::string path = rec.start(opts((dir / "async").string(), RecFormat::pk48, false));
  bool pushed = true;
  for (size_t b = 0; b < 40; b++) {
    while (rec.queued() == 8) // (a full ring would end the file: wait for room)
      std::this_thread::yield();
    pushed = pushed && rec.push(bank(b), 8 * kN);
  }
  check("Recorder: wrong-size bank refused, not counted", !rec.push(bank(0), 100) && !rec.dropped());
  check("Recorder: stop", rec.stop());
  RecInfo ri = rec.info();
  check("Recorder: 40 banks through an 8-bank ring",
        pushed && words_of(path, RecFormat::pk48) == w && ri.samples == 40 * kN && !ri.active && ri.error.empty() && !ri.dropped);
  check("Recorder: push after stop refused", !rec.push(bank(0), 8 * kN));
  // overflow: the first lost bank ends the file there (no gap); every later push is dropped and counted
  path = rec.start(opts((dir / "full").string(), RecFormat::pk48, false));
  size_t accepted = 0;
  for (size_t b = 0; b < 40; b++)
    accepted += rec.push(bank(b), 8 * kN);
  rec.stop();
  ri = rec.info();
  const std::vector<uint64_t> back = words_of(path, RecFormat::pk48);
  check("Recorder: overflow ends the file at the first lost bank", // (40 pushes overran 8 banks in every run)
        back.size() == accepted * kN && std::equal(back.begin(), back.end(), w.begin()) &&
            ri.dropped == 40 - accepted && ri.error.empty() &&
            (accepted == 40 || slurp((dir / "full.json").string()).find("first lost bank") != std::string::npos),
        std::to_string(accepted) + " banks in the file");
  // a gap in the stream (BankMeta::gap): the file ends before it, the gap's banks and every later push counted
  path = rec.start(opts((dir / "gap").string(), RecFormat::pk48, false));
  bool before = true;
  for (size_t b = 0; b < 5; b++) {
    while (rec.queued() == 8)
      std::this_thread::yield();
    before = before && rec.push(bank(b), 8 * kN);
  }
  const bool at_gap = rec.push(bank(8), 8 * kN, 3), after = rec.push(bank(9), 8 * kN);
  rec.stop();
  ri = rec.info();
  const std::vector<uint64_t> gw = words_of(path, RecFormat::pk48);
  check("Recorder: a stream gap ends the file before it",
        before && !at_gap && !after && gw.size() == 5 * kN && std::equal(gw.begin(), gw.end(), w.begin()) &&
            ri.dropped == 3 + 2 && slurp((dir / "gap.json").string()).find("before the gap") != std::string::npos);
  // with the bank index (RecOpts::index): a gap and a restart do not end the file; the index has an entry per
  // bank written, and the hole shows in seq
  RecOpts io = opts((dir / "idx").string(), RecFormat::u64, false);
  io.index = true;
  io.mac = "00:11:22:33:44:55";
  path = rec.start(io);
  bool all = true;
  std::vector<uint64_t> want;
  for (size_t b = 0; b < 12; b++) {
    while (rec.queued() == 8)
      std::this_thread::yield();
    BankMeta m;
    m.gap = b == 5 ? 3 : 0;                 // three banks lost before bank 5
    m.gen = b < 9 ? 1 : 2;                  // a restart before bank 9
    m.seq = b < 9 ? b + (b >= 5 ? 3 : 0) : b - 9;
    m.t_utc = 1000.0 + static_cast<double>(b);
    m.gain_db = 30;
    m.stale = b == 7;
    all = all && rec.push(bank(b), 8 * kN, m);
    want.insert(want.end(), w.begin() + b * kN, w.begin() + (b + 1) * kN);
  }
  rec.stop();
  ri = rec.info();
  const std::string ix = slurp((dir / "idx.banks").string()), ij = slurp((dir / "idx.json").string());
  std::vector<RecBank> e(ix.size() / sizeof(RecBank));
  std::memcpy(e.data(), ix.data(), e.size() * sizeof(RecBank));
  check("Recorder: with the index a gap and a restart stay in the file",
        all && words_of(path, RecFormat::u64) == want && ri.dropped == 3 && ix.size() == 12 * sizeof(RecBank) &&
            e[4].seq == 4 && e[5].seq == 8 && e[8].gen == 1 && e[9].gen == 2 && e[9].seq == 0 && e[7].flags == 1 &&
            e[6].flags == 0 && e[11].t_utc == 1011.0 && e[0].gain_db == 30 &&
            ij.find("\"t_utc\":1000.000000") != std::string::npos && ij.find("\"mac\":\"00:11:22:33:44:55\"") != std::string::npos &&
            ij.find("\"note\"") == std::string::npos);
  io.format = RecFormat::sigmf;
  bool refused = false;
  try {
    rec.start(io);
  } catch (const std::runtime_error &) {
    refused = true;
  }
  check("Recorder: the index is refused with sigmf", refused && !fs::exists(dir / "idx.sigmf-data"));
  // exclusive: a second recording at the same prefix fails with EEXIST and leaves the first intact
  RecOpts o = opts((dir / "async").string(), RecFormat::pk48, false);
  o.exclusive = true;
  bool eexist = false;
  try {
    rec.start(o);
  } catch (const std::system_error &e) {
    eexist = e.code() == std::errc::file_exists;
  }
  check("exclusive start refuses an existing file", eexist && words_of((dir / "async.pk48").string(), RecFormat::pk48) == w);
  // a failed open leaves nothing: cs16 A+B with only PREFIX-b.cs16 in the way
  const fs::path pre = dir / "clash";
  std::ofstream(pre.string() + "-b.cs16") << "x";
  o = opts(pre.string(), RecFormat::cs16, false, RecPath::ab);
  o.paths = 2;
  o.exclusive = true;
  RecFile f;
  eexist = false;
  try {
    f.open(o);
  } catch (const std::system_error &e) {
    eexist = e.code() == std::errc::file_exists;
  }
  check("failed open removes what it created",
        eexist && !fs::exists(pre.string() + ".cs16") && !fs::exists(pre.string() + ".json") && !f.is_open());
}

void test_centre() {
  bool ok = true;
  for (int width : {20, 40, 80})
    for (int centre : {1, 3, 5, 7, 9, 11, 13, 38, 42, 102, 155, 171}) {
      const Receiver::Primary p = Receiver::primary_for(centre, width);
      ok = ok && Receiver::centre_of_primary(p.channel, width, p.offset) == centre;
    }
  check("centre_of_primary inverts primary_for", ok);
  check("channel_for: the MT7922 reaches 6440 MHz, the Realtek chips stop at 6155 / 6165",
        Receiver::centre_of(Receiver::channel_for(6435e6, 40, true)) == 6435e6 && Receiver::channel_for(6500e6, 80, true) == 288 &&
            Receiver::centre_of(Receiver::channel_for(6435e6, 40)) == 6155e6 && Receiver::channel_for(5180e6, 40, true) == Receiver::channel_for(5180e6, 40));
}

void test_mt() {
  const MtChip &a = mt_chip(kPidMt7922), &b = mt_chip(kPidMt7921);
  check("mt_band: 6 GHz on the MT7922 only", mt_band(a, 6000e6) == 2 && mt_band(b, 6000e6) == -1 && mt_band(b, 2390e6) == 0 &&
                                                 mt_band(b, 5850e6) == 1 && mt_band(b, 5900e6) == -1 && mt_band(a, 5900e6) == -1);
  for (const MtChip *c : {&a, &b}) {
    const int top = static_cast<int>(c->lna_db.size()) - 1;
    bool ok = mt_gain(*c, -5).db == 0 && mt_gain(*c, 99).lna == top && mt_gain(*c, 99).lpf == 8 && mt_gain(*c, 99).db == c->gain_max();
    MtGain last{0, 0, 0};
    for (double db = 0; db <= c->gain_max(); db += 0.01) {
      const MtGain g = mt_gain(*c, db);
      const bool same = g.lna == last.lna && g.lpf == last.lpf;
      ok = ok && (same ? g.db == last.db : g.db > last.db) && std::abs(g.db - db) <= c->lpf_step / 2 + 1e-9 && g.lna <= top && g.lpf <= 8;
      last = g;
    }
    check("mt_gain: rises, within half a step, every setting its own dB", ok, c->name);
  }
  check("mt_chip: highest gain", std::abs(a.gain_max() - 41.3) < 1e-9 && std::abs(b.gain_max() - 47.8) < 1e-9);
  const fs::path d = fs::temp_directory_path() / ("wsdr_mt_" + std::to_string(std::rand()));
  const auto cards = [&](std::vector<const char *> ids) {
    fs::remove_all(d);
    fs::create_directories(d / "drv");
    std::ofstream(d / "node") << "";
    for (size_t i = 0; i < ids.size(); i++) {
      fs::create_directory(d / "drv" / std::to_string(i));
      std::ofstream(d / "drv" / std::to_string(i) / "device") << ids[i] << "\n";
    }
    return mt_cards((d / "node").string(), (d / "drv").string());
  };
  using V = std::vector<uint16_t>;
  check("mt_cards: by the PCI id", cards({"0x7961"}) == V{kPidMt7921} && cards({"0x0608"}) == V{kPidMt7921} && cards({"0x0616"}) == V{kPidMt7922} &&
                                       cards({"0x7922"}) == V{kPidMt7922});
  check("mt_cards: both in one PC, either may be it", cards({"0x7961", "0x0616"}) == V{kPidMt7922, kPidMt7921} &&
                                                           cards({"0x0616", "0x7961"}) == V{kPidMt7922, kPidMt7921});
  check("mt_cards: an MT7920 beside it doesn't count", cards({"0x7920", "0x7961"}) == V{kPidMt7921});
  check("mt_cards: no node, no card; no driver folder, the MT7922", mt_cards((d / "none").string(), (d / "drv").string()).empty() &&
                                                                        mt_cards((d / "node").string(), (d / "none").string()) == V{kPidMt7922});
  fs::remove_all(d);
}

void test_grid() {
  const SweepGrid g{1000.0, 0.3};
  double s = 0;
  bool ok = g.slot_at(990.0, 0.03, 0.05, &s) == 0 && s == 1000.0;           // before t0: slot 0 at t0
  ok = ok && g.slot_at(1000.0, 0.03, 0.05, &s) == 0 && s == 1000.0;         // on a boundary: now
  ok = ok && g.slot_at(1000.1, 0.03, 0.05, &s) == 0 && s == 1000.1;         // 200 ms left: the rest of it
  ok = ok && g.slot_at(1000.27, 0.03, 0.05, &s) == 1 && std::abs(s - 1000.3) < 1e-9; // a run that ended at its gap
  ok = ok && g.slot_at(1000.23, 0.03, 0.05, &s) == 1 && std::abs(s - 1000.3) < 1e-9; // 70 ms left < 80: next
  ok = ok && g.slot_at(1003.05, 0.03, 0.05, &s) == 10 && s == 1003.05;      // slots missed are skipped
  check("SweepGrid::slot_at follows the clock", ok);
  bool threw = false;
  try {
    Receiver r(nullptr);
    r.sweep({5.18e9}, 0.15, 0.03, SweepGrid{0, 0.08});
  } catch (const std::invalid_argument &) {
    threw = true;
  }
  check("sweep refuses a grid period not longer than gap + 50 ms", threw);
}

// CaptureClock: a host backlog (banks read late, in a burst) does not move a continuous run's stamps;
// a chip crystal slower than the host's clock is followed; a gapped run keeps each raw stamp.
void test_capture_clock() {
  // (t0 small: at 1.7e9 s a double holds 0.24 us, and the anchor would pick out the rounding)
  const double bank = 8192 / 40e6, t0 = 1000, guard = 20, end_us = 30, lat = 150e-6;
  // arrival of bank k (its capture began at cap): + bank + end_us + guard + the host's delay
  const auto arrival = [&](double cap, double delay) { return cap + bank + (end_us + guard) * 1e-6 + delay; };
  CaptureClock cc(bank, false);
  double worst = 0;
  for (int k = 0; k < 2000; k++) {
    const double delay = lat + (k >= 500 && k < 560 ? (560 - k) * 200e-6 : 0); // a 12 ms backlog draining
    worst = std::max(worst, std::abs(cc.stamp(arrival(t0 + k * bank, delay), end_us, guard) - (t0 + k * bank + lat)));
  }
  // (while it lasts the anchor may rise its 100 ppm: 1.2 us over its 60 banks, and comes back after it)
  check("CaptureClock: a backlog does not move the stamps", worst < 1e-4 * 60 * bank + 1e-9, std::to_string(worst));
  CaptureClock slow(bank, false); // the chip's banks are 50 ppm longer than nominal
  worst = 0;
  for (int k = 0; k < 20000; k++) {
    const double cap = t0 + k * bank * (1 + 50e-6);
    worst = std::max(worst, std::abs(slow.stamp(arrival(cap, lat), end_us, guard) - (cap + lat)));
  }
  check("CaptureClock: a slow chip crystal is followed", worst < 1e-9, std::to_string(worst)); // (it drifts 205 us otherwise)
  // a run's first bank read 1 ms late (the host still busy after the start): no stamp goes back, and the
  // stamps are on the true capture times again within a few banks
  CaptureClock late(bank, false);
  double prev = -1, last_err = 1;
  bool back = false;
  for (int k = 0; k < 40; k++) {
    const double t = late.stamp(arrival(t0 + k * bank, lat + (k == 0 ? 1e-3 : 0)), end_us, guard);
    back = back || t <= prev;
    prev = t;
    last_err = std::abs(t - (t0 + k * bank + lat));
  }
  check("CaptureClock: a late first bank never makes a stamp go back", !back);
  check("CaptureClock: ... and the stamps catch up", last_err < 1e-6, std::to_string(last_err));
  CaptureClock skip(bank, false); // banks dropped mid-run (BankMeta::gap): the stamps step over them
  worst = 0;
  for (int k = 0, held = 0; k < 2000; k++) {
    if (k % 300 == 299) { // drop 7 banks here
      held += 7;
      k += 7;
    }
    const uint64_t gap = held;
    held = 0;
    worst = std::max(worst, std::abs(skip.stamp(arrival(t0 + k * bank, lat), end_us, guard, gap) - (t0 + k * bank + lat)));
  }
  check("CaptureClock: dropped banks are stepped over", worst < 1e-6, std::to_string(worst));
  CaptureClock gapped(bank, true);
  check("CaptureClock: gapped banks keep their own stamp",
        std::abs(gapped.stamp(arrival(t0, 3e-3), end_us, guard) - (t0 + 3e-3)) < 1e-6 &&
            std::abs(gapped.stamp(arrival(t0 + 1, lat), end_us, guard) - (t0 + 1 + lat)) < 1e-6);
}

} // namespace

int main() {
  const char *t = std::getenv("TMPDIR");
  std::string tmpl = std::string(t && *t ? t : "/tmp") + "/recording_test.XXXXXX";
  if (!mkdtemp(tmpl.data())) {
    std::perror("mkdtemp");
    return 2;
  }
  const fs::path dir = tmpl;
  test_files(dir, false);
  test_files(dir, true);
  test_recorder(dir);
  test_centre();
  test_mt();
  test_grid();
  test_capture_clock();
  std::error_code ec;
  fs::remove_all(dir, ec);
  return fails ? 1 : 0;
}
