// SPDX-License-Identifier: GPL-2.0-only
#include "recording.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <stdexcept>
#include <system_error>

#include "pk48.h"
#include "receiver.h"
#include "stream88xx.h"
#include "stream_cu.h"

namespace wsdr {

namespace {
constexpr uint64_t kFlushBlock = 16u << 20; // writeback granularity (bytes)
constexpr uint64_t kFlushLag = 6;           // wait for the block this far behind (~96 MiB in flight)

std::string json_str(const std::string &s) {
  std::string r = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\')
      r += '\\', r += c;
    else if (static_cast<unsigned char>(c) < 0x20) {
      char b[8];
      std::snprintf(b, sizeof b, "\\u%04x", c);
      r += b;
    } else
      r += c;
  }
  return r + "\"";
}

std::string num(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.17g", v);
  return b;
}

// temp file + fsync + rename + directory fsync: a full disk leaves the previous file, never a torn one
bool write_atomic(const std::string &path, const std::string &text) {
  const std::string tmp = path + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  bool ok = fd >= 0 && ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && ::fsync(fd) == 0;
  if (fd >= 0 && ::close(fd) != 0)
    ok = false;
  std::error_code ec;
  if (ok)
    std::filesystem::rename(tmp, path, ec);
  if (!ok || ec) {
    std::filesystem::remove(tmp, ec);
    return false;
  }
  const std::string dir = std::filesystem::path(path).parent_path().string();
  const int dfd = ::open(dir.empty() ? "." : dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dfd >= 0) {
    ::fsync(dfd);
    ::close(dfd);
  }
  return true;
}
} // namespace

const char *rec_format_name(RecFormat f) {
  switch (f) {
  case RecFormat::pk48: return "pk48";
  case RecFormat::u64: return "u64";
  case RecFormat::cs16: return "cs16";
  case RecFormat::sigmf: return "sigmf";
  }
  return "";
}

bool rec_format_parse(const std::string &s, RecFormat &f) {
  for (RecFormat g : {RecFormat::pk48, RecFormat::u64, RecFormat::cs16, RecFormat::sigmf})
    if (s == rec_format_name(g)) {
      f = g;
      return true;
    }
  return false;
}

bool rec_path_parse(const std::string &s, RecPath &p) {
  if (s != "a" && s != "b" && s != "ab")
    return false;
  p = s == "a" ? RecPath::a : s == "b" ? RecPath::b : RecPath::ab;
  return true;
}

RecFile::~RecFile() { close(); }

std::string RecFile::data_path() const {
  return _o.prefix + (_o.format == RecFormat::sigmf ? ".sigmf-data" : std::string(".") + rec_format_name(_o.format));
}

uint64_t RecFile::bytes() const {
  uint64_t b = 0;
  for (const Out &o : _out)
    b += o.bytes;
  return b;
}

void RecFile::open(const RecOpts &o) {
  close();
  const bool iq = o.format == RecFormat::cs16 || o.format == RecFormat::sigmf;
  if (o.prefix.empty() || !o.bank_samples || o.bank_samples % pk48::kBlock)
    throw std::runtime_error("recording: no prefix, or a bank size that is not a multiple of 32");
  if (o.index && o.format == RecFormat::sigmf)
    throw std::runtime_error("recording: no bank index with sigmf");
  if (iq && ((o.path == RecPath::ab && o.format != RecFormat::cs16) || (o.path != RecPath::a && o.paths < 2)))
    throw std::runtime_error("recording: no such path for this format and adapter");
  _o = o;
  _error.clear();
  _out.clear();
  _created.clear();
  _banks = 0;
  _idx = Out{};
  _t0 = 0;
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
  gmtime_r(&now, &tm);
  char dt[32];
  std::strftime(dt, sizeof dt, "%Y-%m-%dT%H:%M:%SZ", &tm);
  _datetime = dt;
  std::vector<std::string> files{data_path()};
  if (o.format == RecFormat::cs16 && o.path == RecPath::ab)
    files.push_back(o.prefix + "-b.cs16");
  if (o.index)
    files.push_back(o.prefix + ".banks");
  for (const std::string &p : files) {
    Out out;
    out.fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | (o.exclusive ? O_EXCL : O_TRUNC), 0644);
    if (out.fd < 0) {
      const int e = errno;
      abandon(std::system_error(e, std::generic_category(), "recording: " + p));
    }
    _out.push_back(out);
    _created.push_back(p);
  }
  if (o.index) { // (opened with the data files; kept apart from them)
    _idx = _out.back();
    _out.pop_back();
  }
  _buf.resize(o.format == RecFormat::pk48 ? pk48::max_bytes(o.bank_samples) : iq ? 4 * o.bank_samples : 0);
  if (o.format == RecFormat::pk48) {
    uint8_t h[pk48::kFileHeader];
    pk48::file_header(h, static_cast<uint32_t>(o.bank_samples), pk48::layout_for(o.cu));
    put(_out[0], h, sizeof h);
  }
  if (!_error.empty() || !write_meta(false, ""))
    abandon(std::runtime_error("recording: " + (_error.empty() ? std::string("writing the metadata file failed") : _error)));
  _created.push_back(o.prefix + (o.format == RecFormat::sigmf ? ".sigmf-meta" : ".json"));
}

