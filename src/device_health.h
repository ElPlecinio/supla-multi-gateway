// Ocena urządzenia do kafelka i alarmu: cisza, bateria, kolory, zgodność przy
// zamianie. Same obliczenia, bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

// Czy taki pomiar przychodzi regularnie (numery z ChKind). Pilot, czujnik
// otwarcia, ruch i lokalizator milczą całymi dniami i to jest w porządku.
constexpr bool isPeriodicKind(uint8_t kind) {
  return (kind >= 1 && kind <= 8) || kind == 13;
}

constexpr bool isSilent(bool periodic, uint32_t quietMs, uint32_t limitMs) {
  return periodic && quietMs > limitMs;
}

// ok: -1 = nie wiadomo, pct: -1 = czujnik podaje tylko dobra/słaba
constexpr bool isBatteryLow(int ok, int pct) {
  return ok >= 0 && (ok == 0 || (pct >= 0 && pct < 15));
}

constexpr const char *rangeClass(int pct) {
  return pct >= 40 ? "ok" : pct >= 20 ? "mid" : "bad";
}

constexpr const char *batteryClass(int pct) {
  return pct >= 40 ? "ok" : pct >= 15 ? "mid" : "bad";
}

// "Nexus-TH/123/1" i "Nexus-TH/77/1" to ten sam model z innym numerem
constexpr bool sameModel(const char *a, const char *b) {
  while (*a && *a != '/' && *a == *b) {
    a++;
    b++;
  }
  return *a == '/' && *b == '/';
}

// Czy nowe urządzenie daje wszystkie pomiary (kanały) starego
template <class Kind>
constexpr bool coversKinds(const Kind *now, int nNow, const Kind *old,
                           int nOld) {
  for (int i = 0; i < nOld; i++) {
    bool ok = false;
    for (int j = 0; j < nNow; j++) ok = ok || now[j] == old[i];
    if (!ok) return false;
  }
  return nOld > 0;
}

// "21.4 °C, 45 %" -> "21,4 °C" i "45 %"
constexpr void splitSummary(const char *in, char *head, size_t headSize,
                            char *rest, size_t restSize) {
  auto digit = [](char c) { return c >= '0' && c <= '9'; };
  char *out = head;
  size_t n = 0, max = headSize;
  bool inRest = false;
  for (size_t i = 0; in[i]; i++) {
    if (!inRest && in[i] == ',' && in[i + 1] == ' ') {
      out[n] = '\0';
      out = rest;
      n = 0;
      max = restSize;
      inRest = true;
      i++;
      continue;
    }
    char c = in[i];
    if (c == '.' && i > 0 && digit(in[i - 1]) && digit(in[i + 1])) c = ',';
    if (n + 1 < max) out[n++] = c;
  }
  out[n] = '\0';
  if (!inRest) rest[0] = '\0';
}

}  // namespace Gw
