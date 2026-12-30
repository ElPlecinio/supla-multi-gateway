// Zapis listy urządzeń: sprawdzanie poprawności i wybór między plikiem
// a kopią zapasową. Same obliczenia, bez sprzętu.
// Lista leży w dwóch osobnych częściach pamięci (plik w LittleFS, kopia w NVS),
// więc zniknięcie jednej nie gubi numerów kanałów Supli.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

constexpr uint32_t kListMagic = 0x31445247;  // "GRD1"

// Po nagłówku idzie count rekordów po recSize bajtów
struct ListHeader {
  uint32_t magic;
  uint16_t recSize;
  uint8_t count;
  uint8_t nextNumber;
};
static_assert(sizeof(ListHeader) == 8 && offsetof(ListHeader, recSize) == 4 &&
              offsetof(ListHeader, count) == 6);

// Ile całych rekordów da się odczytać; -1 = to nie jest lista
constexpr int listRecords(const uint8_t *buf, size_t len, uint16_t recSize,
                       int maxRecords) {
  if (!buf || len < sizeof(ListHeader)) return -1;
  // bajt po bajcie (little endian), żeby dało się to sprawdzić static_assert
  uint32_t magic = buf[0] | buf[1] << 8 | buf[2] << 16 |
                   static_cast<uint32_t>(buf[3]) << 24;
  int size = buf[4] | buf[5] << 8;
  int count = buf[6];
  if (magic != kListMagic || size != recSize || count > maxRecords) return -1;
  int whole = static_cast<int>((len - sizeof(ListHeader)) / recSize);
  return whole < count ? whole : count;
}

// Lista kompletna, bez uciętego końca
constexpr bool listComplete(const uint8_t *buf, size_t len, uint16_t recSize,
                         int maxRecords) {
  int n = listRecords(buf, len, recSize, maxRecords);
  return n >= 0 && len == sizeof(ListHeader) + static_cast<size_t>(n) * recSize &&
         buf[6] == n;
}

enum class ListSource { None, File, Backup, DamagedFile };

// Plik jest zapisywany pierwszy, więc jest zawsze co najmniej tak świeży
// jak kopia. Uszkodzony plik dopiero wtedy, gdy nie ma nic lepszego.
constexpr ListSource pickList(bool fileOk, bool backupOk, bool fileReadable) {
  if (fileOk) return ListSource::File;
  if (backupOk) return ListSource::Backup;
  return fileReadable ? ListSource::DamagedFile : ListSource::None;
}

}  // namespace Gw
