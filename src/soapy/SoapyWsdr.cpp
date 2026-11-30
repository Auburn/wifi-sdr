// SPDX-License-Identifier: GPL-2.0-only
// SoapySDR driver "wsdr": the RTL8812BU (RTL8822B) and RTL8812CU (RTL8822C) LA streams as SDR receivers.
//
// Build and use (no system install needed):
//   cmake -S . -B build-soapy -DWSDR_SOAPY=ON && cmake --build build-soapy -j --target wsdrSupport
//   export SOAPY_SDR_PLUGIN_PATH=$PWD/build-soapy
//   SoapySDRUtil --find=driver=wsdr
//   gqrx: device string  soapy=0,driver=wsdr      SDR++: SoapySDR source, device "wsdr"
//   adapter: pid=0xb812 (8812BU, the default when several are plugged in), pid=0xc812 (8812CU) or pid=0xa81a (8812EU);
//            bus=N [port=P] picks one of several (as SoapySDRUtil --find lists them)
// The client opens the adapter itself, so it needs USB access: install tools/70-wsdr.rules (udev) or
// run the client as root. Keep the rtw88 guard ON so the kernel driver does not claim the adapter.
//
// What the client sees:
//   frequency    a double, so 5 GHz needs no tricks; snapped to the 5 MHz synthesizer grid
//                (2.4 GHz ch1..14, 5 GHz ch16..233), the residual (<= 2.5 MHz) shifted digitally
//   sample rate  native LA rates, no resampling: 2.5 / 5 MS/s on USB 2; on USB 3 also 10 / 20 / 40 MS/s.
//                At 40 MS/s the radio runs at 40 MHz channel width with the vendor 40 MHz RX DFIR, so
//                the whole +-20 MHz is real (bandwidth 40 MHz; setBandwidth <= 25 MHz forces the 20 MHz
//                path). Below 40 MS/s the band is devourer's BW20 DFIR (bandwidth min(rate, 18.4 MHz);
//                FINDINGS §4, notes/wide-tap.md); the 8812BU at 20 MS/s tunes a 40 MHz channel under
//                it (no frozen-sample runs; 20 MHz at the ends of 5 GHz), as wsdr::Receiver does
//   8812CU       USB 2 only here: 2.5 / 5 MS/s, 20 MHz path.
//   channels     two RX channels on both chips: 0 = path A, 1 = path B, from the same LA word (the
//                8812BU streams LA dma_type 4 for that). B leads A, not compensated: ~146 ns on the
//                8812BU, ~370-400 ns on the 8812CU. On the 8812BU coherent at 40 MS/s; its lower rates
//                select samples without a filter, so there the two channels are separate receivers
//   gain         one element "IGI", 0..49 dB in ~0.95 dB steps (8812CU: 0..52 dB, ~1.0 dB; fixed-gain
//                mode, OFDM CCA off);
//                gain mode "automatic" hands gain to the chip's AGC (gain steps during frames)
//   format       CS16 (native: 12-bit << 4) or CF32 (/2048); DC removed
//                unless DC offset mode is turned off
// The radio is a wsdr::Receiver: a setting change restarts the stream (tens of ms; ~150 ms for a
// retune) unless the hardware stays as it is (a frequency inside the same 5 MHz step, DC offset mode,
// a gain on the 8812BU, which applies it while streaming). A stream fault restarts the run; repeated
// faults re-open the adapter in place (the 8812BU's RX-DMA stall); a lost adapter, or one that keeps
// failing, ends the stream with SOAPY_SDR_STREAM_ERROR. USB 3 works on a good host controller (here
// xHCI 67:00.3; 65:00.3 wedges C2H, FINDINGS §4).
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Logger.hpp>
#include <SoapySDR/Registry.hpp>
#include <libusb.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "iqdsp.h"
#include "logger.h"
#include "receiver.h"
#include "session.h"
#include "stream88xx.h"
#include "stream_cu.h"

using namespace wsdr;

