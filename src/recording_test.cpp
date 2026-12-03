// SPDX-License-Identifier: GPL-2.0-only
// Offline checks of src/recording.h (no adapter): every format, both chips' words, read back and compared
// with what went in; the Recorder's ring and its accounting. Exit 0 = all pass.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "pk48.h"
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

RecOpts opts(const std::string &prefix, RecFormat f, bool cu, int path = 0) {
  RecOpts o;
  o.format = f;
  o.prefix = prefix;
  o.path = path;
  o.cu = cu;
  o.paths = 2;
  o.fs = 40e6;
  o.centre_hz = 5190e6;
  o.gain_db = 30;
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
  const std::vector<uint64_t> w = banks(5, cu, cu ? 7 : 3);
  for (RecFormat f : {RecFormat::pk48, RecFormat::u64, RecFormat::cs16, RecFormat::sigmf}) {
    const int path = f == RecFormat::cs16 ? 2 : f == RecFormat::sigmf ? 1 : 0;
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
  Recorder rec(8);
  const std::string path = rec.start(opts((dir / "async").string(), RecFormat::pk48, false));
  size_t pushed = 0;
  for (size_t b = 0; b < 40; b++) {
    // a full ring drops the bank: wait for room here so the file must hold all of them
    while (!rec.push(reinterpret_cast<const uint8_t *>(w.data() + b * kN), 8 * kN))
      ;
    pushed++;
  }
  const uint64_t dropped_full = rec.dropped();
  check("Recorder: wrong-size bank refused", !rec.push(reinterpret_cast<const uint8_t *>(w.data()), 100));
  rec.stop();
  const RecInfo ri = rec.info();
  const std::vector<uint64_t> back = words_of(path, RecFormat::pk48);
  check("Recorder: 40 banks through an 8-bank ring", back == w && ri.samples == 40 * kN && !ri.active && ri.error.empty(),
        std::to_string(dropped_full) + " pushes refused while full, then retried");
  check("Recorder: refused pushes counted", ri.dropped == dropped_full + 1);
  check("Recorder: push after stop refused", !rec.push(reinterpret_cast<const uint8_t *>(w.data()), 8 * kN));
  // exclusive: a second recording at the same prefix fails with EEXIST and leaves the first intact
  RecOpts o = opts((dir / "async").string(), RecFormat::pk48, false);
  o.exclusive = true;
  bool eexist = false;
  try {
    rec.start(o);
  } catch (const std::system_error &e) {
    eexist = e.code() == std::errc::file_exists;
  }
  check("exclusive start refuses an existing file", eexist && words_of(path, RecFormat::pk48) == w);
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
  std::error_code ec;
  fs::remove_all(dir, ec);
  return fails ? 1 : 0;
}
