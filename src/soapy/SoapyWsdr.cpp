// SPDX-License-Identifier: GPL-2.0-only
// SoapySDR driver "wsdr": the RTL8812BU (RTL8822B), RTL8812CU (RTL8822C) and RTL8812EU (RTL8822E) LA streams, and
// the MediaTek MT7922 and MT7921 in SDR mode, as SDR receivers; the MT7922 also transmits.
//
// Build and use (no system install needed):
//   cmake -S . -B build-soapy -DWSDR_SOAPY=ON && cmake --build build-soapy -j --target wsdrSupport
//   export SOAPY_SDR_PLUGIN_PATH=$PWD/build-soapy
//   SoapySDRUtil --find=driver=wsdr
//   gqrx: device string  soapy=0,driver=wsdr      SDR++: SoapySDR source, device "wsdr"
//   adapter: pid=0xb812 (8812BU, the default when several are plugged in), pid=0xc812 (8812CU), pid=0xa81a (8812EU)
//            or pid=0x0616 (MT7922), pid=0x7961 (MT7921): listed while mt-wifi-sdr's module has it in SDR mode
//            (/dev/mt7921_sdr);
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
//                path). Below 40 MS/s the band is the BW20 DFIR (bandwidth min(rate, 18.4 MHz);
//                FINDINGS §4, notes/wide-tap.md); the 8812BU at 20 MS/s tunes a 40 MHz channel under
//                it (20 MHz at the ends of 5 GHz), as wsdr::Receiver does. With the chip AGC on
//                (setGainMode true) that channel keeps the BW40 DFIR, because BW20 with CCA on freezes the
//                capture: +-20 MHz folds into the 20 MS/s, and the bandwidth reported is 40 MHz. The
//                8812BU below 20 MS/s tunes a 10 / 5 MHz channel (RxSettings::narrow): bandwidth
//                min(rate, 8.8 / 4.8 MHz), the flat part of those filters (notes/usb2-bandwidth-ideas.md)
//   8812CU       USB 2 only here: 2.5 / 5 MS/s, 20 MHz path.
//   MT7922       40 MS/s on both channels or 80 MS/s on one (a stream of both reads zeros on channel 1 there), 2390-2500,
//                5150-6440 MHz (the MT7921 to 5945); gain element "RF", 0..41.3 dB (mt_chip.h)
//                transmits, if its module allows it (Receiver::tx_start): one TX channel at 2422, 2437, 2452, 5745, 5765, 5785, 5805
//                (the default) or 5825 MHz, 50 kS/s to 5.85 MS/s; gain element "TX", 0 (the default, the lowest power) to 9.5 dB, measured with samples up to 1/4
//                of full scale. The transmitter goes on with the first writeStream after activateStream, and stays on,
//                with silence whenever nothing is written, until deactivateStream, which sends what is left first
//                (SOAPY_SDR_END_BURST changes nothing), or until nothing was written for 10 s. SOAPY_SDR_UNDERFLOW from
//                writeStream: samples written before may be lost, this call's weren't taken, the next one starts again;
//                after SOAPY_SDR_STREAM_ERROR activate it again. A packet of up to 131072 samples written in one call (in
//                GNU Radio: from an output buffer that holds it) has no silence inside.
//                Frequency, rate and gain count from the next start. Not while the RX stream is active.
//                Stream argument tx_ahead=N, for a short delay: writeStream takes samples only while no more than N wait
//                (2048 to 262144; 4096 is a good start). The card's own reserve (4.9 ms at 5 MS/s, 7.4 at 2.5, 16 at 1) comes on top. The client
//                then has to come back in time, or silence goes out.
//   MT7921       as the MT7922, without 6 GHz and transmitting; gain 0..47.8 dB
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
#include <unistd.h>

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
#include <utility>
#include <vector>

#include "iqdsp.h"
#include "logger.h"
#include "mt_chip.h"
#include "receiver.h"
#include "session.h"
#include "stream88xx.h"
#include "stream_cu.h"

using namespace wsdr;