namespace {

constexpr double kAnalogBw = 18.4e6; // measured -3 dB width of the LA tap (+-9.2 MHz) under the BW20 DFIR

// Single-producer / single-consumer sample ring (complex float, LA units). Overflow drops the
// incoming block and is reported once to the reader.
class Ring {
public:
  void reset(size_t cap) {
    std::lock_guard<std::mutex> l(_m);
    _buf.assign(cap, cf(0));
    _head = _tail = _count = 0;
    _ovf = false;
  }
  void push(const cf *x, size_t n) {
    {
      std::lock_guard<std::mutex> l(_m);
      if (n > _buf.size() - _count) {
        _ovf = true;
        return;
      }
      const size_t first = std::min(n, _buf.size() - _head);
      std::memcpy(&_buf[_head], x, first * sizeof(cf));
      std::memcpy(&_buf[0], x + first, (n - first) * sizeof(cf));
      _head = (_head + n) % _buf.size();
      _count += n;
    }
    _cv.notify_one();
  }
  // >0 samples copied, 0 timeout, -1 overflow pending (cleared), -2 woken by stop.
  int pop(cf *out, size_t n, long timeout_us, const std::atomic<bool> &active) {
    std::unique_lock<std::mutex> l(_m);
    _cv.wait_for(l, std::chrono::microseconds(std::max(0L, timeout_us)),
                 [&] { return _count > 0 || _ovf || !active; });
    if (_ovf) {
      _ovf = false;
      return -1;
    }
    if (!_count)
      return active ? 0 : -2;
    const size_t k = std::min(n, _count);
    const size_t first = std::min(k, _buf.size() - _tail);
    std::memcpy(out, &_buf[_tail], first * sizeof(cf));
    std::memcpy(out + first, &_buf[0], (k - first) * sizeof(cf));
    _tail = (_tail + k) % _buf.size();
    _count -= k;
    return static_cast<int>(k);
  }
  void wake() { _cv.notify_all(); }

private:
  std::mutex _m;
  std::condition_variable _cv;
  std::vector<cf> _buf;
  size_t _head = 0, _tail = 0, _count = 0;
  bool _ovf = false;
};

struct WsdrStream {
  std::string format;
  std::vector<size_t> channels; // 0 = path A, 1 = path B
};

// The Receiver's banks -> the client's channels: unpack, DC block, shift the requested frequency to
// 0 Hz, interleave into the ring. Runs on the Receiver's stream thread; DSP state starts over with
// every stream run (BankMeta::gen).
class BankToRing {
public:
  BankToRing(std::vector<size_t> chans, Ring &ring, const std::atomic<bool> &dc_remove)
      : _chans(std::move(chans)), _ring(ring), _dc_remove(dc_remove), _x(_chans.size(), std::vector<cf>(kN)),
        _dc(_chans.size()), _nco(_chans.size()), _frames(kN * _chans.size()) {}
  void operator()(const uint8_t *bank, size_t bytes, const BankMeta &m) {
    const size_t w = _chans.size(), n = std::min(kN, bytes / 8);
    if (m.gen != _gen || m.shift_hz != _shift || m.fs != _fs) {
      if (m.gen != _gen)
        for (auto &d : _dc)
          d.reset();
      for (auto &o : _nco)
        o.set(m.shift_hz, m.fs);
      _gen = m.gen;
      _shift = m.shift_hz;
      _fs = m.fs;
    }
    for (size_t i = 0; i < n; i++) {
      uint64_t v;
      std::memcpy(&v, bank + 8 * i, 8);
      for (size_t k = 0; k < w; k++)
        _x[k][i] = _chans[k] == 0 ? cf(static_cast<float>(la_i(v)), static_cast<float>(la_q(v)))
                                  : cf(static_cast<float>(path_b_i(v, m.cu)), static_cast<float>(path_b_q(v, m.cu)));
    }
    const bool dc = _dc_remove.load(std::memory_order_relaxed);
    for (size_t k = 0; k < w; k++) {
      if (dc)
        _dc[k].process(_x[k].data(), n);
      _nco[k].process(_x[k].data(), n);
    }
    if (w == 1) {
      _ring.push(_x[0].data(), n);
      return;
    }
    for (size_t i = 0; i < n; i++)
      for (size_t k = 0; k < w; k++)
        _frames[i * w + k] = _x[k][i];
    _ring.push(_frames.data(), n * w);
  }

private:
  static constexpr size_t kN = Stream8822b::kBankSamples;
  std::vector<size_t> _chans;
  Ring &_ring;
  const std::atomic<bool> &_dc_remove;
  std::vector<std::vector<cf>> _x;
  std::vector<DcBlock> _dc;
  std::vector<Nco> _nco;
  std::vector<cf> _frames;
  uint32_t _gen = 0;
  double _shift = 0, _fs = 0;
};

SoapySDR::KwargsList find_wsdr(const SoapySDR::Kwargs &args);

class SoapyWsdr : public SoapySDR::Device {
public:
  explicit SoapyWsdr(const SoapySDR::Kwargs &args) : _rx(std::make_shared<Logger>()) {
    RxSettings initial;
    initial.rate_sel = 5;
    if (args.count("freq"))
      initial.freq = std::stod(args.at("freq"));
    uint16_t pid = kPid8812bu;
    if (args.count("pid")) {
      pid = static_cast<uint16_t>(std::stoul(args.at("pid"), nullptr, 0));
    } else {
      const auto found = find_wsdr(args); // 8812BU entries first
      if (!found.empty())
        pid = static_cast<uint16_t>(std::stoul(found.front().at("pid"), nullptr, 0));
    }
    int bus = -1;
    if (args.count("bus")) { // pick one of several identical adapters (as find_wsdr lists them)
      const std::string &b = args.at("bus");
      char *end = nullptr;
      const long v = std::strtol(b.c_str(), &end, 10);
      if (b.empty() || *end || v < 0)
        throw std::runtime_error("wsdr: bad bus=" + b);
      bus = static_cast<int>(v);
    }
    _eu = pid == kPid8812eu;
    _rx.open(pid, initial, bus, args.count("port") ? args.at("port") : std::string()); // throws; SoapySDR reports it
    _caps = _rx.caps();
    SoapySDR::logf(SOAPY_SDR_INFO, "wsdr: %s on USB %d, sample rates up to %.1f MS/s", _caps.chip.c_str(),
                   _caps.superspeed ? 3 : 2, Receiver::rate_of(_caps.min_rate_sel) / 1e6);
  }

