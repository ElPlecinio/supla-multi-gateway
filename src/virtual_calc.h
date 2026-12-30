// Licznik wirtualny: jeden licznik wody minus inne, np. dom = główny - ogród.
// Same obliczenia w litrach, bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

constexpr int kVirtSources = 4;  // pierwszy i do trzech odejmowanych

// Klucz: "Licz/<kanał>-<kanał>...", od pierwszego odejmowane są następne.
// Numery kanałów zostają przy zamianie licznika na nowy, więc klucz jest stały.
struct VirtKey {
  int n = 0;  // 0 = to nie jest poprawny klucz
  int ch[kVirtSources] = {-1, -1, -1, -1};
};

constexpr bool isVirtKey(const char *k) {
  return k[0] == 'L' && k[1] == 'i' && k[2] == 'c' && k[3] == 'z' &&
         k[4] == '/';
}

constexpr VirtKey parseVirtKey(const char *k) {
  if (!isVirtKey(k)) return VirtKey();
  VirtKey r;
  int v = 0;
  int digits = 0;
  for (k += 5;; k++) {
    if (*k >= '0' && *k <= '9' && digits < 3) {
      v = v * 10 + (*k - '0');
      digits++;
      continue;
    }
    if ((*k != '-' && *k) || !digits || r.n == kVirtSources) return VirtKey();
    for (int i = 0; i < r.n; i++) {
      if (r.ch[i] == v) return VirtKey();
    }
    r.ch[r.n++] = v;
    v = digits = 0;
    if (!*k) break;
  }
  return r.n >= 2 ? r : VirtKey();
}

// Wynik powstaje tylko z odczytów nie starszych niż to
constexpr uint32_t kVirtFreshMs = 5 * 60000UL;
// Mniejszy spadek to cofnięcie wody w rurze, większy to inny licznik
constexpr int64_t kVirtSwapL = 1000;

// Rekord zapisany w pliku - nie zmieniać rozmiaru
struct VirtState {
  int32_t ch[kVirtSources] = {-1, -1, -1, -1};
  int64_t offset = 0;  // wynik = offset + pierwszy - pozostałe
  int64_t val[kVirtSources] = {};
  int64_t result = 0;   // ostatni wynik; przed ready stan początkowy
  uint8_t ready = 0;    // offset jest już ustalony
  uint8_t swapped = 0;  // bit i: licznik i właśnie wymieniono
  uint8_t pad[6] = {};
};

class VirtMeter {
 public:
  VirtState s;
  bool urgent = false;  // zmieniło się coś, co trzeba zapisać od razu

  constexpr int sources() const {
    int n = 0;
    while (n < kVirtSources && s.ch[n] >= 0) n++;
    return n;
  }
  constexpr int find(int ch) const {
    for (int i = 0; i < sources(); i++) {
      if (s.ch[i] == ch) return i;
    }
    return -1;
  }

  // Nowy odczyt licznika i. true = jest nowy wynik w s.result. Gdy któryś
  // licznik milczy, wynik stoi, a zaległe zużycie dolicza się po powrocie.
  constexpr bool reading(int i, int64_t litres, uint32_t nowMs) {
    uint8_t bit = 1 << i;
    if (s.ready && ((s.swapped & bit) || litres < s.val[i] - kVirtSwapL)) {
      // Inny licznik: wynik ma iść dalej od tego samego miejsca
      s.offset += i == 0 ? s.val[i] - litres : litres - s.val[i];
      urgent = true;
    }
    if (s.swapped & bit) {
      s.swapped &= ~bit;
      urgent = true;
    }
    s.val[i] = litres;
    fresh |= bit;
    seenMs[i] = nowMs;
    int n = sources();
    if (fresh != (1 << n) - 1) return false;
    for (int k = 0; k < n; k++) {
      if (nowMs - seenMs[k] > kVirtFreshMs) return false;
    }
    fresh = 0;
    int64_t v = s.val[0];
    for (int k = 1; k < n; k++) v -= s.val[k];
    if (!s.ready) {
      s.offset = s.result - v;
      s.ready = 1;
      urgent = true;
    }
    v += s.offset;
    // Odejmowany odczyt bywa nowszy niż pierwszy. Licznik się nie cofa,
    // tylko czeka, aż różnica znów urośnie.
    behind = s.result - v;
    if (v > s.result) s.result = v;
    return true;
  }

  // Odejmowane naliczyły wyraźnie więcej: źle wybrane liczniki
  constexpr bool wrong() const { return behind >= kVirtSwapL; }

 private:
  uint8_t fresh = 0;
  uint32_t seenMs[kVirtSources] = {};
  int64_t behind = 0;
};

}  // namespace Gw