namespace {

constexpr double kAnalogBw = 18.4e6; // measured -3 dB width of the LA tap (+-9.2 MHz) under the BW20 DFIR

// The Receiver's banks, raw, from its stream thread to readStream: the sink only copies (receiver.h).
// Single producer / single consumer over fixed 64 KiB slots; a slot is filled or read outside the lock.
// A full ring drops the incoming bank and reports an overflow once to the reader. (A bank after banks the
// stream dropped, BankMeta::gap, or after a fault is reported by readStream when the reader reaches it.)
class BankRing {
public:
  static constexpr size_t kBytes = Stream8822b::kBankBytes;
  void reset(size_t slots) { // (no stream running)
    std::lock_guard<std::mutex> l(_m);
    if (_meta.size() != slots) {
      _buf.reset(new uint8_t[slots * kBytes]); // (not zero-filled: pages are touched as banks arrive)
      _meta.assign(slots, {});
    }
    _head = _tail = _count = 0;
    _ovf = _stop = false;
  }
  void push(const uint8_t *bank, size_t bytes, const BankMeta &m) {
    size_t i;
    {
      std::lock_guard<std::mutex> l(_m);
      if (_count == _meta.size()) {
        _ovf = true;
        return;
      }
      i = _head;
    }
    std::memcpy(&_buf[i * kBytes], bank, std::min(bytes, kBytes));
    _meta[i] = m;
    {
      std::lock_guard<std::mutex> l(_m);
      _head = (_head + 1) % _meta.size();
      _count++;
    }
    _cv.notify_one();
  }
  // The oldest bank, valid until release(): 1, or 0 timeout, -1 overflow pending (cleared), -2 stopped.
  int front(const uint8_t *&bank, const BankMeta *&m, long timeout_us) {
    std::unique_lock<std::mutex> l(_m);
    _cv.wait_for(l, std::chrono::microseconds(std::max(0L, timeout_us)), [&] { return _count || _ovf || _stop; });
    if (_ovf) {
      _ovf = false;
      return -1;
    }
    if (!_count)
      return _stop ? -2 : 0;
    bank = &_buf[_tail * kBytes];
    m = &_meta[_tail];
    return 1;
  }
  void release() {
    std::lock_guard<std::mutex> l(_m);
    _tail = (_tail + 1) % _meta.size();
    _count--;
  }
  void stop() {
    {
      std::lock_guard<std::mutex> l(_m);
      _stop = true;
    }
    _cv.notify_all();
  }

private:
  std::mutex _m;
  std::condition_variable _cv;
  std::unique_ptr<uint8_t[]> _buf;
  std::vector<BankMeta> _meta;
  size_t _head = 0, _tail = 0, _count = 0;
  bool _ovf = false, _stop = false;
};

struct WsdrStream {
  bool tx = false;
  std::string format;
  std::vector<size_t> channels; // 0 = path A, 1 = path B
};

// readStream's side: a bank -> the client's channels (unpack, DC block, the requested frequency shifted
// to 0 Hz). DSP state starts over with every stream run (BankMeta::gen).
class BankDsp {
public:
  explicit BankDsp(std::vector<size_t> chans)
      : _chans(std::move(chans)), _x(_chans.size(), std::vector<cf>(kN)), _dc(_chans.size()), _nco(_chans.size()) {}
  void operator()(const uint8_t *bank, const BankMeta &m, bool dc) {
    if (m.gen != _gen || m.shift_hz != _shift || m.fs != _fs) {
      if (m.gen != _gen)
        for (auto &d : _dc)
          d.reset();
      for (auto &o : _nco)
        o.set(m.shift_hz, m.fs);
      _gen = m.gen;
      _cfg = m.cfg;
      _shift = m.shift_hz;
      _fs = m.fs;
    }
    for (size_t i = 0; i < kN; i++) {
      uint64_t v;
      std::memcpy(&v, bank + 8 * i, 8);
      for (size_t k = 0; k < _chans.size(); k++)
        _x[k][i] = _chans[k] == static_cast<size_t>(m.chain)
                       ? cf(static_cast<float>(la_i(v)), static_cast<float>(la_q(v)))
                       : cf(static_cast<float>(path_b_i(v, m.cu)), static_cast<float>(path_b_q(v, m.cu)));
    }
    for (size_t k = 0; k < _chans.size(); k++) {
      if (dc)
        _dc[k].process(_x[k].data(), kN);
      _nco[k].process(_x[k].data(), kN);
    }
    pos = 0;
  }
  static constexpr size_t kN = Stream8822b::kBankSamples;
  // m follows a restart the client didn't cause (a fault: samples are missing before it)
  bool after_fault(const BankMeta &m) const { return _gen && m.gen != _gen && m.cfg == _cfg; }
  size_t left() const { return kN - pos; }
  const cf *at(size_t k) const { return _x[k].data() + pos; }
  size_t pos = kN; // samples of the current bank already handed out

private:
  std::vector<size_t> _chans;
  std::vector<std::vector<cf>> _x;
  std::vector<DcBlock> _dc;
  std::vector<Nco> _nco;
  uint32_t _gen = 0, _cfg = 0;
  double _shift = 0, _fs = 0;
};

SoapySDR::KwargsList find_wsdr(const SoapySDR::Kwargs &args);

class SoapyWsdr : public SoapySDR::Device {
public:
  explicit SoapyWsdr(const SoapySDR::Kwargs &args) : _rx(std::make_shared<Logger>()) {
    RxSettings initial; // (2.5 MS/s)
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
    _rx.open(pid, initial, bus, args.count("port") ? args.at("port") : std::string()); // throws; SoapySDR reports it
    _caps = _rx.caps();
    SoapySDR::logf(SOAPY_SDR_INFO, "wsdr: %s on %s, sample rates up to %.1f MS/s", _caps.chip.c_str(), link(),
                   Receiver::rate_of(_caps.min_rate_sel) / 1e6);
  }

