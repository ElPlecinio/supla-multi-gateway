// "Kiedyś widziane": ostatnio słyszane urządzenia, których nie dodano.
// Działania na tablicy bez sprzętu; zapis jest w seen_list.cpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

#include "block_list.h"
#include "config.h"

namespace Gw {

// Rekord zapisany w pliku - nie zmieniać rozmiaru
struct SeenRec {
  char key[RF_KEY_MAX + 1] = {};
  char label[40] = {};
  char summary[127] = {};  // ostatni odczyt
  uint32_t first = 0;      // sekundy od 1970
  uint32_t last = 0;
  uint32_t frames = 0;
  uint16_t band = 0;
  int16_t rssi = 0;
};

constexpr int seenFind(const SeenRec *l, int n, const char *key) {
  for (int i = 0; i < n; i++) {
    if (sameText(l[i].key, key)) return i;
  }
  return -1;
}

constexpr int seenOldest(const SeenRec *l, int n) {
  int old = 0;
  for (int i = 1; i < n; i++) {
    if (l[i].last < l[old].last) old = i;
  }
  return old;
}

// Miejsce na wpis o danej dacie; *n rośnie, gdy lista nie jest pełna.
// Pełna lista oddaje najdawniej słyszany, ale tylko nowszemu. -1 = brak.
constexpr int seenSlot(const SeenRec *l, int *n, int max, uint32_t last) {
  if (*n < max) return (*n)++;
  int old = seenOldest(l, *n);
  return l[old].last < last ? old : -1;
}

// Kolejny wpis od najnowszego: następny po indeksie prev (-1 = pierwszy)
constexpr int seenNext(const SeenRec *l, int n, int prev) {
  int best = -1;
  for (int i = 0; i < n; i++) {
    if (prev >= 0 && !(l[i].last < l[prev].last ||
                       (l[i].last == l[prev].last && i > prev))) {
      continue;
    }
    if (best < 0 || l[i].last > l[best].last) best = i;
  }
  return best;
}

// Nowy wpis zapisać szybko, same daty rzadko (pamięć flash się zużywa)
constexpr bool seenSaveDue(bool added, bool dates, uint32_t sinceSaveMs) {
  return (added && sinceSaveMs >= 10 * 60000UL) ||
         (dates && sinceSaveMs >= 60 * 60000UL);
}

}  // namespace Gw
