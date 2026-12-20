// SPDX-License-Identifier: GPL-2.0-only
// Receiver on a MediaTek MT7922 or MT7921 (PCIe) in SDR mode: the mt-wifi-sdr kernel module's /dev/mt7921_sdr
// (github.com/snokvist/mt-wifi-sdr; the ioctls in mt7921_sdr_ioctl.h). The module is loaded by
// that repo's tools/sdr-up.sh, which takes the host's Wi-Fi and Bluetooth off the card until sdr-down.sh:
// nothing here loads or unloads it.
//
// The banks look like an 8812BU's, so a consumer needs nothing new: 8192 samples, the 8822B LA word layout
// (path A I/Q [11:0]/[23:12], path B [35:24]/[47:36]), chain 0 as path A and chain 1 as path B. The card's
// words are 14-bit with bits 1:0 always zero, so the 12-bit fields lose nothing; full scale is the same.
//   rate_sel 1: 40 MS/s, both chains (CHAIN 2: the dual tap, before the digital gain).
//   rate_sel 0: 80 MS/s, one chain (RxSettings::chain) as path A (paths 1; tap 4 or 5 at digital gain 0, the dual tap's level).
//   rate_sel -1: 160 MS/s, one chain as at 80, gapped: PCIe 2.0 x1 carries a little over half of it, in contiguous pieces
//   of about 0.5 ms. A bank is made from one piece only (MT7921_SDR_BREAKS; a module without it: no 160 MS/s).
//   MT7922 only.
// No slower rates (max_rate_sel 1): the card has none, and nothing decimates here yet.
// The hardware centre is the 8812BU's for the same settings (channel_for / centre_of, the 5 MHz raster), so
// shift_hz, reach and offset tuning mean what they mean on an 8812BU; it must also lie in one of the card's
// bands (mt_chip.h), else the run is an Error until the settings change.
// Gain: fixed (manual) LNA + LPF 0..8 from gain_db (mt_gain, mt_chip.h); agc hands gain to the card's AGC.
// A new centre within one band goes to the running stream (TUNE, ~12 ms, no stop) and what the card sent until
// the reader has caught up, at least 2 ms, is thrown away; any other change (gain, rate, band) stops and starts
// it (~40 ms of samples; GAIN on a running stream would restart the capture inside the module anyway, chain
// order unknown after). With a module before mt-wifi-sdr d41ecd3, whose mailbox waits slept 10 ms a command,
// that was ~320 ms. Either way a new gen. A grid sweep's step is tuned as soon as the one before has ended, and what the
// card sends until its slot starts is thrown away. A sweep step outside the bands is an Error for its time, then the next.
#include "receiver.h"
#include "rest.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "mt7921_sdr_ioctl.h"
#endif

#include "mt_chip.h"
#include "stream88xx.h"