  ~SoapyWsdr() override { stop_worker(); }

  // ---- identification ----
  std::string getDriverKey() const override { return "wsdr"; }
  std::string getHardwareKey() const override { return _caps.chip; } // RTL8822B / RTL8822C / RTL8822E
  SoapySDR::Kwargs getHardwareInfo() const override {
    return {{"chip", _caps.chip}, {"usb", _caps.superspeed ? "3" : "2"},
            {"path", std::string("A (ch 0), B (ch 1); B leads A by ") + (_caps.cu ? "~370-400 ns" : "~146 ns")},
            {"source", "LA ring, C2H bank streamer"}};
  }

  // ---- channels ----
  size_t getNumChannels(const int dir) const override { return dir == SOAPY_SDR_RX ? nch() : 0; }
  bool getFullDuplex(const int, const size_t) const override { return false; }

  // ---- streams ----
  std::vector<std::string> getStreamFormats(const int dir, const size_t) const override {
    if (dir != SOAPY_SDR_RX)
      return {};
    return {SOAPY_SDR_CS16, SOAPY_SDR_CF32};
  }
  std::string getNativeStreamFormat(const int, const size_t, double &fullScale) const override {
    fullScale = 32768;
    return SOAPY_SDR_CS16;
  }
  SoapySDR::Stream *setupStream(const int dir, const std::string &format, const std::vector<size_t> &channels,
                                const SoapySDR::Kwargs &) override {
    if (dir != SOAPY_SDR_RX)
      throw std::runtime_error("wsdr: RX only");
    if (format != SOAPY_SDR_CS16 && format != SOAPY_SDR_CF32)
      throw std::runtime_error("wsdr: format must be CS16 or CF32");
    std::vector<size_t> chans = channels.empty() ? std::vector<size_t>{0} : channels;
    for (size_t i = 0; i < chans.size(); i++)
      if (chans[i] >= nch() || std::count(chans.begin(), chans.end(), chans[i]) > 1)
        throw std::runtime_error("wsdr: channels 0 (path A) and/or 1 (path B)");
    std::lock_guard<std::mutex> l(_streamm);
    if (_stream)
      throw std::runtime_error("wsdr: stream already open");
    _stream = std::make_unique<WsdrStream>();
    _stream->format = format;
    _stream->channels = chans;
    return reinterpret_cast<SoapySDR::Stream *>(_stream.get());
  }
  void closeStream(SoapySDR::Stream *) override {
    stop_worker();
    std::lock_guard<std::mutex> l(_streamm);
    _stream.reset();
  }
  size_t getStreamMTU(SoapySDR::Stream *) const override { return Stream8822b::kBankSamples; }
  int activateStream(SoapySDR::Stream *, const int flags, const long long, const size_t) override {
    if (flags)
      return SOAPY_SDR_NOT_SUPPORTED;
    if (_active)
      return 0;
    const std::vector<size_t> chans = reinterpret_cast<WsdrStream *>(_stream.get())->channels;
    _ring.reset(chans.size() * static_cast<size_t>(Receiver::rate_of(_caps.min_rate_sel) / 4)); // 0.25 s, fastest rate
    _active = true;
    _rx.start(BankToRing(chans, _ring, _dc_remove));
    return 0;
  }
  int deactivateStream(SoapySDR::Stream *, const int flags, const long long) override {
    if (flags)
      return SOAPY_SDR_NOT_SUPPORTED;
    stop_worker();
    return 0;
  }
  int readStream(SoapySDR::Stream *stream, void *const *buffs, const size_t numElems, int &flags, long long &timeNs,
                 const long timeoutUs) override {
    flags = 0;
    timeNs = 0;
    auto *st = reinterpret_cast<WsdrStream *>(stream);
    const size_t w = st->channels.size(); // the ring holds frames of w samples (one per channel)
    if (_tmp.size() < numElems * w)
      _tmp.resize(numElems * w);
    const int got = _ring.pop(_tmp.data(), numElems * w, timeoutUs, _active);
    if (got == -1)
      return SOAPY_SDR_OVERFLOW;
    if (got == -2)
      return SOAPY_SDR_STREAM_ERROR;
    if (got == 0) {
      // The Receiver re-opens the adapter after repeated faults; Lost/Error end its worker for good.
      const RxStatus rs = _rx.status();
      if (!rs.running && (rs.state == RxState::Lost || rs.state == RxState::Error)) {
        if (!_reported.exchange(true))
          SoapySDR::logf(SOAPY_SDR_ERROR, "wsdr: %s", rs.error.c_str());
        return SOAPY_SDR_STREAM_ERROR;
      }
      return SOAPY_SDR_TIMEOUT;
    }
    const int n = got / static_cast<int>(w);
    for (size_t k = 0; k < w; k++) {
      if (st->format == SOAPY_SDR_CS16) {
        auto *o = static_cast<int16_t *>(buffs[k]);
        for (int i = 0; i < n; i++) {
          const cf v = _tmp[i * w + k];
          o[2 * i] = static_cast<int16_t>(std::clamp(std::lrint(v.real() * 16.f), -32768L, 32767L));
          o[2 * i + 1] = static_cast<int16_t>(std::clamp(std::lrint(v.imag() * 16.f), -32768L, 32767L));
        }
      } else {
        auto *o = static_cast<float *>(buffs[k]);
        for (int i = 0; i < n; i++) {
          o[2 * i] = _tmp[i * w + k].real() / 2048.f;
          o[2 * i + 1] = _tmp[i * w + k].imag() / 2048.f;
        }
      }
    }
    return n;
  }

