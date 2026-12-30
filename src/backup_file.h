// Plik z kopią ustawień: lista urządzeń i czarna lista w jednym pliku.
// Nie ma w nim haseł, sieci WiFi ani konta Supla.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

// "GWKOPIA1", długość listy, długość czarnej listy, suma kontrolna (po 4 B)
constexpr size_t kCopyHeader = 20;
constexpr char kCopyMagic[] = "GWKOPIA1";

constexpr uint32_t copyCrc(const uint8_t *p, size_t len) {
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= p[i];
    for (int b = 0; b < 8; b++) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
  }
  return ~crc;
}

constexpr void putU32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
constexpr uint32_t getU32(const uint8_t *p) {
  return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24;
}

// Obie listy leżą już w buf za nagłówkiem, jedna za drugą
constexpr void sealCopy(uint8_t *buf, uint32_t devLen, uint32_t blockLen) {
  for (int i = 0; i < 8; i++) buf[i] = static_cast<uint8_t>(kCopyMagic[i]);
  putU32(buf + 8, devLen);
  putU32(buf + 12, blockLen);
  putU32(buf + 16, copyCrc(buf + kCopyHeader, devLen + blockLen));
}

constexpr bool openCopy(const uint8_t *buf, size_t len, uint32_t *devLen,
                        uint32_t *blockLen) {
  if (len < kCopyHeader) return false;
  for (int i = 0; i < 8; i++) {
    if (buf[i] != static_cast<uint8_t>(kCopyMagic[i])) return false;
  }
  size_t body = len - kCopyHeader;
  *devLen = getU32(buf + 8);
  *blockLen = getU32(buf + 12);
  return *devLen <= body && *blockLen == body - *devLen &&
         getU32(buf + 16) == copyCrc(buf + kCopyHeader, body);
}

// Czy z rekordów da się utworzyć kanały: numery bez powtórzeń i w zakresie
template <class Rec>
constexpr bool recordsOk(const Rec *r, int n, int maxCh, int chLimit) {
  bool used[256] = {};
  for (int i = 0; i < n; i++) {
    if (!r[i].key[0] || r[i].key[sizeof(r[i].key) - 1] ||
        r[i].name[sizeof(r[i].name) - 1] || r[i].nch < 1 || r[i].nch > maxCh) {
      return false;
    }
    for (int c = 0; c < r[i].nch; c++) {
      int num = r[i].ch[c].number;
      if (num >= chLimit || used[num]) return false;
      used[num] = true;
    }
  }
  return true;
}

}  // namespace Gw
