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
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wsdr {

enum class RecFormat { pk48, u64, cs16, sigmf };
const char *rec_format_name(RecFormat f);
bool rec_format_parse(const std::string &s, RecFormat &f);

struct RecOpts {
  RecFormat format = RecFormat::pk48;
  std::string prefix;      // files at PREFIX.<ext>
  bool exclusive = false;  // fail with EEXIST (std::system_error) instead of replacing a data file
  int path = 0;            // cs16 / sigmf: 0 = path A, 1 = path B; 2 = both (cs16 only)
  bool cu = false;         // RTL8822C words (path B at [55:32]); else RTL8822B (with dma 4/5 at [47:24])
  int paths = 1;           // paths the words carry
  size_t bank_samples = 8192;
  double fs = 0, centre_hz = 0;
  double gain_db = -1;     // < 0: AGC
  std::string gain;        // the gain as text, instead of gain_db's (a tool's register setting)
  std::string hw;          // the adapter, as the program describes it
  std::string recorder;    // the program writing it
};

class RecFile {
public:
  RecFile() = default;
  ~RecFile();
  RecFile(const RecFile &) = delete;
  RecFile &operator=(const RecFile &) = delete;

  void open(const RecOpts &o); // throws std::system_error / std::runtime_error
  // One bank (bank_samples LA words). false once a write has failed (error() says why).
  bool write(const uint8_t *bank);
  // Finish the files and write the metadata; `extra` is more JSON members ("\"k\":v,...") for PREFIX.json,
  // or for the SigMF global object. false if anything failed. No-op when not open.
  bool close(const std::string &extra = "");
  bool is_open() const { return !_out.empty(); }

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

  RecOpts _o;
  std::string _datetime, _error;
  std::vector<Out> _out;
  std::vector<uint8_t> _buf;
  uint64_t _banks = 0, _closed_bytes = 0;
};

struct RecInfo {
  bool active = false;
  std::string path;      // data file
  uint64_t samples = 0;  // per path, in the file
  uint64_t bytes = 0;
  uint64_t dropped = 0;  // banks not written (the ring was full, or after a write failure)
  std::string error;
};

class Recorder {
public:
  explicit Recorder(size_t ring_banks = 2048) : _ring_banks(ring_banks) {} // 128 MiB: ~0.4 s at 40 MS/s
  ~Recorder() { stop(); }
  // Returns the data file's path. Throws as RecFile::open does.
  std::string start(const RecOpts &o);
  // From one producer thread at a time: copies the bank into the ring. false: not recording, failed, or the
  // ring is full (the bank is dropped and counted).
  bool push(const uint8_t *bank, size_t bytes);
  // Drains the ring, closes the file. `extra` as RecFile::close. true if a recording was running.
  bool stop(const std::string &extra = "");
  RecInfo info() const;
  bool failed() const { return _failed; }
  uint64_t dropped() const { return _dropped; }

private:
  void writer();

  const size_t _ring_banks;
  size_t _bank_bytes = 0;
  std::vector<uint8_t> _ring;
  std::atomic<uint64_t> _put{0}, _got{0}, _dropped{0}, _samples{0}, _bytes{0};
  std::atomic<bool> _active{false}, _failed{false}, _quit{false};
  std::atomic<int> _pushers{0}; // push() calls in flight (stop() waits for them before the ring goes)
  RecFormat _format = RecFormat::pk48;
  std::thread _t;
  RecFile _f;
  mutable std::mutex _m; // _path, _error
  std::string _path, _error;
  uint64_t _samples_per_bank = 0;
};

} // namespace wsdr
