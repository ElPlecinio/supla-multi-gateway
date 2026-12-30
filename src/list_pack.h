// Pakowanie kopii listy: ciąg zer to 0 i liczba zer. Rekordy są w większości
// puste, więc duża lista mieści się w małej pamięci ustawień (NVS, 20 KB).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

// Najgorszy przypadek: co drugi bajt to pojedyncze zero
constexpr size_t packedMax(size_t len) { return len + len / 2 + 2; }

// Zwraca długość wyniku, 0 = nie mieści się
constexpr size_t packList(const uint8_t *in, size_t len, uint8_t *out,
                          size_t max) {
  size_t o = 0;
  for (size_t i = 0; i < len;) {
    if (in[i] != 0) {
      if (o >= max) return 0;
      out[o++] = in[i++];
      continue;
    }
    size_t run = 0;
    while (i < len && in[i] == 0 && run < 255) {
      run++;
      i++;
    }
    if (o + 2 > max) return 0;
    out[o++] = 0;
    out[o++] = static_cast<uint8_t>(run);
  }
  return o;
}

// 0 = uszkodzone albo za długie
constexpr size_t unpackList(const uint8_t *in, size_t len, uint8_t *out,
                            size_t max) {
  size_t o = 0;
  for (size_t i = 0; i < len; i++) {
    if (in[i] != 0) {
      if (o >= max) return 0;
      out[o++] = in[i];
      continue;
    }
    if (++i >= len || in[i] == 0 || o + in[i] > max) return 0;
    for (int n = in[i]; n > 0; n--) out[o++] = 0;
  }
  return o;
}

}  // namespace Gw
