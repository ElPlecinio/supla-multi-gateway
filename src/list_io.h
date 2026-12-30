// Odczyt i zapis list: plik w LittleFS i kopia zapasowa w NVS.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

// Zwracają liczbę bajtów, 0 = nie ma
size_t readListFile(const char *path, uint8_t *buf, size_t max);
size_t readListBackup(const char *key, uint8_t *buf, size_t max);
bool writeListFile(const char *path, const uint8_t *buf, size_t len);
bool writeListBackup(const char *key, const uint8_t *buf, size_t len);

}  // namespace Gw
