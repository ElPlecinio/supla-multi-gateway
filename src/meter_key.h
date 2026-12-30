// Klucz licznika wody: wczytanie wpisanego tekstu i ocena, czy klucz pasuje.
// Same obliczenia, bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

// 32 znaki 0-9 a-f; odstępy, myślniki i dwukropki są pomijane
constexpr bool parseMeterKey(const char *s, uint8_t *out) {
  int n = 0;
  for (; *s; s++) {
    char c = *s;
    if (c == ' ' || c == '-' || c == ':' || c == '\t') continue;
    int v = c >= '0' && c <= '9'   ? c - '0'
            : c >= 'a' && c <= 'f' ? c - 'a' + 10
            : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                   : -1;
    if (v < 0 || n >= 32) return false;
    out[n / 2] = static_cast<uint8_t>(n % 2 ? out[n / 2] | v : v << 4);
    n++;
  }
  return n == 32;
}

constexpr bool isFactoryKey(const uint8_t *key) {
  for (int i = 0; i < 16; i++) {
    if (key[i]) return false;
  }
  return true;
}

// Ramka ma tylko jeden bajt kontrolny, więc zły klucz przechodzi średnio raz
// na 256 ramek i daje przypadkowy stan licznika. Dlatego odczyt jest przyjmowany
// dopiero po kilku dobrych ramkach z rzędu.
struct KeyTrack {
  uint8_t bad = 0;
  uint8_t good = 0;
  bool proven = false;
  bool failed = false;  // klucz na pewno nie pasuje
};

// Zwraca, czy odczyt z tej ramki jest pewny
constexpr bool keyFrame(KeyTrack &t, bool ok) {
  if (!ok) {
    t.good = 0;
    t.proven = false;
    if (t.bad < 255) t.bad++;
    if (t.bad >= 3) t.failed = true;
    return false;
  }
  if (t.proven) return true;
  t.good++;
  if (t.good < (t.bad ? 3 : 2)) return false;
  t = KeyTrack();
  t.proven = true;
  return true;
}

}  // namespace Gw