  // ---- antenna ----
  std::vector<std::string> listAntennas(const int dir, const size_t) const override {
    return dir == SOAPY_SDR_RX ? std::vector<std::string>{"RX"} : std::vector<std::string>{};
  }
  void setAntenna(const int, const size_t, const std::string &) override {}
  std::string getAntenna(const int, const size_t) const override { return "RX"; }

  // ---- DC offset (host-side DC removal; no restart) ----
  bool hasDCOffsetMode(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX; }
  void setDCOffsetMode(const int, const size_t, const bool automatic) override { _dc_remove = automatic; }
  bool getDCOffsetMode(const int, const size_t) const override { return _dc_remove; }

  // ---- gain ----
  std::vector<std::string> listGains(const int dir, const size_t) const override {
    return dir == SOAPY_SDR_RX ? std::vector<std::string>{"IGI"} : std::vector<std::string>{};
  }
  bool hasGainMode(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX; }
  void setGainMode(const int, const size_t, const bool automatic) override {
    update([&](RxSettings &s) { s.agc = automatic; });
  }
  bool getGainMode(const int, const size_t) const override { return _rx.settings().agc; }
  void setGain(const int, const size_t, const double value) override {
    update([&](RxSettings &s) { s.gain_db = value; }); // (the Receiver clamps it)
  }
  void setGain(const int dir, const size_t ch, const std::string &, const double value) override {
    setGain(dir, ch, value);
  }
  double getGain(const int, const size_t) const override { return _rx.settings().gain_db; }
  double getGain(const int dir, const size_t ch, const std::string &) const override { return getGain(dir, ch); }
  SoapySDR::Range getGainRange(const int, const size_t) const override { return {0, _caps.gain_max, _caps.gain_step}; }
  SoapySDR::Range getGainRange(const int dir, const size_t ch, const std::string &) const override {
    return getGainRange(dir, ch);
  }