namespace wsdr {

void note_gen(uint32_t g);
uint32_t gen_max();
void raise_worker_priority();

namespace {
using clk = std::chrono::steady_clock;

constexpr double kMtGappedBps = 371e6; // what arrives at 160 MS/s, bytes/s (a piece of 335872 every 0.905 ms, measured)
// Transmit gain over the lowest power: 80 even steps, measured (mt-wifi-sdr evidence/2026-12-18-tx/results.txt 116, 117)
constexpr double kTxGainMax = 9.5;
constexpr int kTxGainSteps = 80;

// The card's permanent MAC, as mt-wifi-sdr's sdr-up.sh gave it to the module (no Wi-Fi interface exists in SDR mode); or "".
std::string mt_mac() {
  std::string m;
  std::getline(std::ifstream("/sys/module/mt7921e/parameters/sdr_mac"), m);
  return m.size() == 17 && m.find_first_not_of("0123456789abcdef:") == std::string::npos ? m : std::string();
}

// One card word: I [29:16], Q [13:0], 14-bit two's complement, bits 1:0 zero -> the 12-bit fields.
inline uint64_t mt_iq12(uint32_t w) { return ((w >> 18) & 0xfffu) | (static_cast<uint64_t>((w >> 2) & 0xfffu) << 12); }
} // namespace

#if defined(__linux__) && !defined(__EMSCRIPTEN__)

void Receiver::mt_open(uint16_t pid) {
  const MtChip &chip = mt_chip(pid);
  const uint16_t card = mt_card_pid();
  if (card && card != pid) {
    set_state(RxState::Closed);
    throw OpenError(OpenError::NotFound, std::string("no ") + chip.name + ": the card in SDR mode is an " + mt_chip(card).name + " (pid " +
                                             mt_chip(card).pid + ")");
  }
  const int fd = ::open(kMt7922Dev, O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    const int e = errno;
    set_state(RxState::Closed);
    const std::string why = std::string(kMt7922Dev) + ": " + std::strerror(e) +
                            (e == ENOENT ? " (SDR mode is off: mt-wifi-sdr tools/sdr-up.sh)" : "");
    throw OpenError(e == ENOENT ? OpenError::NotFound : e == EACCES || e == EPERM ? OpenError::Permission
                                                                                   : OpenError::Busy,
                    why);
  }
  mt7921_sdr_info info{};
  if (::ioctl(fd, MT7921_SDR_INFO, &info) != 0) {
    const int e = errno;
    ::close(fd);
    set_state(RxState::Closed);
    throw std::runtime_error(std::string(kMt7922Dev) + ": INFO failed: " + std::strerror(e));
  }
  _mt_fd = fd;
  _caps = {};
  _caps.pid = pid;
  _caps.superspeed = true; // (PCIe: as fast as a USB 3 link for every rate it has)
  _caps.chip = chip.name;
  _caps.min_rate_sel = 0;
  _caps.max_rate_sel = 1;
  uint32_t piece;
  _caps.gapped_min_rate_sel = pid == kPidMt7922 && ::ioctl(fd, MT7921_SDR_BREAKS, &piece) == 0 ? -1 : 6;
  _caps.paths = 2;
  _caps.mac = mt_mac();
  _caps.gain_step = chip.lpf_step;
  _caps.gain_max = chip.gain_max();
  std::ifstream tx("/sys/module/mt7921e/parameters/sdr_tx");
  _caps.tx = pid == kPidMt7922 && tx.get() == 'Y'; // (the MT7921's module refuses it whatever the parameter says)
  const uint32_t lowest = 0;
  _caps.tx_gain_max = _caps.tx && ::ioctl(fd, MT7921_SDR_TX_GAIN, &lowest) == 0 ? kTxGainMax : 0; // (an older module: no gain)
  _hw_channel = 0;
  _gen = gen_max(); // (the first run is numbered above every earlier one)
  _open = true;
  std::lock_guard<std::mutex> l(_m);
  _sweep.clear();
  _sweep_step = 0;
  _sweep_pass = 0;
  _set = normalized(_set);
  _st.state = RxState::Closed;
}

std::vector<double> Receiver::tx_frequencies() const {
  return _caps.tx ? std::vector<double>{2422e6, 2437e6, 2452e6, 5745e6, 5765e6, 5785e6, kTxHz, 5825e6} : std::vector<double>{};
}

void Receiver::tx_start(double rate, double gain_db, uint32_t ahead, double freq) {
  if (!(rate >= kTxMinRate && rate <= kTxMaxRate))
    throw std::invalid_argument("tx: 50 kS/s to 5.85 MS/s");
  if (_mt_fd < 0 || !_caps.tx)
    throw std::runtime_error("tx: transmit is not available (an MT7922 with transmit allowed: SDR_TX=1 tools/sdr-up.sh)");
  if (_active)
    throw std::runtime_error("tx: stop the receive stream first");
  const auto allowed = tx_frequencies();
  if (std::find(allowed.begin(), allowed.end(), freq) == allowed.end())
    throw std::invalid_argument("tx: 2422, 2437, 2452, 5745, 5765, 5785, 5805 or 5825 MHz");
  const uint64_t hz = static_cast<uint64_t>(freq);
  // (fmin / fmax: NaN is 0)
  const uint32_t gain = static_cast<uint32_t>(std::lround(std::fmin(std::fmax(gain_db, 0.0), _caps.tx_gain_max) / kTxGainMax * kTxGainSteps));
  const uint32_t r = static_cast<uint32_t>(std::lround(rate));
  if (::ioctl(_mt_fd, MT7921_SDR_TX_AHEAD, &ahead) != 0 && ahead != 262144)
    throw std::runtime_error(std::string("tx: limit of waiting samples: ") + (errno == ENOTTY ? "this mt-wifi-sdr module has none yet" : std::strerror(errno)));
  if (::ioctl(_mt_fd, MT7921_SDR_TUNE, &hz) != 0 || (_caps.tx_gain_max > 0 && ::ioctl(_mt_fd, MT7921_SDR_TX_GAIN, &gain) != 0) ||
      ::ioctl(_mt_fd, MT7921_SDR_TX_START, &r) != 0)
    throw std::runtime_error(std::string("tx: ") + (errno == ENOTTY   ? "this mt-wifi-sdr module has no transmit stream yet"
                                                 : errno == ERANGE ? "this mt-wifi-sdr module is too old for " + std::to_string(hz / 1000000) + " MHz"
                                                                   : std::strerror(errno)));
}

long Receiver::tx_write(const int16_t *iq, size_t n, long timeout_us) {
  pollfd p{_mt_fd, POLLOUT, 0}; // (a write of 131072 samples doesn't wait after POLLOUT)
  if (::poll(&p, 1, static_cast<int>((std::clamp(timeout_us, 0L, 1000000000L) + 999) / 1000)) <= 0)
    return 0;
  const ssize_t w = ::write(_mt_fd, iq, std::min(n, size_t{131072}) * 4);
  return w >= 0 ? static_cast<long>(w / 4) : errno == EINTR ? 0 : -1;
}

TxResult Receiver::tx_stop() {
  mt7921_sdr_tx_result t{};
  if (::ioctl(_mt_fd, MT7921_SDR_TX_STOP, &t) != 0 && errno != EINTR)
    t.end = 0; // (the results may be filled in)
  return {t.samples, t.end, t.gaps};
}

void Receiver::mt_worker() {
  struct Done {
    Receiver *r;
    ~Done() {
      std::lock_guard<std::mutex> l(r->_m);
      r->_st.running = false;
    }
  } done{this};
  raise_worker_priority();
  const MtChip &chip = mt_chip(_caps.pid);
  constexpr size_t kBank = Stream8822b::kBankSamples;
  std::vector<uint64_t> bank(kBank);
  std::vector<uint32_t> buf(1 << 18); // 1 MiB a read
  int consecutive_faults = 0;
  const auto fault = [&](const std::string &why, bool lost) {
    std::lock_guard<std::mutex> l(_m);
    _st.restarts++;
    _st.last_fault = why;
    _st.error = why;
    if (lost) {
      _st.state = RxState::Lost;
      _st.gave_up = RxGaveUp::AdapterLost;
    } else if (++consecutive_faults >= 5) {
      _st.state = RxState::Error;
      _st.gave_up = RxGaveUp::StreamFailing;
    } else {
      _st.state = RxState::Starting;
    }
    return lost || consecutive_faults >= 5;
  };
  // Both chains: the card's words alternate chain 0, chain 1 from a START on, and reads may end on either.
  // odd: the next word the card sends is chain 1's (kept across a retune, cleared by a stop).
  bool odd = false;
  int run_rate = 0; // rate_sel of the running stream
  uint64_t got = 0; // bytes read of it
  // After a retune on the running stream: throw away what the card sent before it and while the synthesizer
  // settled, until a read comes back short (the reader has caught up; gapped, where every read ends at a break:
  // until nothing more waits) and at least 2 ms have passed. Counts
  // the words, so the chains stay in step. A grid step: also until its slot starts (until, steady_now(); 0: none).
  // info0: the card's loss counters when nothing that is still to be delivered was lost yet (a START zeroes them).
  // Read before a read, not after: a loss in between would be taken for one among the samples thrown away.
  mt7921_sdr_info info0{};
  const auto discard = [&](double until, double ahead) {
    const auto end = clk::now() + std::chrono::milliseconds(2);
    // (a host that can't catch up goes on after a second: its loss then shows)
    for (bool caught_up = false; clk::now() < end + std::chrono::seconds(caught_up ? 0 : 1) ||
                                 (until > 0 && steady_now() < until && _active && !_restart && !clock_stepped(ahead));) {
      pollfd p{_mt_fd, POLLIN, 0};
      if (::poll(&p, 1, 5) <= 0 || !(p.revents & POLLIN)) {
        caught_up = true;
        continue;
      }
      ::ioctl(_mt_fd, MT7921_SDR_INFO, &info0);
      const ssize_t n = ::read(_mt_fd, buf.data(), buf.size() * 4);
      if (n < 0 && errno != EINTR && errno != EAGAIN)
        break;
      if (n > 0) {
        odd ^= (n / 4) & 1;
        got += static_cast<uint64_t>(n);
        caught_up = run_rate < _caps.min_rate_sel ? ::poll(&p, 1, 0) == 0 : static_cast<size_t>(n) < buf.size() * 4;
      }
    }
  };
  const auto stop_drain = [&] {
    ::ioctl(_mt_fd, MT7921_SDR_STOP);
    for (pollfd p{_mt_fd, POLLIN, 0}; ::poll(&p, 1, 0) > 0 && (p.revents & POLLIN);)
      if (::read(_mt_fd, buf.data(), buf.size() * 4) <= 0)
        break;
    odd = false;
  };
  // The running stream (running: started and not stopped since), as last started or retuned
  bool running = false;
  mt7921_sdr_gain run_gain{};
  int run_band = -1;
  uint32_t run_chain = 0;
  double run_centre = 0;
  uint64_t seq = 0;
  const auto next_step = [&](uint32_t id) { // of a dwell sweep; id: the sweep the finished step belongs to
    std::lock_guard<std::mutex> l(_m);
    if (_sweep_id == id && !_sweep.empty() && ++_sweep_step >= _sweep.size()) {
      _sweep_step = 0;
      _sweep_pass++;
    }
  };
  while (_active) {
    for (;;) { // let a burst of setter calls settle
      clk::time_point last;
      {
        std::lock_guard<std::mutex> l(_m);
        last = _last_change;
      }
      if (!_active || clk::now() - last >= std::chrono::milliseconds(30))
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!_active)
      break;
    _restart = false;
    RxSettings cur;
    uint32_t gen, cfg, pass = 0, sweep_id = 0;
    int step = -1;
    double dwell_s = 0, gap_s = 0;
    bool grid = false;
    double slot_start = 0, slot_end = 0, ahead = 0; // grid: when this step listens (steady_now()), as in Receiver::worker
    {
      std::lock_guard<std::mutex> l(_m);
      cur = _set;
      if (!_sweep.empty()) {
        if (_grid.period_s > 0) {
          grid = true;
          const int64_t n = _grid.slot_at(utc_now(), _gap_s, SweepGrid::kMinListen, &slot_start);
          const auto len = static_cast<int64_t>(_sweep.size());
          _sweep_step = static_cast<size_t>(n % len);
          _sweep_pass = static_cast<uint32_t>(n / len);
          ahead = utc_ahead(); // (a step of the system clock does not stretch or cut a slot that has begun)
          slot_start -= ahead;
          slot_end = _grid.t0_utc + static_cast<double>(n + 1) * _grid.period_s - _gap_s - ahead;
        }
        step = static_cast<int>(_sweep_step % _sweep.size());
        cur.freq = _sweep[step];
        pass = _sweep_pass;
        sweep_id = _sweep_id;
        dwell_s = _dwell_s;
        gap_s = _gap_s;
      }
      gen = ++_gen;
      note_gen(gen);
      _recentre_at = {}; // (this run starts at the nearest centre)
      cfg = _cfg;
      _st.state = RxState::Starting;
      _st.step = step;
      _st.pass = pass;
    }
    const int width = width_of(cur, false);
    const int ch = channel_for(cur.freq, width, true);
    const double centre = centre_of(ch);
    const bool both = cur.rate_sel >= 1, gapped = cur.rate_sel < _caps.min_rate_sel;
    const double fs = rate_of(cur.rate_sel);
    const int band = mt_band(chip, centre);
    if (band < 0) {
      if (running)
        stop_drain();
      running = false;
      {
        std::lock_guard<std::mutex> l(_m);
        _st.state = RxState::Error;
        _st.error = std::string(chip.name) + ": centre " + std::to_string(static_cast<int>(centre / 1e6)) + " MHz is outside its bands (";
        for (const MtChip::Band &b : chip.bands)
          _st.error += std::to_string(std::lround(b.lo)) + "-" + std::to_string(std::lround(b.hi)) + (&b == &chip.bands.back() ? " MHz)" : ", ");
        _st.cfg = cfg;
      }
      const auto t0 = clk::now();
      const auto over = [&] {
        return step >= 0 && (grid ? steady_now() >= slot_end || clock_stepped(ahead) : clk::now() - t0 >= std::chrono::duration<double>(dwell_s + gap_s));
      };
      do {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      } while (_active && !_restart && !over());
      if (_active && !_restart && !grid)
        next_step(sweep_id);
      continue;
    }
    const MtGain g = mt_gain(chip, cur.gain_db);
    const mt7921_sdr_gain gs{cur.agc ? 0u : 1u, static_cast<uint32_t>(g.lna), static_cast<uint32_t>(g.lpf), 0};
    const uint32_t chain = both ? 2 : cur.chain == 1 ? 1 : 0;
    const bool same_gain = gs.manual == run_gain.manual && (!gs.manual || (gs.lna == run_gain.lna && gs.lpf == run_gain.lpf));
    bool ok = true, retuned = false;
    if (running && run_rate == cur.rate_sel && run_band == band && run_chain == chain && same_gain) {
      // the same rate, band, chain and gain: retune the running stream (if the centre moved at all)
      if (centre != run_centre) {
        const uint64_t hz = static_cast<uint64_t>(std::llround(centre));
        ok = retuned = ::ioctl(_mt_fd, MT7921_SDR_TUNE, &hz) == 0;
      }
    } else {
      if (running)
        stop_drain();
      running = false;
      const mt7921_sdr_start st{static_cast<uint32_t>(std::lround(fs / 1e6)), static_cast<uint32_t>(std::lround(centre / 1e6))};
      ok = ::ioctl(_mt_fd, MT7921_SDR_CHAIN, &chain) == 0 && ::ioctl(_mt_fd, MT7921_SDR_GAIN, &gs) == 0 &&
           ::ioctl(_mt_fd, MT7921_SDR_START, &st) == 0;
      info0 = {};
      got = 0;
    }
    if (!ok) {
      const int e = errno;
      if (running)
        stop_drain();
      running = false;
      if (fault(std::string(chip.name) + " start / change failed: " + std::strerror(e), e == ENODEV))
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      continue;
    }
    running = true;
    run_rate = cur.rate_sel;
    run_band = band;
    run_chain = chain;
    run_gain = gs;
    run_centre = centre;
    if (retuned || grid)
      discard(slot_start, ahead);
    if (grid && (!_active || _restart || clock_stepped(ahead)))
      continue; // stopped or changed while waiting: take the slot again from the top
    BankMeta meta;
    meta.gen = gen;
    meta.cfg = cfg;
    meta.fs = fs;
    meta.centre_hz = centre;
    meta.shift_hz = cur.freq - centre;
    meta.paths = both ? 2 : 1;
    meta.chain = chain == 1;
    meta.gapped = gapped;
    meta.step = step;
    meta.pass = pass;
    meta.gain_db = cur.agc ? -1 : g.db;
    const double bank_s = static_cast<double>(kBank) / fs;
    CaptureClock cc(bank_s, gapped);
    double at = 0; // the last bank's stamp
    {
      std::lock_guard<std::mutex> l(_m);
      _st.state = RxState::Streaming;
      _st.error.clear();
      _st.gen = gen;
      _st.cfg = cfg;
      _st.channel = ch;
      _st.width = width;
      _st.centre_hz = centre;
      _st.fs = fs;
      _st.gapped = gapped;
    }
    _hw_channel = ch;
    _hw_width = width;
    uint64_t run_banks = 0;
    size_t fill = 0;
    uint32_t piece = 0; // gapped: the one the bank being filled is from
    bool fresh = true;  // ... no bank of it has gone out yet
    bool skip_b = both && odd; // a chain 1 word whose chain 0 word went before this run: dropped
    uint32_t half = 0;         // both chains: the chain 0 word of the pair being read (odd set)
    std::string why;
    bool lost = false;
    const auto t_start = clk::now();
    auto t_data = t_start;
    bool step_done = false, behind = false; // (behind: the last read left samples waiting)
    while (_active && !_restart && !step_done) {
      if (step >= 0 && !grid && clk::now() - t_start >= std::chrono::duration<double>(dwell_s)) {
        step_done = true;
        break;
      }
      if (!gapped && step < 0 && !behind)
        rx_rest();
      pollfd p{_mt_fd, POLLIN, 0};
      const int pr = ::poll(&p, 1, 50);
      if (pr < 0 && errno != EINTR) {
        why = std::string("poll: ") + std::strerror(errno);
        break;
      }
      if (pr <= 0 || !(p.revents & POLLIN)) {
        if (p.revents & (POLLERR | POLLHUP)) {
          why = "device gone";
          lost = true;
          break;
        }
        if (clk::now() - t_data > std::chrono::seconds(1)) {
          why = "no samples for 1 s";
          break;
        }
        continue;
      }
      const ssize_t n = ::read(_mt_fd, buf.data(), buf.size() * 4);
      if (n < 0) {
        if (errno == EINTR || errno == EAGAIN)
          continue;
        why = std::string("read: ") + std::strerror(errno);
        lost = errno == ENODEV;
        break;
      }
      t_data = clk::now();
      const double arrival = steady_now(); // (before INFO: a pause between the two then makes no stamp late)
      got += static_cast<uint64_t>(n);
      behind = static_cast<size_t>(n) == buf.size() * 4;
      if (gapped) {
        uint32_t now = 0;
        if (::ioctl(_mt_fd, MT7921_SDR_BREAKS, &now) != 0 || now != piece)
          fill = 0, fresh = true;
        piece = now;
      }
      // The card's own loss counters, before anything of this read goes out: what follows a loss is not continuous.
      // (gapped: the device's gaps are part of it)
      mt7921_sdr_info info{};
      if (::ioctl(_mt_fd, MT7921_SDR_INFO, &info) == 0 &&
          (info.drops != info0.drops || info.seq_gaps != info0.seq_gaps || (!gapped && info.dev_gaps != info0.dev_gaps))) {
        why = "samples lost (drops " + std::to_string(info.drops - info0.drops) + " B, seq gaps " +
              std::to_string(info.seq_gaps - info0.seq_gaps) + ", device gaps " +
              std::to_string(info.dev_gaps - info0.dev_gaps) + ")";
        break;
      }
      // gapped: bytes that arrived after this read's and still wait (the module counts 32 bits of 8 KiB packets)
      const double waiting = static_cast<double>((info.bytes - info.drops - got) % (1ull << 45));
      const size_t words = static_cast<size_t>(n) / 4;
      for (size_t i = 0; i < words; i++) {
        const uint32_t w = buf[i];
        if (both) {
          odd = !odd;
          if (skip_b) {
            skip_b = false;
            continue;
          }
          if (odd) {
            half = w;
            continue;
          }
          bank[fill++] = mt_iq12(half) | (mt_iq12(w) << 24);
        } else {
          bank[fill++] = mt_iq12(w);
        }
        if (fill == kBank) {
          fill = 0;
          if (!gapped) {
            at = cc.stamp(arrival, static_cast<double>(words - 1 - i) / (both ? 2 : 1) / fs * 1e6, 0); // (less what came after it)
          } else { // a bank follows the one before; a piece's first by its arrival (what came after it took its time too)
            at += bank_s;
            if (fresh)
              at = std::max(at, cc.stamp(arrival, (waiting + 4. * static_cast<double>(words - 1 - i)) / kMtGappedBps * 1e6, 0));
            fresh = false;
          }
          meta.t_utc = at + utc_ahead();
          if (grid && at >= slot_end && !step_done) { // captured after the step's slot: not this step's
            step_done = true;
            if (run_banks == 0) {
              std::lock_guard<std::mutex> l(_m);
              _st.late_steps++;
            }
          }
          if (step_done) // (the rest of this read is only counted, so the chains stay in step)
            continue;
          meta.seq = seq++;
          run_banks++;
          {
            std::lock_guard<std::mutex> l(_m);
            _st.banks++;
            // As in Receiver::worker: the shift follows a frequency change that needs no restart, and once such
            // changes stop, the run moves to the nearest centre.
            if (step < 0 && _cfg == cfg) // (else it stays: banks of this read may still go out after a hardware change)
              meta.shift_hz = _set.freq - centre;
            if (_recentre_at != clk::time_point{} && clk::now() >= _recentre_at) {
              _recentre_at = {};
              _cfg++;
              _restart = true;
            }
          }
          _sink(reinterpret_cast<const uint8_t *>(bank.data()), kBank * 8, meta);
          step_done = grid && at + bank_s >= slot_end;
        }
      }
    }
    if (step_done && !grid)
      next_step(sweep_id);
    if (step_done && !grid && gap_s > 0 && !_restart && _active) { // the gap: the card idle
      stop_drain();
      running = false;
      std::this_thread::sleep_for(std::chrono::duration<double>(gap_s));
    }
    if (why.empty()) {
      consecutive_faults = 0;
      continue; // next sweep step, settings change or stop
    }
    stop_drain();
    running = false;
    if (run_banks > 0) // it ran: count this fault as the first of a new row
      consecutive_faults = 0;
    if (fault("stream fault (restarting): " + why, lost))
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (running)
    stop_drain();
}

double Receiver::applied_gain_db(const RxSettings &s) const {
  if (s.agc)
    return -1;
  if (_mt_fd >= 0)
    return mt_gain(mt_chip(_caps.pid), s.gain_db).db;
  return gain_of(igi_for(s.gain_db, _caps.cu), _caps.cu);
}

#else

void Receiver::mt_open(uint16_t) { throw OpenError(OpenError::NotFound, "MT7922 / MT7921: Linux only"); }
void Receiver::mt_worker() {}
std::vector<double> Receiver::tx_frequencies() const { return {}; }
void Receiver::tx_start(double, double, uint32_t, double) { throw std::runtime_error("tx: MT7922 on Linux only"); }
long Receiver::tx_write(const int16_t *, size_t, long) { return -1; }
TxResult Receiver::tx_stop() { return {}; }
double Receiver::applied_gain_db(const RxSettings &s) const {
  return s.agc ? -1 : gain_of(igi_for(s.gain_db, _caps.cu), _caps.cu);
}

#endif

} // namespace wsdr