void RecFile::abandon(const std::exception &e) {
  for (Out &o : _out)
    ::close(o.fd);
  _out.clear();
  if (_idx.fd >= 0)
    ::close(_idx.fd);
  _idx = Out{};
  for (const std::string &p : _created)
    ::unlink(p.c_str());
  _created.clear();
  if (const auto *se = dynamic_cast<const std::system_error *>(&e))
    throw *se;
  throw std::runtime_error(e.what());
}

bool RecFile::put(Out &o, const void *data, size_t n) {
  const char *p = static_cast<const char *>(data);
  while (n) {
    const ssize_t w = ::write(o.fd, p, n);
    if (w < 0 && errno == EINTR)
      continue;
    if (w <= 0) {
      _error = std::string("write failed: ") + (w < 0 ? std::strerror(errno) : "no space");
      return false;
    }
    p += w;
    n -= static_cast<size_t>(w);
    o.bytes += static_cast<uint64_t>(w); // only what reached the file
  }
  // Flush behind: start writeback of each finished 16 MiB block and wait for the one kFlushLag blocks
  // before it, so dirty pages stay bounded (no huge fsync at the end) while short stalls are absorbed. A
  // writeback error is reported to these calls (and then not again to fsync): a write failure.
  for (; o.flushed < o.bytes / kFlushBlock; o.flushed++) {
    int rc = ::sync_file_range(o.fd, static_cast<off_t>(o.flushed * kFlushBlock), kFlushBlock, SYNC_FILE_RANGE_WRITE);
    if (rc == 0 && o.flushed >= kFlushLag) {
      const off_t prev = static_cast<off_t>((o.flushed - kFlushLag) * kFlushBlock);
      rc = ::sync_file_range(o.fd, prev, kFlushBlock,
                             SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
      if (rc == 0)
        ::posix_fadvise(o.fd, prev, kFlushBlock, POSIX_FADV_DONTNEED);
    }
    if (rc != 0) {
      _error = std::string("write failed: ") + std::strerror(errno);
      return false;
    }
  }
  return true;
}

bool RecFile::write(const uint8_t *bank, const RecBank *b) {
  if (!is_open() || !_error.empty())
    return false;
  const size_t n = _o.bank_samples;
  bool ok;
  switch (_o.format) {
  case RecFormat::pk48:
    ok = put(_out[0], _buf.data(), pk48::encode(bank, n, _buf.data(), pk48::layout_for(_o.cu)));
    break;
  case RecFormat::u64:
    ok = put(_out[0], bank, 8 * n);
    break;
  default: { // one path per file: int16 I,Q, the 12-bit value << 4
    ok = true;
    int16_t *iq = reinterpret_cast<int16_t *>(_buf.data());
    for (size_t f = 0; f < _out.size() && ok; f++) {
      const bool b = f == 1 || _o.path == RecPath::b;
      for (size_t i = 0; i < n; i++) {
        uint64_t w;
        std::memcpy(&w, bank + 8 * i, 8);
        iq[2 * i] = static_cast<int16_t>((b ? path_b_i(w, _o.cu) : la_i(w)) * 16);
        iq[2 * i + 1] = static_cast<int16_t>((b ? path_b_q(w, _o.cu) : la_q(w)) * 16);
      }
      ok = put(_out[f], iq, 4 * n);
    }
  }
  }
  if (ok && _idx.fd >= 0) {
    const RecBank e = b ? *b : RecBank{};
    if (!_banks)
      _t0 = e.t_utc;
    ok = put(_idx, &e, sizeof e);
  }
  _banks += ok;
  return ok;
}

bool RecFile::close(const std::string &extra) {
  if (!is_open())
    return true;
  // a short write must not leave half a sample (pk48: a partial last bank is skipped by its readers)
  const uint64_t unit = _o.format == RecFormat::u64 ? 8 : _o.format == RecFormat::pk48 ? 1 : 4;
  for (Out &o : _out) {
    if (o.bytes % unit && ::ftruncate(o.fd, static_cast<off_t>(o.bytes / unit * unit)) == 0)
      o.bytes = o.bytes / unit * unit;
    if (::fsync(o.fd) != 0 && _error.empty())
      _error = std::string("flushing the file failed: ") + std::strerror(errno);
    if (::close(o.fd) != 0 && _error.empty())
      _error = std::string("closing the file failed: ") + std::strerror(errno);
    o.fd = -1;
  }
  if (_idx.fd >= 0) { // an entry per bank written, no more
    if (::ftruncate(_idx.fd, static_cast<off_t>(_banks * sizeof(RecBank))) != 0 || ::fsync(_idx.fd) != 0 ||
        ::close(_idx.fd) != 0) {
      if (_error.empty())
        _error = std::string("closing the bank index failed: ") + std::strerror(errno);
    }
    _idx.fd = -1;
  }
  const bool meta = write_meta(true, extra);
  if (!meta && _error.empty())
    _error = "writing the metadata file failed";
  _created.clear();
  return _error.empty(); // (_out stays, closed, for bytes())
}

bool RecFile::write_meta(bool final, const std::string &extra) {
  const RecOpts &o = _o;
  const char *chip = o.cu ? "RTL8822C" : "RTL8822B";
  const std::string &gain = o.gain;
  const uint64_t samples = _banks * o.bank_samples;
  std::string tail = final ? ",\"banks\":" + std::to_string(_banks) + ",\"samples\":" + std::to_string(samples) +
                                 ",\"iq_bytes\":" + std::to_string(bytes()) +
                                 (_error.empty() ? "" : ",\"error\":" + json_str(_error))
                           : "";
  if (!o.mac.empty())
    tail += ",\"mac\":" + json_str(o.mac);
  if (o.index) {
    char t[40];
    std::snprintf(t, sizeof t, "%.6f", _t0);
    tail += ",\"index\":\"32-byte entries, one per bank: u64 seq, f64 t_utc, u32 gen, f32 gain_db, u32 flags (bit 0 stale), u32 0\"";
    if (final)
      tail += std::string(",\"t_utc\":") + t;
  }
  if (!extra.empty())
    tail += "," + extra;
  if (o.format == RecFormat::sigmf) {
    const std::string desc = std::string("LA-mode baseband samples, path ") + (o.path == RecPath::b ? "B" : "A") +
                             ", 12-bit values << 4, DC not removed; gain " + gain;
    std::string g = "\"core:datatype\":\"ci16_le\",\"core:sample_rate\":" + num(o.fs) +
                    ",\"core:version\":\"1.0.0\",\"core:hw\":" + json_str(o.hw) + ",\"core:recorder\":" + json_str(o.recorder) +
                    ",\"core:description\":" + json_str(desc);
    if (final)
      g += ",\"wsdr:samples\":" + std::to_string(samples) + (_error.empty() ? "" : ",\"wsdr:error\":" + json_str(_error));
    if (!extra.empty()) // (SigMF keys carry a namespace)
      g += ",\"wsdr:extra\":{" + extra + "}";
    return write_atomic(o.prefix + ".sigmf-meta",
                        "{\"global\":{" + g + "},\"captures\":[{\"core:sample_start\":0,\"core:frequency\":" + num(o.centre_hz) +
                            ",\"core:datetime\":" + json_str(_datetime) + "}],\"annotations\":[]}\n");
  }
  const std::string words = std::string("little-endian u64, path A I/Q bits [11:0]/[23:12], path B ") +
                            (o.cu ? "I/Q [55:44]/[43:32]" : "(dma 4/5) I/Q [35:24]/[47:36]") + ", 12-bit signed";
  const std::string layout = o.format == RecFormat::pk48 ? "LA words packed losslessly (README Recording format, src/pk48.h); unpacked: " + words
                             : o.format == RecFormat::u64 ? "LA words as shipped, " + words
                                                          : std::string("int16 I,Q interleaved, 12-bit LA value << 4");
  const char *path = o.format != RecFormat::cs16 ? (o.paths > 1 ? "AB" : "A")
                     : o.path == RecPath::ab     ? "A (+B in -b.cs16)"
                     : o.path == RecPath::b      ? "B"
                                                 : "A";
  return write_atomic(o.prefix + ".json",
                      "{\"format\":\"" + std::string(rec_format_name(o.format)) + "\",\"layout\":" + json_str(layout) +
                          ",\"sample_rate\":" + num(o.fs) + ",\"centre_hz\":" + num(o.centre_hz) + ",\"chip\":\"" + chip +
                          "\",\"paths\":" + std::to_string(o.paths) + ",\"path\":\"" + path +
                          "\",\"bank_samples\":" + std::to_string(o.bank_samples) + ",\"gain\":" + json_str(gain) +
                          ",\"hw\":" + json_str(o.hw) + ",\"recorder\":" + json_str(o.recorder) +
                          ",\"datetime\":" + json_str(_datetime) + tail + "}\n");
}

// --- Recorder ---------------------------------------------------------------------------------------

std::string Recorder::start(const RecOpts &o) {
  stop();
  _f.open(o); // throws
  _bank_bytes = 8 * o.bank_samples;
  _ring.assign(_ring_banks * _bank_bytes, 0); // zeroed up front: push() never page-faults
  _index = o.index;
  _entries.assign(_index ? _ring_banks : 0, RecBank{});
  _put = _got = _dropped = _samples = _bytes = 0;
  _failed = _quit = _full = false;
  _gap = false;
  {
    std::lock_guard<std::mutex> l(_m);
    _path = _f.data_path();
    _error.clear();
  }
  _active = true;
  _t = std::thread([this] { writer(); });
  return _f.data_path();
}

bool Recorder::push(const uint8_t *bank, size_t bytes, uint32_t gap) { return put(bank, bytes, gap, RecBank{}); }

bool Recorder::push(const uint8_t *bank, size_t bytes, const BankMeta &m) {
  RecBank b;
  b.seq = m.seq;
  b.t_utc = m.t_utc;
  b.gen = m.gen;
  b.gain_db = static_cast<float>(m.gain_db);
  b.flags = m.stale ? 1 : 0;
  return put(bank, bytes, m.gap, b);
}

bool Recorder::put(const uint8_t *bank, size_t bytes, uint32_t gap, const RecBank &b) {
  _pushers.fetch_add(1); // (seq_cst with stop()'s store to _active and load of _pushers: one of them sees the other)
  bool ok = false;
  if (_active.load() && bytes == _bank_bytes) {
    const uint64_t p = _put.load(std::memory_order_relaxed);
    if (gap) { // the stream lost banks before this one: the file ends before them (if it had not already)
      if (!_index && !_full && !_failed)
        _full = _gap = true;
      _dropped.fetch_add(gap, std::memory_order_relaxed);
    }
    const bool room = p - _got.load(std::memory_order_acquire) < _ring_banks;
    if (!room && !_index && !_full && !_failed)
      _full = true; // the first lost bank: the file ends before it
    if (room && !_full && !_failed) {
      if (_index)
        _entries[p % _ring_banks] = b;
      std::memcpy(_ring.data() + (p % _ring_banks) * _bank_bytes, bank, bytes);
      _put.store(p + 1, std::memory_order_release);
      ok = true;
    } else {
      _dropped.fetch_add(1, std::memory_order_relaxed);
    }
  }
  _pushers.fetch_sub(1);
  return ok;
}

void Recorder::writer() {
  for (;;) {
    const uint64_t g = _got.load(std::memory_order_relaxed);
    if (g == _put.load(std::memory_order_acquire)) { // (polled: a wait would need the producer to notify)
      if (_quit.load(std::memory_order_acquire) && g == _put.load(std::memory_order_acquire))
        return;
      std::this_thread::sleep_for(std::chrono::microseconds(200));
      continue;
    }
    if (!_failed && _f.write(_ring.data() + (g % _ring_banks) * _bank_bytes, _index ? &_entries[g % _ring_banks] : nullptr)) {
      _samples.fetch_add(_f.opts().bank_samples, std::memory_order_relaxed);
    } else {
      if (!_failed.exchange(true)) {
        std::lock_guard<std::mutex> l(_m);
        _error = _f.error();
      }
      _dropped.fetch_add(1, std::memory_order_relaxed);
    }
    _bytes.store(_f.bytes(), std::memory_order_relaxed);
    _got.store(g + 1, std::memory_order_release);
  }
}

bool Recorder::stop(const std::string &extra) {
  if (!_t.joinable())
    return true;
  _active = false; // push() stops copying; then no push is still in flight, and the writer drains
  while (_pushers.load())
    std::this_thread::yield();
  _quit = true;
  _t.join();
  std::string x = extra;
  if (_full && !_failed)
    x += std::string(x.empty() ? "" : ",") + "\"note\":" +
         json_str(_gap ? "ended early: the stream lost samples (the host fell behind); the file ends before the gap"
                       : "ended early: the disk could not keep up; the file ends at the first lost bank");
  const bool ok = _f.close(x);
  if (!ok) {
    std::lock_guard<std::mutex> l(_m);
    if (_error.empty())
      _error = _f.error();
  }
  _bytes = _f.bytes();
  _ring.clear();
  _ring.shrink_to_fit();
  _entries.clear();
  _entries.shrink_to_fit();
  return ok;
}

RecInfo Recorder::info() const {
  RecInfo i;
  i.active = _active;
  i.samples = _samples;
  i.bytes = _bytes;
  i.dropped = _dropped;
  std::lock_guard<std::mutex> l(_m);
  i.path = _path;
  i.error = _error;
  return i;
}

} // namespace wsdr
