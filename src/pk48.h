// SPDX-License-Identifier: GPL-2.0-only
// pk48: lossless packing of the LA words for recordings (README "Recording format").
//
// A word carries four 12-bit signed fields in bits [47:0] (path A I/Q, path B I/Q with dma 4/5); bits
// [63:48] were zero in every word of a 3-s AB recording. Mostly receiver noise, so general compressors
// gain little over the field's own entropy (zstd -1 on the words: 2.5x). Per bank, each field is cut
// into blocks of 32 samples; a block stores its zigzagged values at the bit width of its largest one
// (0-12, one nibble per block), LSB first. 32 x w bits is 4w bytes, so every block starts on a byte.
//
// File: a 12-byte header ("PK48", u16 version 1, u16 0, u32 words per bank), then the banks. Per bank: u32
// header, bit 31 = raw (the 8*n bytes of words follow unchanged: a bank with any bit of [63:48] set),
// bits [30:0] = the payload's length. Packed payload: the 4*n/32 widths as nibbles (field-major, block
// order, low nibble first), then the blocks in the same order. Little-endian throughout (the host's).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace wsdr::pk48 {

constexpr size_t kBlock = 32;
constexpr int kFields = 4;
constexpr uint32_t kRaw = 0x80000000u;
constexpr size_t kFileHeader = 12;
constexpr uint16_t kVersion = 1;

inline size_t max_bytes(size_t n) { return 4 + 8 * n; }
inline size_t bank_bytes(uint32_t hdr) { return 4 + (hdr & ~kRaw); } // a bank on disk, its header included

inline void file_header(uint8_t *out, uint32_t n) {
  std::memcpy(out, "PK48", 4);
  const uint16_t v[2] = {kVersion, 0};
  std::memcpy(out + 4, v, 4);
  std::memcpy(out + 8, &n, 4);
}

// The words per bank, or 0 if `in` is not a pk48 file this code reads.
inline uint32_t read_file_header(const uint8_t *in, size_t len) {
  uint16_t v;
  uint32_t n;
  if (len < kFileHeader || std::memcmp(in, "PK48", 4))
    return 0;
  std::memcpy(&v, in + 4, 2);
  std::memcpy(&n, in + 8, 4);
  return v == kVersion && n && n % kBlock == 0 ? n : 0;
}

inline uint32_t zig12(uint32_t v) { return ((v << 1) & 0xFFE) ^ (v & 0x800 ? 0xFFF : 0); }
inline uint32_t unzig12(uint32_t z) { return ((z >> 1) ^ (z & 1 ? 0xFFF : 0)) & 0xFFF; }

// n words (a multiple of 32) at `in` -> bank header + payload at `out` (max_bytes(n)); returns the bytes.
inline size_t encode(const uint8_t *in, size_t n, uint8_t *out) {
  thread_local std::vector<uint16_t> zs;
  zs.resize(kFields * n);
  uint64_t hi = 0;
  for (size_t i = 0; i < n; i++) {
    uint64_t w;
    std::memcpy(&w, in + 8 * i, 8);
    hi |= w >> 48;
    for (int f = 0; f < kFields; f++)
      zs[f * n + i] = static_cast<uint16_t>(zig12(static_cast<uint32_t>(w >> (12 * f)) & 0xFFF));
  }
  if (hi) {
    const uint32_t h = kRaw | static_cast<uint32_t>(8 * n);
    std::memcpy(out, &h, 4);
    std::memcpy(out + 4, in, 8 * n);
    return 4 + 8 * n;
  }
  const size_t nb = kFields * n / kBlock;
  uint8_t *wid = out + 4, *p = wid + nb / 2;
  std::memset(wid, 0, nb / 2);
  for (size_t b = 0; b < nb; b++) {
    const uint16_t *z = zs.data() + b * kBlock;
    uint32_t o = 0;
    for (size_t j = 0; j < kBlock; j++)
      o |= z[j];
    const int w = o ? 32 - __builtin_clz(o) : 0;
    wid[b / 2] |= static_cast<uint8_t>(w << (4 * (b & 1)));
    uint64_t acc = 0;
    int bits = 0;
    for (size_t j = 0; j < kBlock && w; j++) {
      acc |= uint64_t(z[j]) << bits;
      if ((bits += w) >= 32) {
        const uint32_t lo = static_cast<uint32_t>(acc);
        std::memcpy(p, &lo, 4);
        p += 4;
        acc >>= 32;
        bits -= 32;
      }
    }
  }
  const uint32_t h = static_cast<uint32_t>(p - out - 4);
  std::memcpy(out, &h, 4);
  return p - out;
}

// One bank: header + payload at `in` (avail bytes) -> n words at `out`. Returns the bytes consumed, 0 on a
// malformed or truncated bank.
inline size_t decode(const uint8_t *in, size_t avail, size_t n, uint8_t *out) {
  uint32_t h;
  if (avail < 4)
    return 0;
  std::memcpy(&h, in, 4);
  const size_t len = h & ~kRaw, nb = kFields * n / kBlock;
  if (4 + len > avail)
    return 0;
  if (h & kRaw) {
    if (len != 8 * n)
      return 0;
    std::memcpy(out, in + 4, len);
    return 4 + len;
  }
  if (len < nb / 2)
    return 0;
  thread_local std::vector<uint16_t> zs;
  zs.resize(kFields * n);
  const uint8_t *wid = in + 4, *p = wid + nb / 2, *end = in + 4 + len;
  for (size_t b = 0; b < nb; b++) {
    const int w = (wid[b / 2] >> (4 * (b & 1))) & 15;
    uint16_t *z = zs.data() + b * kBlock;
    if (w > 12 || p + 4 * w > end)
      return 0;
    if (!w) {
      std::memset(z, 0, 2 * kBlock);
      continue;
    }
    const uint32_t mask = (1u << w) - 1;
    uint64_t acc = 0;
    int bits = 0;
    for (size_t j = 0; j < kBlock; j++) {
      if (bits < w) {
        uint32_t lo;
        std::memcpy(&lo, p, 4);
        p += 4;
        acc |= uint64_t(lo) << bits;
        bits += 32;
      }
      z[j] = static_cast<uint16_t>(unzig12(static_cast<uint32_t>(acc) & mask));
      acc >>= w;
      bits -= w;
    }
  }
  const uint16_t *z0 = zs.data(), *z1 = z0 + n, *z2 = z1 + n, *z3 = z2 + n;
  for (size_t i = 0; i < n; i++) {
    const uint64_t word = uint64_t(z0[i]) | uint64_t(z1[i]) << 12 | uint64_t(z2[i]) << 24 | uint64_t(z3[i]) << 36;
    std::memcpy(out + 8 * i, &word, 8);
  }
  return p == end ? 4 + len : 0;
}

// The banks of a whole file (`buf`, len bytes, file header included): each bank's offset and raw flag, up
// to max. Returns the banks found; a truncated last bank (an interrupted run) is left out.
inline size_t index(const uint8_t *buf, size_t len, int64_t *offs, uint8_t *raw, size_t max) {
  size_t k = 0;
  for (size_t o = kFileHeader; k < max && o + 4 <= len; k++) {
    uint32_t h;
    std::memcpy(&h, buf + o, 4);
    if (o + bank_bytes(h) > len)
      break;
    offs[k] = static_cast<int64_t>(o);
    raw[k] = h & kRaw ? 1 : 0;
    o += bank_bytes(h);
  }
  return k;
}

} // namespace wsdr::pk48