  // ---- frequency ----
  std::vector<std::string> listFrequencies(const int dir, const size_t) const override {
    return dir == SOAPY_SDR_RX ? std::vector<std::string>{"RF"} : std::vector<std::string>{};
  }
  void setFrequency(const int, const size_t, const double frequency, const SoapySDR::Kwargs &) override {
    update([&](RxSettings &s) { s.freq = frequency; });
    const RxSettings s = _rx.settings();
    const double fs = Receiver::rate_of(s.rate_sel);
    const double shift = frequency - Receiver::centre_of(Receiver::channel_for(frequency, Receiver::width_of(s, _caps.cu)));
    if (std::abs(shift) > 0.05 * fs)
      SoapySDR::logf(SOAPY_SDR_WARNING, "wsdr: %.3f MHz is %.0f kHz from the nearest centre; the band edge on that "
                     "side is aliased%s", frequency / 1e6, shift / 1e3, std::abs(shift) > fs / 2 ? " (outside the capture)" : "");
  }
  void setFrequency(const int dir, const size_t ch, const std::string &, const double frequency,
                    const SoapySDR::Kwargs &args) override {
    setFrequency(dir, ch, frequency, args);
  }
  double getFrequency(const int, const size_t) const override { return _rx.settings().freq; }
  double getFrequency(const int dir, const size_t ch, const std::string &) const override {
    return getFrequency(dir, ch);
  }
  SoapySDR::RangeList getFrequencyRange(const int, const size_t) const override {
    if (_eu) // no 2.4 GHz front end on the 8812EU board (it tunes there, but streams the ADC floor)
      return {SoapySDR::Range(5.080e9, 6.165e9)};
    return {SoapySDR::Range(2.400e9, 2.500e9), SoapySDR::Range(5.080e9, 6.165e9)};
  }
  SoapySDR::RangeList getFrequencyRange(const int dir, const size_t ch, const std::string &) const override {
    return getFrequencyRange(dir, ch);
  }

  // ---- sample rate / bandwidth ----
  void setSampleRate(const int, const size_t, const double rate) override {
    int rs = 5;
    for (int r = 5; r >= _caps.min_rate_sel; r--)
      if (std::abs(rate - Receiver::rate_of(r)) < std::abs(rate - Receiver::rate_of(rs)))
        rs = r;
    if (std::abs(rate - Receiver::rate_of(rs)) > 1)
      SoapySDR::logf(SOAPY_SDR_WARNING, "wsdr: %.0f S/s not supported, using %.0f", rate, Receiver::rate_of(rs));
    update([&](RxSettings &s) { s.rate_sel = rs; });
  }
  double getSampleRate(const int, const size_t) const override { return Receiver::rate_of(_rx.settings().rate_sel); }
  std::vector<double> listSampleRates(const int, const size_t) const override {
    std::vector<double> v;
    for (int r = 5; r >= _caps.min_rate_sel; r--)
      v.push_back(Receiver::rate_of(r));
    return v;
  }
  SoapySDR::RangeList getSampleRateRange(const int, const size_t) const override {
    SoapySDR::RangeList v;
    for (int r = 5; r >= _caps.min_rate_sel; r--)
      v.emplace_back(Receiver::rate_of(r), Receiver::rate_of(r));
    return v;
  }
  void setBandwidth(const int, const size_t, const double bw) override {
    update([&](RxSettings &s) { s.wide = bw <= 0 || bw > 25e6; });
  }
  // 40 MHz only where the wide DFIR is in (40 MS/s); a 40 MHz channel at 20 MS/s keeps the BW20 DFIR.
  double getBandwidth(const int, const size_t) const override {
    const RxSettings s = _rx.settings();
    const double fs = Receiver::rate_of(s.rate_sel);
    return Receiver::width_of(s, _caps.cu) == 40 && fs >= 40e6 ? 40e6 : std::min(fs, kAnalogBw);
  }
  std::vector<double> listBandwidths(const int dir, const size_t ch) const override {
    if (_rx.settings().rate_sel == 1)
      return {kAnalogBw, 40e6};
    return {getBandwidth(dir, ch)};
  }

private:
  size_t nch() const { return 2; } // paths A and B (8812BU: LA dma_type 4)

