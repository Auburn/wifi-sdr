// SPDX-License-Identifier: GPL-2.0-only
// The MediaTek cards the mt-wifi-sdr kernel module runs in SDR mode, and what differs between them: bands and gain.
// Both stand behind the same device node (kMt7922Dev). Only the MT7922 has 160 MS/s and transmits.
#pragma once

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "session.h"

namespace wsdr {

struct MtChip {
  uint16_t pid;
  const char *name;
  struct Band {
    double lo, hi; // MHz, of the hardware centre
  };
  std::vector<Band> bands;
  // Gain (dB) over LNA 0 / LPF 0. LPF 9 is below LPF 0 on both, so it is not used.
  std::vector<double> lna_db;
  double lpf_step;
  static constexpr int kLpfMax = 8;
  double gain_max() const { return lna_db.back() + kLpfMax * lpf_step; }
};

inline const MtChip &mt_chip(uint16_t pid) {
  // Measured with a radiated CW at 5805 and 6145 MHz on both chains (mt-wifi-sdr evidence/2026-12-18-gaincal): LNA steps
  // within 1-3 dB between chains and bands, LPF 1.9 dB a step within 0.2 dB.
  static const MtChip mt7922{kPidMt7922, "MT7922", {{2390, 2500}, {5150, 5850}, {5925, 6440}}, {0, 7.6, 13.4, 20.2, 26.1}, 1.9};
  // Measured with access points' beacons at 2412 and 5745 MHz (mt-wifi-sdr evidence/2026-12-20-mt7921), LNA 5 on chain 0 only.
  static const MtChip mt7921{kPidMt7921, "MT7921", {{2390, 2500}, {5150, 5850}}, {0, 8.1, 14.1, 19.8, 26.4, 32.2}, 1.95};
  return pid == kPidMt7921 ? mt7921 : mt7922;
}

struct MtGain {
  int lna, lpf;
  double db;
};
// The most LNA that fits (it gives the best C/N0 per dB, measured on the MT7922), then LPF to the nearest step. From half an LPF
// step below it, so that no two settings give the same dB (LNA 1 is 4 LPF steps): Receiver::set() compares that.
inline MtGain mt_gain(const MtChip &c, double db) {
  db = std::clamp(db, 0.0, c.gain_max());
  int lna = 0;
  while (lna + 1 < static_cast<int>(c.lna_db.size()) && c.lna_db[lna + 1] <= db + c.lpf_step / 2)
    lna++;
  const int lpf = std::clamp(static_cast<int>(std::lround((db - c.lna_db[lna]) / c.lpf_step)), 0, MtChip::kLpfMax);
  return {lna, lpf, c.lna_db[lna] + lpf * c.lpf_step};
}

// The card's band (an index into bands) for a centre, or -1
inline int mt_band(const MtChip &c, double centre_hz) {
  for (size_t i = 0; i < c.bands.size(); i++)
    if (centre_hz >= c.bands[i].lo * 1e6 && centre_hz <= c.bands[i].hi * 1e6)
      return static_cast<int>(i);
  return -1;
}

// Which card is in SDR mode: kPidMt7922, kPidMt7921, or 0 (none). By the PCI id of the card the module drives; opens nothing.
inline uint16_t mt_card_pid(const std::string &dev = kMt7922Dev, const std::string &driver = "/sys/bus/pci/drivers/mt7921e") {
  std::error_code ec;
  if (!std::filesystem::exists(dev, ec))
    return 0;
  for (std::filesystem::directory_iterator it(driver, ec), end; !ec && it != end; it.increment(ec)) {
    std::string id;
    if (std::getline(std::ifstream(it->path() / "device"), id) && (id == "0x7961" || id == "0x0608")) // (0x0608: the MT7921K)
      return kPidMt7921;
  }
  return kPidMt7922;
}

} // namespace wsdr
