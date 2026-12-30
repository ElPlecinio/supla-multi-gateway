// Porównywanie wersji i sprawdzanie opisu wydania. Bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>

namespace Gw {

// "0.7.12-s3-p25" -> 0*1000000 + 7*1000 + 12; -1 = to nie jest wersja
constexpr long versionNumber(const char *s) {
  long v = 0;
  for (int part = 0; part < 3; part++) {
    int digits = 0;
    long n = 0;
    while (*s >= '0' && *s <= '9' && digits < 4) {
      n = n * 10 + (*s++ - '0');
      digits++;
    }
    if (digits == 0 || n > 999) return -1;
    v = v * 1000 + n;
    if (part < 2 && *s++ != '.') return -1;
  }
  return *s == '\0' || *s == '-' ? v : -1;
}

constexpr bool isNewer(const char *offered, const char *running) {
  long a = versionNumber(offered);
  return a >= 0 && a > versionNumber(running);
}

// Sama nazwa pliku, bez ścieżek i adresów
constexpr bool isFileName(const char *s) {
  if (!*s || *s == '.') return false;
  for (; *s; s++) {
    bool ok = (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
              (*s >= '0' && *s <= '9') || *s == '-' || *s == '_' || *s == '.';
    if (!ok) return false;
  }
  return true;
}

constexpr int hexDigit(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

constexpr bool parseSha(const char *hex, unsigned char *out) {
  for (int i = 0; i < 32; i++) {
    int a = hexDigit(hex[2 * i]);
    if (a < 0) return false;
    int b = hexDigit(hex[2 * i + 1]);
    if (b < 0) return false;
    out[i] = static_cast<unsigned char>(a * 16 + b);
  }
  return hex[64] == '\0';
}

}  // namespace Gw
