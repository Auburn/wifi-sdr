// SPDX-License-Identifier: GPL-2.0-only
// pk48: lossless packing of the LA words for recordings (README "Recording format").
//
// A word carries 12-bit signed samples at fixed bit positions, per chip (the layouts below). Mostly
// receiver noise, so general compressors gain little over the samples' own entropy (zstd -1 on 8812BU
// words: 2.5x). Per bank, each field of the layout is cut into blocks of 32 samples; a block stores its
// values at the bit width of its largest one (one nibble per block), LSB first. 32 x w bits is 4w bytes,
// so every block starts on a byte. Sample fields are zigzagged; flag fields are XORed with the bank's
// most common value (stored once per bank), so a constant tag costs nothing.
//
// Layouts (measured, evidence/pk48.txt):
//   0  RTL8822B: I/Q path A [11:0]/[23:12], path B (dma 4/5) [35:24]/[47:36]; [63:48] were zero in every
//      word, and a bank with any of them set is stored raw
//   1  RTL8822C: I/Q path A [11:0]/[23:12], path B [55:44]/[43:32]; flags [31:24] (receive state, non-zero
//      in frames with CCA on) and [63:56] (0x20 in every word, more bits under AGC)
//
// File: a 12-byte header ("PK48", u16 version 2, u16 layout, u32 words per bank; version 1 is layout 0),
// then the banks. Per bank: u32 header, bit 31 = raw (the 8*n bytes of words follow unchanged), bits
// [30:0] = the payload's length. A bank that would not pack below 8*n bytes is stored raw, so a packed
// payload is always under 8*n bytes. Packed payload: one base byte per flag field, the nfields*n/32 widths as
// nibbles (field-major, block order, low nibble first), then the blocks in the same order.
// Little-endian throughout (the host's).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace wsdr::pk48 {

constexpr size_t kBlock = 32;
constexpr uint32_t kRaw = 0x80000000u;
constexpr size_t kFileHeader = 12;
constexpr uint16_t kVersion = 2;

struct Field {
  uint8_t shift, bits;
  bool flags; // XOR with the bank's base; else a signed sample, zigzagged
};
struct Layout {
  int nfields;
  Field f[6];
  uint64_t spare; // bits no field covers: a bank with any of them set is stored raw
  constexpr size_t nflags() const { // base bytes per packed bank
    size_t k = 0;
    for (int i = 0; i < nfields; i++)
      k += f[i].flags;
    return k;
  }
};
constexpr Layout kLayouts[] = {
    {4, {{0, 12, false}, {12, 12, false}, {24, 12, false}, {36, 12, false}}, 0xFFFF000000000000ull},
    {6, {{0, 12, false}, {12, 12, false}, {44, 12, false}, {32, 12, false}, {24, 8, true}, {56, 8, true}}, 0},
};
constexpr uint16_t kLayouts_n = sizeof kLayouts / sizeof kLayouts[0];
inline uint16_t layout_for(bool cu) { return cu ? 1 : 0; }

inline size_t max_bytes(size_t n) { return 4 + 8 * n; }
inline size_t bank_bytes(uint32_t hdr) { return 4 + (hdr & ~kRaw); } // a bank on disk, its header included

inline void file_header(uint8_t *out, uint32_t n, uint16_t layout) {
  std::memcpy(out, "PK48", 4);
  const uint16_t v[2] = {kVersion, layout};
  std::memcpy(out + 4, v, 4);
  std::memcpy(out + 8, &n, 4);
}

// The words per bank (and the layout), or 0 if `in` is not a pk48 file this code reads.
inline uint32_t read_file_header(const uint8_t *in, size_t len, uint16_t *layout) {
  uint16_t v[2];
  uint32_t n;
  if (len < kFileHeader || std::memcmp(in, "PK48", 4))
    return 0;
  std::memcpy(v, in + 4, 4);
  std::memcpy(&n, in + 8, 4);
  if (v[0] == 1) // version 1: layout 0, the u16 was 0
    v[1] = 0;
  if ((v[0] != 1 && v[0] != kVersion) || v[1] >= kLayouts_n || !n || n % kBlock)
    return 0;
  *layout = v[1];
  return n;
}

inline uint32_t zig(uint32_t v, int bits) { // a `bits`-wide two's complement value
  const uint32_t m = (1u << bits) - 1, sign = 1u << (bits - 1);
  return ((v << 1) & m) ^ (v & sign ? m : 0);
}
inline uint32_t unzig(uint32_t z, int bits) {
  const uint32_t m = (1u << bits) - 1;
  return ((z >> 1) ^ (z & 1 ? m : 0)) & m;
}

inline size_t store_raw(const uint8_t *in, size_t n, uint8_t *out) {
  const uint32_t h = kRaw | static_cast<uint32_t>(8 * n);
  std::memcpy(out, &h, 4);
  std::memcpy(out + 4, in, 8 * n);
  return 4 + 8 * n;
}

