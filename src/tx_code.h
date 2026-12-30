// Kod pilota do ponownego nadania: zapis w kluczu urządzenia i impulsy.
// Bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

struct FixedCode {
  uint32_t code = 0;     // 24 bity
  uint16_t shortUs = 0;  // krótki impuls
  uint16_t longUs = 0;   // długi impuls
  uint16_t gapUs = 0;    // przerwa synchronizacji
};

constexpr int TX_BITS = 24;
constexpr int TX_REPEATS = 8;
constexpr int TX_SYMBOLS = 1 + TX_REPEATS * (TX_BITS + 1);

constexpr bool fixedCodeOk(const FixedCode &c) {
  return c.code > 0 && c.code < 0xFFFFFF && c.shortUs >= 80 &&
         c.shortUs <= 1200 && c.longUs >= c.shortUs + c.shortUs / 2 &&
         c.longUs <= 4000 && c.gapUs >= 3000 && c.gapUs <= 32000;
}

// "TX/1A2B38/350/1050/10850" (najwyżej 27 znaków)
constexpr bool parseTxKey(const char *k, FixedCode *out) {
  if (k[0] != 'T' || k[1] != 'X' || k[2] != '/') return false;
  k += 3;
  uint32_t v[4] = {};
  for (int part = 0; part < 4; part++) {
    int n = 0;
    uint32_t base = part == 0 ? 16 : 10;
    for (; *k && *k != '/'; k++, n++) {
      uint32_t d = *k >= '0' && *k <= '9'                 ? *k - '0'
                   : base == 16 && *k >= 'A' && *k <= 'F' ? *k - 'A' + 10
                                                          : 99;
      if (d == 99 || n >= 6) return false;
      v[part] = v[part] * base + d;
    }
    if (n == 0) return false;
    if (part < 3 && *k++ != '/') return false;
  }
  if (*k || v[1] > 65535 || v[2] > 65535 || v[3] > 65535) return false;
  out->code = v[0];
  out->shortUs = static_cast<uint16_t>(v[1]);
  out->longUs = static_cast<uint16_t>(v[2]);
  out->gapUs = static_cast<uint16_t>(v[3]);
  return fixedCodeOk(*out);
}

// put(i, czas_włączenia, czas_wyłączenia) dla TX_SYMBOLS symboli
template <class Put>
constexpr void makePulses(const FixedCode &c, Put put) {
  int n = 0;
  put(n++, c.shortUs, c.gapUs);
  for (int r = 0; r < TX_REPEATS; r++) {
    for (int b = TX_BITS - 1; b >= 0; b--) {
      bool one = c.code >> b & 1;
      put(n++, one ? c.longUs : c.shortUs, one ? c.shortUs : c.longUs);
    }
    put(n++, c.shortUs, c.gapUs);
  }
}

}  // namespace Gw
