// Porównywanie wersji i sprawdzanie opisu wydania. Bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>

namespace Gw {

constexpr int kNotDev = 999;  // wersja główna jest nowsza niż jej wersje dev

// Numer po "-dev"; kNotDev = wersja główna, -1 = błędny zapis
constexpr int devNumber(const char *s) {
  while (*s && *s != '-') s++;
  const char *tag = "-dev";
  for (; *tag; tag++, s++) {
    if (*s != *tag) return kNotDev;
  }
  int n = 0;
  int digits = 0;
  while (*s >= '0' && *s <= '9' && digits < 4) {
    n = n * 10 + (*s++ - '0');
    digits++;
  }
  return digits && n > 0 && n < kNotDev && (*s == '\0' || *s == '-') ? n : -1;
}

constexpr bool isDevVersion(const char *s) {
  int n = devNumber(s);
  return n > 0 && n != kNotDev;
}

// Liczba do porównań: "0.7.16-dev2-s3-p25" -> 0 007 016 002,
// "0.7.16" -> 0 007 016 999; -1 = to nie jest wersja
constexpr long long versionNumber(const char *s) {
  int dev = devNumber(s);
  if (dev < 0) return -1;
  long long v = 0;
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
  return *s == '\0' || *s == '-' ? v * 1000 + dev : -1;
}

constexpr bool isNewer(const char *offered, const char *running) {
  long long a = versionNumber(offered);
  return a >= 0 && a > versionNumber(running);
}

constexpr bool isSame(const char *a, const char *b) {
  return versionNumber(a) >= 0 && versionNumber(a) == versionNumber(b);
}

static_assert(isNewer("0.7.16-dev1", "0.7.15-s3-p25") &&
              isNewer("0.7.16-dev2", "0.7.16-dev1-s3-p25") &&
              isNewer("0.7.16-dev10", "0.7.16-dev9-s3-p25") &&
              isNewer("0.7.16", "0.7.16-dev998-s3-p25") &&
              isNewer("0.7.17-dev1", "0.7.16-s3-p25") &&
              isNewer("1.0.0-dev1", "0.999.999"));
static_assert(!isNewer("0.7.16-dev1", "0.7.16-s3-p25") &&
              !isNewer("0.7.16", "0.7.16-s3-p25") &&
              !isNewer("0.7.15", "0.7.16-dev1-s3-p25"));
static_assert(isSame("0.7.16-dev2", "0.7.16-dev2-s3-p25") &&
              isSame("0.7.16", "0.7.16-s3-p25") &&
              !isSame("0.7.16", "0.7.16-dev2-s3-p25"));
static_assert(versionNumber("0.7.16-dev") < 0 &&
              versionNumber("0.7.16-dev0") < 0 &&
              versionNumber("0.7.16-dev999") < 0 &&
              versionNumber("0.7.16-dev1x") < 0 && versionNumber("0.7") < 0 &&
              versionNumber("") < 0);
static_assert(isDevVersion("0.7.16-dev1-s3-p25") &&
              !isDevVersion("0.7.16-s3-p25") && !isDevVersion("0.7.16"));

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