// n words (a multiple of 32) at `in` -> bank header + payload at `out` (max_bytes(n)); returns the bytes.
inline size_t encode(const uint8_t *in, size_t n, uint8_t *out, uint16_t layout) {
  const Layout &L = kLayouts[layout];
  thread_local std::vector<uint16_t> zs;
  thread_local std::vector<uint64_t> ws;
  zs.resize(L.nfields * n);
  ws.resize(n);
  std::memcpy(ws.data(), in, 8 * n);
  uint64_t spare = 0;
  for (size_t i = 0; i < n; i++)
    spare |= ws[i] & L.spare;
  if (spare)
    return store_raw(in, n, out);
  uint8_t bases[6], *pb = bases;
  for (int f = 0; f < L.nfields; f++) {
    const Field &F = L.f[f];
    const uint32_t m = (1u << F.bits) - 1;
    uint16_t *z = zs.data() + f * n;
    if (F.flags) { // base: the bank's most common value
      uint32_t hist[256] = {};
      for (size_t i = 0; i < n; i++)
        hist[(ws[i] >> F.shift) & m]++;
      uint8_t base = 0;
      for (int v = 1; v < 256; v++)
        if (hist[v] > hist[base])
          base = static_cast<uint8_t>(v);
      *pb++ = base;
      for (size_t i = 0; i < n; i++)
        z[i] = static_cast<uint16_t>(((ws[i] >> F.shift) & m) ^ base);
    } else {
      for (size_t i = 0; i < n; i++)
        z[i] = static_cast<uint16_t>(zig(static_cast<uint32_t>(ws[i] >> F.shift) & m, F.bits));
    }
  }
  // the widths first: a bank that would not pack below 8n bytes (words unlike the layout's) is stored raw
  const size_t nb = L.nfields * n / kBlock, nbase = L.nflags();
  uint8_t *p = out + 4, *wid = p + nbase;
  std::memset(wid, 0, nb / 2);
  size_t len = nbase + nb / 2;
  for (size_t b = 0; b < nb; b++) {
    const uint16_t *z = zs.data() + b * kBlock;
    uint32_t o = 0;
    for (size_t j = 0; j < kBlock; j++)
      o |= z[j];
    const int w = o ? 32 - __builtin_clz(o) : 0;
    wid[b / 2] |= static_cast<uint8_t>(w << (4 * (b & 1)));
    len += 4 * w;
  }
  if (len >= 8 * n)
    return store_raw(in, n, out);
  std::memcpy(p, bases, nbase);
  p = wid + nb / 2;
  for (size_t b = 0; b < nb; b++) {
    const uint16_t *z = zs.data() + b * kBlock;
    const int w = (wid[b / 2] >> (4 * (b & 1))) & 15;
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
inline size_t decode(const uint8_t *in, size_t avail, size_t n, uint8_t *out, uint16_t layout) {
  const Layout &L = kLayouts[layout];
  uint32_t h;
  if (avail < 4)
    return 0;
  std::memcpy(&h, in, 4);
  const size_t len = h & ~kRaw, nb = L.nfields * n / kBlock;
  if (4 + len > avail)
    return 0;
  if (h & kRaw) {
    if (len != 8 * n)
      return 0;
    std::memcpy(out, in + 4, len);
    return 4 + len;
  }
  const size_t nbase = L.nflags();
  if (len < nbase + nb / 2 || len >= 8 * n)
    return 0;
  thread_local std::vector<uint16_t> zs;
  zs.resize(L.nfields * n);
  const uint8_t *base = in + 4, *wid = base + nbase, *p = wid + nb / 2, *end = in + 4 + len;
  for (size_t b = 0; b < nb; b++) {
    const int w = (wid[b / 2] >> (4 * (b & 1))) & 15;
    uint16_t *z = zs.data() + b * kBlock;
    if (w > L.f[b / (n / kBlock)].bits || p + 4 * w > end)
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
      z[j] = static_cast<uint16_t>(static_cast<uint32_t>(acc) & mask);
      acc >>= w;
      bits -= w;
    }
  }
  thread_local std::vector<uint64_t> ws;
  ws.assign(n, 0);
  for (int f = 0, k = 0; f < L.nfields; f++) {
    const Field &F = L.f[f];
    const uint16_t *z = zs.data() + f * n;
    if (F.flags) {
      const uint32_t x = base[k++];
      for (size_t i = 0; i < n; i++)
        ws[i] |= uint64_t(z[i] ^ x) << F.shift;
    } else {
      for (size_t i = 0; i < n; i++)
        ws[i] |= uint64_t(unzig(z[i], F.bits)) << F.shift;
    }
  }
  std::memcpy(out, ws.data(), 8 * n);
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
