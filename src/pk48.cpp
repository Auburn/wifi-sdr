// SPDX-License-Identifier: GPL-2.0-only
// libpk48.so: the pk48 index and decoder for tools/pk48.py (ctypes; it falls back to numpy without it).
#include "pk48.h"

extern "C" {
size_t pk48_index(const uint8_t *buf, size_t len, int64_t *offs, uint8_t *raw, size_t max) {
  return wsdr::pk48::index(buf, len, offs, raw, max);
}

// nbanks banks of n words in `layout`; offs[k] is bank k's header offset in buf (len bytes). Returns the
// banks decoded before the first malformed one.
size_t pk48_decode_banks(const uint8_t *buf, size_t len, const int64_t *offs, size_t nbanks, size_t n, uint16_t layout,
                         uint8_t *out) {
  if (layout >= wsdr::pk48::kLayouts_n)
    return 0;
  for (size_t k = 0; k < nbanks; k++) {
    const size_t o = static_cast<size_t>(offs[k]);
    if (o > len || !wsdr::pk48::decode(buf + o, len - o, n, out + 8 * n * k, layout))
      return k;
  }
  return nbanks;
}
}
