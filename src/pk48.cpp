// SPDX-License-Identifier: GPL-2.0-only
// libpk48.so: the pk48 decoder for tools/pk48.py (ctypes; it falls back to numpy without it).
#include "pk48.h"

extern "C" {
// nbanks banks of n words; offs[k] is bank k's header offset in buf (len bytes). Returns the banks decoded
// before the first malformed one.
size_t pk48_decode_banks(const uint8_t *buf, size_t len, const int64_t *offs, size_t nbanks, size_t n, uint8_t *out) {
  for (size_t k = 0; k < nbanks; k++) {
    const size_t o = static_cast<size_t>(offs[k]);
    if (o > len || !wsdr::pk48::decode(buf + o, len - o, n, out + 8 * n * k))
      return k;
  }
  return nbanks;
}
}
