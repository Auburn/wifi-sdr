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
  std::error_code ec;
  fs::remove_all(dir, ec);
  return fails ? 1 : 0;
}
