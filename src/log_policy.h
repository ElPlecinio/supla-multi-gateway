// Ile i co zapisuje dziennik, zależnie od wolnej pamięci. Bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

enum class LogLevel : uint8_t { Detail = 0, Normal = 1, Important = 2 };

// Najniższy poziom zapisywany przy takiej ilości wolnej pamięci RAM
constexpr LogLevel logMinLevel(size_t freeRam) {
  if (freeRam < 14 * 1024) return LogLevel::Important;
  if (freeRam < 22 * 1024) return LogLevel::Normal;
  return LogLevel::Detail;
}

// Liczba wpisów: najwyżej 1/32 wolnej pamięci PSRAM
constexpr size_t logCapacity(size_t freePsram, size_t entrySize) {
  size_t n = freePsram / 32 / entrySize;
  return n > 600 ? 600 : n;
}

}  // namespace Gw