  // The Receiver applies a change between stream runs, or while streaming when the hardware stays as
  // it is (a frequency inside the same 5 MHz step; a gain on the 8812BU).
  template <class F> void update(F f) {
    RxSettings s = _rx.settings();
    f(s);
    _rx.set(s);
  }

  void stop_worker() {
    _active = false;
    _ring.wake();
    _rx.stop();
    _reported = false;
  }

  Receiver _rx;
  RxCaps _caps;
  bool _eu = false; // RTL8812EU: 5 GHz only
  std::atomic<bool> _dc_remove{true};
  std::mutex _streamm;
  std::unique_ptr<WsdrStream> _stream;
  std::atomic<bool> _active{false}, _reported{false};
  Ring _ring;
  std::vector<cf> _tmp;
};

// Enumerate without opening: only USB descriptors, bus and port numbers.
SoapySDR::KwargsList find_wsdr(const SoapySDR::Kwargs &args) {
  SoapySDR::KwargsList out;
  libusb_context *ctx = nullptr;
  if (libusb_init(&ctx) != 0)
    return out;
  libusb_device **list = nullptr;
  const ssize_t n = libusb_get_device_list(ctx, &list);
  for (ssize_t i = 0; i < n; i++) {
    libusb_device_descriptor d{};
    if (libusb_get_device_descriptor(list[i], &d) != 0)
      continue;
    const uint16_t rpid = realtek_pid(d.idVendor, d.idProduct); // an OEM alias lists as its Realtek pid
    if (rpid != kPid8812bu && !jaguar3_pid(rpid))
      continue;
    char pid[8];
    std::snprintf(pid, sizeof pid, "0x%04x", rpid);
    if (args.count("pid") && std::stoul(args.at("pid"), nullptr, 0) != rpid)
      continue;
    uint8_t ports[8];
    const int np = libusb_get_port_numbers(list[i], ports, sizeof ports);
    std::string port;
    for (int k = 0; k < np; k++)
      port += (k ? "." : "") + std::to_string(ports[k]);
    const std::string bus = std::to_string(libusb_get_bus_number(list[i]));
    const bool ss = libusb_get_device_speed(list[i]) >= LIBUSB_SPEED_SUPER;
    if (args.count("bus") && args.at("bus") != bus)
      continue;
    if (args.count("port") && args.at("port") != port)
      continue;
    SoapySDR::Kwargs k;
    k["driver"] = "wsdr";
    k["label"] = std::string(rpid == kPid8812cu ? "RTL8812CU (RTL8822C)" : rpid == kPid8812eu ? "RTL8812EU (RTL8822E)" : "RTL8812BU (RTL8822B)") +
                 " :: bus " + bus + " port " + port +
                 (ss ? " (USB 3)" : " (USB 2)");
    k["pid"] = pid;
    k["bus"] = bus;
    k["port"] = port;
    k["usb"] = ss ? "3" : "2";
    out.push_back(k);
  }
  if (list)
    libusb_free_device_list(list, 1);
  libusb_exit(ctx);
  // 8812BU first (the default adapter), then 8812CU, then 8812EU: by rank, not by the pid string
  const auto rank = [](const SoapySDR::Kwargs &k) { return k.at("pid") == "0xb812" ? 0 : k.at("pid") == "0xc812" ? 1 : 2; };
  std::stable_sort(out.begin(), out.end(), [&](const auto &a, const auto &b) { return rank(a) < rank(b); });
  return out;
}

SoapySDR::Device *make_wsdr(const SoapySDR::Kwargs &args) { return new SoapyWsdr(args); }

const SoapySDR::Registry kRegister("wsdr", &find_wsdr, &make_wsdr, SOAPY_SDR_ABI_VERSION);

} // namespace
