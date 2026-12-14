// SPDX-License-Identifier: GPL-2.0-only
// Recording LA banks to disk (README "Recording format"), for the tools and for applications.
//
// RecFile writes banks synchronously on the caller's thread: the tools call it from their own writer
// thread or bank callback. Recorder puts a preallocated ring and a writer thread in front of it: push()
// only copies (never allocates, never blocks), so it may run on the stream thread itself.
//
// Formats (every one keeps the 12-bit samples exactly):
//   pk48  PREFIX.pk48 + PREFIX.json: the LA words packed losslessly, every path (src/pk48.h; 2.8x smaller
//         than the words, measured on the 8812BU)
//   u64   PREFIX.u64 + PREFIX.json: the LA words as shipped
//   cs16  PREFIX.cs16 + PREFIX.json: one path as int16 I,Q (12-bit << 4); both: path B in PREFIX-b.cs16
//   sigmf PREFIX.sigmf-data + PREFIX.sigmf-meta: one path, ci16_le (12-bit << 4), for other SDR tools
// Data files are written behind (16 MiB blocks handed to writeback, a bounded amount in flight), and
// close() ends on a whole sample, fsyncs, and writes the metadata through a temp file and a rename.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wsdr {

struct BankMeta; // receiver.h

// One bank's entry in PREFIX.banks (RecOpts::index): 32 bytes, little-endian; entry i is bank i of the data file.
struct RecBank {
  uint64_t seq = 0;    // BankMeta::seq: seq * bank_samples is the bank's first sample within its run
  double t_utc = 0;    // BankMeta::t_utc
  uint32_t gen = 0;    // BankMeta::gen (the stream run)
  float gain_db = -1;  // BankMeta::gain_db
  uint32_t flags = 0;  // bit 0: BankMeta::stale
  uint32_t reserved = 0;
};
static_assert(sizeof(RecBank) == 32, "PREFIX.banks has 32-byte entries");

enum class RecFormat { pk48, u64, cs16, sigmf };
const char *rec_format_name(RecFormat f);
bool rec_format_parse(const std::string &s, RecFormat &f);
enum class RecPath { a, b, ab }; // cs16 / sigmf: the path(s) written; ab: cs16 only
bool rec_path_parse(const std::string &s, RecPath &p); // "a", "b", "ab"

struct RecOpts {
  RecFormat format = RecFormat::pk48;
  std::string prefix;      // files at PREFIX.<ext>
  bool exclusive = false;  // fail with EEXIST (std::system_error) instead of replacing a data file
  RecPath path = RecPath::a;
  bool cu = false;         // RTL8822C words (path B at [55:32]); else RTL8822B (with dma 4/5 at [47:24])
  int paths = 1;           // paths the words carry
  size_t bank_samples = 8192;
  double fs = 0, centre_hz = 0;
  std::string gain = "AGC"; // as text: "AGC", "30 dB", "IGI 40"
  std::string hw;          // the adapter, as the program describes it
  std::string recorder;    // the program writing it
  std::string mac;         // the adapter's efuse MAC (RxCaps::mac), "" = not written: which adapter a file is from
  bool index = false;      // also write PREFIX.banks, a RecBank per bank written. The file may then have holes
                           // (the Recorder goes on after lost banks): a hole is where seq does not follow the
                           // entry before by 1, or gen changes. Not with sigmf
};

class RecFile {
public:
  RecFile() = default;
  ~RecFile();
  RecFile(const RecFile &) = delete;
  RecFile &operator=(const RecFile &) = delete;

  void open(const RecOpts &o); // throws std::system_error / std::runtime_error
  // One bank (bank_samples LA words). false once a write has failed (error() says why). b: its index entry
  // (RecOpts::index; none given: zeros).
  bool write(const uint8_t *bank, const RecBank *b = nullptr);
  // Finish the files and write the metadata; `extra` is more JSON members ("\"k\":v,...") for PREFIX.json,
  // (SigMF: in the global object as "wsdr:extra"). false if anything failed. No-op when not open.
  bool close(const std::string &extra = "");
  bool is_open() const { return !_out.empty() && _out[0].fd >= 0; }

  const RecOpts &opts() const { return _o; }
  std::string data_path() const; // PREFIX + the format's data extension
  uint64_t banks() const { return _banks; }
  uint64_t bytes() const;        // in the data files (after close(): what they ended with)
  const std::string &error() const { return _error; }

private:
  struct Out {
    int fd = -1;
    uint64_t bytes = 0, flushed = 0;
  };
  bool put(Out &o, const void *p, size_t n);
  bool write_meta(bool final, const std::string &extra);
  [[noreturn]] void abandon(const std::exception &e); // open() failed: remove what it created, rethrow

  RecOpts _o;
  std::string _datetime, _error;
  std::vector<Out> _out;
  Out _idx;        // PREFIX.banks
  double _t0 = 0;  // the first bank's t_utc (index)
  std::vector<uint8_t> _buf;
  std::vector<std::string> _created;
  uint64_t _banks = 0;
};

struct RecInfo {
  bool active = false;
  std::string path;      // data file
  uint64_t samples = 0;  // per path, in the file
  uint64_t bytes = 0;
  uint64_t dropped = 0;  // banks not written: the ring was full or the stream lost some (the file ends at the
                         // first), or a write failed
  std::string error;
};

class Recorder {
public:
  explicit Recorder(size_t ring_banks = 2048) : _ring_banks(ring_banks) {} // 128 MiB: ~0.4 s at 40 MS/s
  ~Recorder() { stop(); }
  // Returns the data file's path. Throws as RecFile::open does.
  std::string start(const RecOpts &o);
  // From one producer thread at a time: copies the bank into the ring. false: not recording, a wrong-size
  // bank, or a bank dropped (and counted): the ring was full, a write had failed, or the stream lost banks
  // just before this one (gap: BankMeta::gap; pass it from a Receiver sink). The first drop ends the file
  // there, so it never has a gap: every later push is dropped too.
  bool push(const uint8_t *bank, size_t bytes, uint32_t gap = 0);
  // The same from a Receiver sink, with the bank's index entry. With RecOpts::index a lost bank (the stream's
  // or the ring's) is only counted: the file goes on and the index shows the hole.
  bool push(const uint8_t *bank, size_t bytes, const BankMeta &m);
  // Drains the ring, closes the file. `extra` as RecFile::close. false if a write or the close failed.
  bool stop(const std::string &extra = "");
  RecInfo info() const;
  bool failed() const { return _failed; }
  uint64_t dropped() const { return _dropped; }
  uint64_t queued() const { // banks in the ring (_got first: _put only grows, so never negative)
    const uint64_t g = _got;
    return _put - g;
  }

private:
  void writer();
  bool put(const uint8_t *bank, size_t bytes, uint32_t gap, const RecBank &b);

  const size_t _ring_banks;
  size_t _bank_bytes = 0;
  std::vector<uint8_t> _ring;
  std::vector<RecBank> _entries; // the ring's banks' index entries (RecOpts::index)
  bool _index = false;
  std::atomic<uint64_t> _put{0}, _got{0}, _dropped{0}, _samples{0}, _bytes{0};
  std::atomic<bool> _active{false}, _failed{false}, _quit{false}, _full{false};
  bool _gap = false; // _full because the stream lost banks (push's gap), not the ring (producer thread; read in stop())
  std::atomic<int> _pushers{0}; // push() calls in flight (stop() waits for them before the ring goes)
  std::thread _t;
  RecFile _f;
  mutable std::mutex _m; // _path, _error
  std::string _path, _error;
};

} // namespace wsdr