  ~SoapyWsdr() override { stop_worker(); }

  // ---- identification ----
  std::string getDriverKey() const override { return "wsdr"; }
  std::string getHardwareKey() const override { return _caps.chip; } // RTL8822B / RTL8822C / RTL8822E / MT7922 / MT7921
  SoapySDR::Kwargs getHardwareInfo() const override {
    if (mt())
      return {{"chip", _caps.chip}, {"link", link()}, {"path", "chain 0 (ch 0), chain 1 (ch 1); both at once at 40 MS/s only"}};
    return {{"chip", _caps.chip}, {"link", link()},
            {"path", std::string("A (ch 0), B (ch 1); B leads A by ") + (_caps.cu ? "~370-400 ns" : "~146 ns")},
            {"source", "LA ring, C2H bank streamer"}};
  }

  // ---- channels ----
  size_t getNumChannels(const int dir) const override { return dir == SOAPY_SDR_RX ? nch() : _caps.tx ? 1 : 0; }
  bool getFullDuplex(const int, const size_t) const override { return false; }

  // ---- streams ----
  std::vector<std::string> getStreamFormats(const int dir, const size_t) const override {
    if (dir != SOAPY_SDR_RX && !_caps.tx)
      return {};
    return {SOAPY_SDR_CS16, SOAPY_SDR_CF32};
  }
  std::string getNativeStreamFormat(const int, const size_t, double &fullScale) const override {
    fullScale = 32768;
    return SOAPY_SDR_CS16;
  }
  SoapySDR::ArgInfoList getStreamArgsInfo(const int dir, const size_t) const override { // (GNU Radio takes only what is listed)
    if (dir == SOAPY_SDR_RX || !_caps.tx)
      return {};
    SoapySDR::ArgInfo a;
    a.key = "tx_ahead";
    a.value = "262144";
    a.name = "Samples waiting";
    a.description = "for a short delay: take samples only while no more than this wait";
    a.type = SoapySDR::ArgInfo::INT;
    a.range = SoapySDR::Range(2048, 262144);
    return {a};
  }
  SoapySDR::Stream *setupStream(const int dir, const std::string &format, const std::vector<size_t> &channels,
                                const SoapySDR::Kwargs &args) override {
    if (dir != SOAPY_SDR_RX && !_caps.tx)
      throw std::runtime_error("wsdr: RX only");
    if (format != SOAPY_SDR_CS16 && format != SOAPY_SDR_CF32)
      throw std::runtime_error("wsdr: format must be CS16 or CF32");
    if (dir == SOAPY_SDR_TX) {
      if (channels.size() > 1 || (channels.size() == 1 && channels[0] != 0))
        throw std::runtime_error("wsdr: one TX channel");
      if (_tx)
        throw std::runtime_error("wsdr: TX stream already open");
      _tx_ahead = 262144;
      if (args.count("tx_ahead")) {
        const std::string &a = args.at("tx_ahead");
        char *end = nullptr;
        const long v = std::strtol(a.c_str(), &end, 10);
        if (*end || v < 2048 || v > 262144)
          throw std::runtime_error("wsdr: tx_ahead is 2048 to 262144 samples, not " + a);
        _tx_ahead = static_cast<uint32_t>(v);
      }
      _tx = std::make_unique<WsdrStream>();
      _tx->tx = true;
      _tx->format = format;
      return reinterpret_cast<SoapySDR::Stream *>(_tx.get());
    }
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
  void closeStream(SoapySDR::Stream *stream) override {
    if (is_tx(stream)) {
      _tx_active = false; // (first: a client that keeps writing would hold the lock again and again)
      std::lock_guard<std::mutex> l(_txm);
      tx_off();
      _tx.reset();
      return;
    }
    stop_worker();
    std::lock_guard<std::mutex> l(_streamm);
    _stream.reset();
  }
  size_t getStreamMTU(SoapySDR::Stream *s) const override { return is_tx(s) ? 131072 : Stream8822b::kBankSamples; }
  int activateStream(SoapySDR::Stream *stream, const int flags, const long long, const size_t) override {
    if (flags)
      return SOAPY_SDR_NOT_SUPPORTED;
    if (is_tx(stream)) {
      if (_active) {
        SoapySDR::log(SOAPY_SDR_ERROR, "wsdr: deactivate the RX stream before transmitting");
        return SOAPY_SDR_STREAM_ERROR;
      }
      _tx_active = true;
      return 0;
    }
    if (_active)
      return 0;
    if (_tx_active) {
      SoapySDR::log(SOAPY_SDR_ERROR, "wsdr: deactivate the TX stream before receiving");
      return SOAPY_SDR_STREAM_ERROR;
    }
    std::vector<size_t> chans;
    {
      std::lock_guard<std::mutex> l(_streamm);
      if (!_stream)
        return SOAPY_SDR_STREAM_ERROR;
      chans = _stream->channels;
    }
    if (mt()) // (at 80 MS/s the card streams one chain: the one asked for, chain 0 for both)
      update([&](RxSettings &s) { s.chain = chans.size() == 1 && chans[0] == 1; });
    // 0.25 s at the fastest rate (USB 3: 1221 banks, 80 MB; USB 2: 153 banks)
    _ring.reset(static_cast<size_t>(std::ceil(Receiver::rate_of(_caps.min_rate_sel) / 4 / BankDsp::kN)));
    _dsp = std::make_unique<BankDsp>(chans);
    _ovf_next = _gap_told = false;
    try {
      _rx.start([this](const uint8_t *b, size_t n, const BankMeta &m) { _ring.push(b, n, m); });
    } catch (const std::exception &e) { // e.g. the adapter is gone after a failed in-place re-open
      SoapySDR::logf(SOAPY_SDR_ERROR, "wsdr: %s", e.what());
      return SOAPY_SDR_STREAM_ERROR;
    }
    _active = true;
    return 0;
  }
  int deactivateStream(SoapySDR::Stream *stream, const int flags, const long long) override {
    if (flags)
      return SOAPY_SDR_NOT_SUPPORTED;
    if (is_tx(stream)) {
      _tx_active = false; // (first: a client that keeps writing would hold the lock again and again)
      std::lock_guard<std::mutex> l(_txm);
      return tx_off();
    }
    stop_worker();
    return 0;
  }
  // TX: passes the samples on as they come; waits for room while the driver's buffer (52 ms at 5 MS/s) is over half full, or holds
  // more than tx_ahead.
  int writeStream(SoapySDR::Stream *stream, const void *const *buffs, const size_t numElems, int &flags, const long long,
                  const long timeoutUs) override {
    if (flags & SOAPY_SDR_HAS_TIME)
      return SOAPY_SDR_NOT_SUPPORTED;
    std::unique_lock<std::mutex> l(_txm);
    if (!is_tx(stream) || !_tx_active) {
      l.unlock();
      usleep(static_cast<useconds_t>(std::clamp(timeoutUs, 0L, 100000L))); // (a client may go on calling after an error)
      return SOAPY_SDR_STREAM_ERROR;
    }
    const size_t n = std::min(numElems, size_t{131072}); // (what the driver keeps free of silence)
    if (!n)
      return 0;
    const auto *iq = static_cast<const int16_t *>(buffs[0]);
    if (_tx->format == SOAPY_SDR_CF32) {
      const auto *x = static_cast<const float *>(buffs[0]);
      _tx_iq.resize(2 * n);
      for (size_t i = 0; i < 2 * n; i++) // (a NaN becomes 0)
        _tx_iq[i] = static_cast<int16_t>(std::lrint(x[i] >= 1 ? 32767.f : x[i] <= -1 ? -32767.f : x[i] == x[i] ? x[i] * 32767.f : 0.f));
      iq = _tx_iq.data();
    }
    for (int tries = 0; tries < 2; tries++) {
      if (!_tx_on) {
        try {
          _rx.tx_start(_tx_rate, _tx_gain, _tx_ahead, _tx_hz);
        } catch (const std::exception &e) {
          SoapySDR::logf(SOAPY_SDR_ERROR, "wsdr: %s", e.what());
          break;
        }
        _tx_on = true;
        _tx_written = 0;
      }
      const long w = _rx.tx_write(iq, n, timeoutUs);
      if (w >= 0) {
        _tx_written += static_cast<uint64_t>(w);
        return w ? static_cast<int>(w) : SOAPY_SDR_TIMEOUT;
      }
      const int r = tx_off(); // it ended by itself
      if (r == SOAPY_SDR_UNDERFLOW)
        return r;
      if (r)
        break;
    }
    _tx_active = false; // until the client activates it again
    return SOAPY_SDR_STREAM_ERROR;
  }
  // Hands out what the current bank has left, then whole banks already waiting (no more waiting).
  int readStream(SoapySDR::Stream *stream, void *const *buffs, const size_t numElems, int &flags, long long &timeNs,
                 const long timeoutUs) override {
    flags = 0;
    timeNs = 0;
    auto *st = reinterpret_cast<WsdrStream *>(stream);
    if (st->tx || !_active || !_dsp)
      return SOAPY_SDR_STREAM_ERROR;
    BankDsp &d = *_dsp;
    size_t out = 0;
    while (out < numElems) {
      if (!d.left()) {
        if (_ovf_next)
          break;
        const uint8_t *bank;
        const BankMeta *m;
        const int r = _ring.front(bank, m, out ? 0 : timeoutUs);
        if (r == -1) {
          _ovf_next = true; // (reported now if nothing was read yet, else on the next call)
          break;
        }
        if (r == -2)
          return out ? static_cast<int>(out) : SOAPY_SDR_STREAM_ERROR;
        if (r == 0)
          break;
        if ((m->gap || d.after_fault(*m)) && !_gap_told) { // samples are missing just before this bank: an overflow, here
          _gap_told = true;
          _ovf_next = true; // (the bank stays at the front: read after the overflow is reported)
          break;
        }
        _gap_told = false;
        d(bank, *m, _dc_remove.load(std::memory_order_relaxed));
        _ring.release();
      }
      const size_t n = std::min(numElems - out, d.left());
      for (size_t k = 0; k < st->channels.size(); k++) {
        const cf *x = d.at(k);
        if (st->format == SOAPY_SDR_CS16) {
          auto *o = static_cast<int16_t *>(buffs[k]) + 2 * out;
          for (size_t i = 0; i < n; i++) {
            o[2 * i] = static_cast<int16_t>(std::clamp(std::lrint(x[i].real() * 16.f), -32768L, 32767L));
            o[2 * i + 1] = static_cast<int16_t>(std::clamp(std::lrint(x[i].imag() * 16.f), -32768L, 32767L));
          }
        } else {
          auto *o = static_cast<float *>(buffs[k]) + 2 * out;
          for (size_t i = 0; i < n; i++) {
            o[2 * i] = x[i].real() / 2048.f;
            o[2 * i + 1] = x[i].imag() / 2048.f;
          }
        }
      }
      d.pos += n;
      out += n;
    }
    if (out)
      return static_cast<int>(out);
    if (_ovf_next) {
      _ovf_next = false;
      return SOAPY_SDR_OVERFLOW;
    }
    // The Receiver re-opens the adapter after repeated faults; Lost/Error end its worker for good.
    const RxStatus rs = _rx.status();
    if (!rs.running && (rs.state == RxState::Lost || rs.state == RxState::Error)) {
      if (!_reported.exchange(true))
        SoapySDR::logf(SOAPY_SDR_ERROR, "wsdr: %s", rs.error.c_str());
      return SOAPY_SDR_STREAM_ERROR;
    }
    return SOAPY_SDR_TIMEOUT;
  }

  // ---- antenna ----
  std::vector<std::string> listAntennas(const int dir, const size_t) const override {
    return {dir == SOAPY_SDR_RX ? "RX" : "TX"};
  }
  void setAntenna(const int, const size_t, const std::string &) override {}
  std::string getAntenna(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX ? "RX" : "TX"; }

  // ---- DC offset (host-side DC removal; no restart) ----
  bool hasDCOffsetMode(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX; }
  void setDCOffsetMode(const int, const size_t, const bool automatic) override { _dc_remove = automatic; }
  bool getDCOffsetMode(const int, const size_t) const override { return _dc_remove; }

  // ---- gain ----
  std::vector<std::string> listGains(const int dir, const size_t) const override {
    if (dir == SOAPY_SDR_RX)
      return {mt() ? "RF" : "IGI"};
    return _caps.tx_gain_max > 0 ? std::vector<std::string>{"TX"} : std::vector<std::string>{};
  }
  bool hasGainMode(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX; }
  void setGainMode(const int dir, const size_t, const bool automatic) override {
    if (dir != SOAPY_SDR_RX)
      return;
    update([&](RxSettings &s) { s.agc = automatic; });
  }
  bool getGainMode(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX && _rx.settings().agc; }
  void setGain(const int dir, const size_t, const double value) override {
    if (dir != SOAPY_SDR_RX) { // (from the next start of the transmitter)
      _tx_gain = std::fmin(std::fmax(value, 0.0), _caps.tx_gain_max); // (NaN: 0)
      return;
    }
    update([&](RxSettings &s) { s.gain_db = value; }); // (the Receiver clamps it)
  }
  void setGain(const int dir, const size_t ch, const std::string &, const double value) override {
    setGain(dir, ch, value);
  }
  double getGain(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX ? _rx.settings().gain_db : _tx_gain; }
  double getGain(const int dir, const size_t ch, const std::string &) const override { return getGain(dir, ch); }
  SoapySDR::Range getGainRange(const int dir, const size_t) const override {
    return dir == SOAPY_SDR_RX ? SoapySDR::Range(0, _caps.gain_max, _caps.gain_step) : SoapySDR::Range(0, _caps.tx_gain_max);
  }
  SoapySDR::Range getGainRange(const int dir, const size_t ch, const std::string &) const override {
    return getGainRange(dir, ch);
  }

  // ---- frequency ----
  std::vector<std::string> listFrequencies(const int dir, const size_t) const override {
    return dir == SOAPY_SDR_RX || _caps.tx ? std::vector<std::string>{"RF"} : std::vector<std::string>{};
  }
  void setFrequency(const int dir, const size_t, const double frequency, const SoapySDR::Kwargs &) override {
    if (dir != SOAPY_SDR_RX) {
      for (const double hz : _rx.tx_frequencies())
        if (std::abs(frequency - hz) <= 1) {
          _tx_hz = hz;
          return;
        }
      throw std::runtime_error("wsdr: transmits at 2422, 2437, 2452, 5745, 5765, 5785, 5805 or 5825 MHz only");
    }
    update([&](RxSettings &s) { s.freq = frequency; });
  }
  void setFrequency(const int dir, const size_t ch, const std::string &, const double frequency,
                    const SoapySDR::Kwargs &args) override {
    setFrequency(dir, ch, frequency, args);
  }
  double getFrequency(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX ? _rx.settings().freq : _tx_hz; }
  double getFrequency(const int dir, const size_t ch, const std::string &) const override {
    return getFrequency(dir, ch);
  }
  SoapySDR::RangeList getFrequencyRange(const int dir, const size_t) const override {
    if (dir != SOAPY_SDR_RX) {
      SoapySDR::RangeList v;
      for (const double hz : _rx.tx_frequencies())
        v.emplace_back(hz, hz);
      return v;
    }
    if (mt()) {
      SoapySDR::RangeList v;
      for (const MtChip::Band &b : mt_chip(_caps.pid).bands)
        v.emplace_back(b.lo * 1e6, b.hi * 1e6);
      return v;
    }
    if (_caps.pid == kPid8812eu) // no 2.4 GHz front end on the 8812EU board (it tunes there, but streams the ADC floor)
      return {SoapySDR::Range(5.080e9, 6.165e9)};
    return {SoapySDR::Range(2.400e9, 2.500e9), SoapySDR::Range(5.080e9, 6.165e9)};
  }
  SoapySDR::RangeList getFrequencyRange(const int dir, const size_t ch, const std::string &) const override {
    return getFrequencyRange(dir, ch);
  }

  // ---- sample rate / bandwidth ----
  void setSampleRate(const int dir, const size_t, const double rate) override {
    if (dir != SOAPY_SDR_RX) {
      if (!(rate >= Receiver::kTxMinRate && rate <= Receiver::kTxMaxRate))
        throw std::runtime_error("wsdr: transmits at 50 kS/s to 5.85 MS/s");
      _tx_rate = rate;
      return;
    }
    int rs = _caps.max_rate_sel;
    for (int r = rs; r >= _caps.min_rate_sel; r--)
      if (std::abs(rate - Receiver::rate_of(r)) < std::abs(rate - Receiver::rate_of(rs)))
        rs = r;
    if (std::abs(rate - Receiver::rate_of(rs)) > 1)
      SoapySDR::logf(SOAPY_SDR_WARNING, "wsdr: %.0f S/s not supported, using %.0f", rate, Receiver::rate_of(rs));
    update([&](RxSettings &s) { s.rate_sel = rs; });
  }
  double getSampleRate(const int dir, const size_t) const override {
    return dir == SOAPY_SDR_RX ? Receiver::rate_of(_rx.settings().rate_sel) : _tx_rate;
  }
  std::vector<double> listSampleRates(const int dir, const size_t) const override {
    if (dir != SOAPY_SDR_RX)
      return _caps.tx ? std::vector<double>{1e6, 2e6, 2.5e6, 4e6, 5e6} : std::vector<double>{};
    std::vector<double> v;
    for (int r = _caps.max_rate_sel; r >= _caps.min_rate_sel; r--)
      v.push_back(Receiver::rate_of(r));
    return v;
  }
  SoapySDR::RangeList getSampleRateRange(const int dir, const size_t) const override {
    if (dir != SOAPY_SDR_RX)
      return _caps.tx ? SoapySDR::RangeList{SoapySDR::Range(Receiver::kTxMinRate, Receiver::kTxMaxRate)} : SoapySDR::RangeList{};
    SoapySDR::RangeList v;
    for (int r = _caps.max_rate_sel; r >= _caps.min_rate_sel; r--)
      v.emplace_back(Receiver::rate_of(r), Receiver::rate_of(r));
    return v;
  }
  void setBandwidth(const int dir, const size_t, const double bw) override {
    if (mt() || dir != SOAPY_SDR_RX) // one width per rate
      return;
    // > 25 MHz: the 40 MHz channel at 40 MS/s; > 10 MHz below 20 MS/s: the 20 MHz channel, folded down
    update([&](RxSettings &s) {
      s.wide = bw <= 0 || bw > 25e6;
      if (s.rate_sel > 2) // (the width the client picks for this rate)
        s.narrow = bw <= 0 || bw <= 10e6;
    });
  }
  double getBandwidth(const int dir, const size_t) const override { return dir == SOAPY_SDR_RX ? bandwidth_of(_rx.settings()) : _tx_rate; }
  double bandwidth_of(const RxSettings &s) const {
    const int w = Receiver::width_of(s, _caps.cu);
    // the band the filter passes (8812BU: the DFIR dfir_for writes; with the chip AGC a 40 MHz channel at
    // 20 MS/s keeps BW40 and folds)
    if (Receiver::full_width(s, _caps.cu) || (!_caps.cu && Receiver::dfir_for(w, s.rate_sel, s.agc) >= 40))
      return w * 1e6;
    // the 5 / 10 MHz widths: flat to +-2.4 / +-4.4 MHz (measured)
    return std::min(Receiver::rate_of(s.rate_sel), w == 5 ? 4.8e6 : w == 10 ? 8.8e6 : kAnalogBw);
  }
  std::vector<double> listBandwidths(const int dir, const size_t ch) const override {
    if (dir != SOAPY_SDR_RX)
      return _caps.tx ? std::vector<double>{_tx_rate} : std::vector<double>{};
    const RxSettings s = _rx.settings();
    if (s.rate_sel == 1 && !mt())
      return {kAnalogBw, 40e6};
    if (s.rate_sel > 2 && !_caps.cu) { // the narrow width's band, or the 20 MHz channel's
      RxSettings n = s, w = s;
      n.narrow = true;
      w.narrow = false;
      const double bn = bandwidth_of(n), bw = bandwidth_of(w);
      return bn == bw ? std::vector<double>{bn} : std::vector<double>{bn, bw}; // (2.5 MS/s: the rate either way)
    }
    return {getBandwidth(dir, ch)};
  }

private:
  bool mt() const { return mt_pid(_caps.pid); }
  bool is_tx(SoapySDR::Stream *s) const { return _tx && s == reinterpret_cast<SoapySDR::Stream *>(_tx.get()); }
  // The transmitter off, after what is left: 0, SOAPY_SDR_UNDERFLOW if samples may be lost, or SOAPY_SDR_STREAM_ERROR.
  // With _txm held.
  int tx_off() {
    if (!std::exchange(_tx_on, false))
      return 0;
    const TxResult r = _rx.tx_stop();
    const bool lost = r.samples < _tx_written || r.end == 4 || r.end == 7, failed = r.end != 1 && r.end != 4 && r.end != 6 && r.end != 7;
    SoapySDR::logf(lost || failed ? SOAPY_SDR_WARNING : SOAPY_SDR_INFO, "wsdr: %llu of %llu samples passed to the card, %u gaps%s",
                   static_cast<unsigned long long>(r.samples), static_cast<unsigned long long>(_tx_written), r.gaps,
                   r.end == 1 ? "" : r.end == 4 ? "; the PC fed it too slowly" : r.end == 6 ? "; nothing written for 10 s"
                   : r.end == 7 ? "; the transmitter went off" : r.end == 0 ? "; the card failed and may still transmit: run sdr-down.sh" : "; cut off");
    return failed ? SOAPY_SDR_STREAM_ERROR : lost ? SOAPY_SDR_UNDERFLOW : 0;
  }
  const char *link() const { return mt() ? "PCIe" : _caps.superspeed ? "USB 3" : "USB 2"; }
  size_t nch() const { return static_cast<size_t>(_caps.paths); } // A and B (8812BU: LA dma_type 4)

  // The Receiver applies a change between stream runs, or while streaming when the hardware stays as
  // it is (a frequency inside the same 5 MHz step; a gain on the 8812BU). Serialized: two setters on
  // different threads (a client's UI and its stream thread) must not drop each other's change. Warns
  // when the frequency sits off the capture's centre (the band edge on that side is aliased) or
  // outside it, for every setting that moves it (frequency, rate, bandwidth).
  template <class F> void update(F f) {
    std::lock_guard<std::mutex> l(_updm);
    RxSettings s = _rx.settings();
    f(s);
    // A frequency the client drags keeps the hardware centre up to fs/8 away (5 MHz at 40 MS/s) instead of
    // ending the run at every 5 MHz step; the Receiver moves to the nearest centre once the drag stops.
    s.max_shift_hz = Receiver::rate_of(s.rate_sel) / 8;
    _rx.set(s);
    const RxSettings n = _rx.settings(); // (as the hardware takes it)
    const double fs = Receiver::rate_of(n.rate_sel), shift = n.freq - Receiver::centre_for(n, _caps.cu, mt());
    if (std::abs(shift) > 0.05 * fs && (n.freq != _warned.freq || n.rate_sel != _warned.rate_sel || n.wide != _warned.wide))
      SoapySDR::logf(SOAPY_SDR_WARNING, "wsdr: %.3f MHz is %.0f kHz from the nearest centre; the band edge on that "
                     "side is aliased%s", n.freq / 1e6, shift / 1e3,
                     Receiver::in_reach(n, _caps.cu, mt()) ? "" : " (outside the capture)");
    if (mt() && n.freq != _warned.freq && mt_band(mt_chip(_caps.pid), n.freq - shift) < 0) // (the Receiver waits: readStream only times out)
      SoapySDR::logf(SOAPY_SDR_ERROR, "wsdr: %.3f MHz is outside the %s's bands: no samples until the next frequency", n.freq / 1e6, _caps.chip.c_str());
    _warned = n;
  }

  void stop_worker() {
    _active = false;
    _ring.stop();
    _rx.stop();
    _reported = false;
  }

  Receiver _rx;
  RxCaps _caps;
  std::atomic<bool> _dc_remove{true};
  std::mutex _streamm;
  std::unique_ptr<WsdrStream> _stream;
  std::unique_ptr<WsdrStream> _tx; // the TX stream
  double _tx_hz = Receiver::kTxHz;
  double _tx_rate = 5e6;
  double _tx_gain = 0;
  uint32_t _tx_ahead = 262144; // stream argument tx_ahead
  std::mutex _txm;                 // the TX stream's state, from here on
  std::atomic<bool> _tx_active{false};
  bool _tx_on = false;             // the transmitter is on (from the first writeStream)
  uint64_t _tx_written = 0;        // since it went on
  std::vector<int16_t> _tx_iq;     // CF32 converted
  std::atomic<bool> _active{false}, _reported{false};
  std::mutex _updm;      // update()
  RxSettings _warned;    // update(): the settings last warned about
  BankRing _ring;
  std::unique_ptr<BankDsp> _dsp; // readStream's (made by activateStream)
  bool _ovf_next = false;        // readStream: an overflow to report on the next call
  bool _gap_told = false;        // readStream: the overflow for the bank at the front (BankMeta::gap, or a fault) was reported
};

// Enumerate without opening: only USB descriptors, bus and port numbers (and the MediaTek card's device node).
SoapySDR::KwargsList find_usb(const SoapySDR::Kwargs &args) {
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
SoapySDR::KwargsList find_wsdr(const SoapySDR::Kwargs &args) {
  SoapySDR::KwargsList out = find_usb(args);
  // last: with an adapter plugged in, the MediaTek card is used only when asked for
  const uint16_t card = mt_card_pid();
  if (card && !args.count("bus") && !args.count("port") && (!args.count("pid") || std::stoul(args.at("pid"), nullptr, 0) == card))
    out.push_back({{"driver", "wsdr"}, {"label", std::string(mt_chip(card).name) + " :: PCIe, SDR mode"}, {"pid", mt_chip(card).pid}});
  return out;
}

SoapySDR::Device *make_wsdr(const SoapySDR::Kwargs &args) { return new SoapyWsdr(args); }

const SoapySDR::Registry kRegister("wsdr", &find_wsdr, &make_wsdr, SOAPY_SDR_ABI_VERSION);

} // namespace
