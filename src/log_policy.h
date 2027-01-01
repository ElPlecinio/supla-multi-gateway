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
  return n > 1000 ? 1000 : n;
}

// Obieg pętli uznany za zastój. turnAt jest o 1 większe od prawdziwego czasu,
// gdy ten jest parzysty, więc różnica bywa ujemna
constexpr uint32_t kStallMs = 3000;
constexpr bool isStall(uint32_t now, uint32_t turnAt) {
  return turnAt && static_cast<int32_t>(now - turnAt) >=
                       static_cast<int32_t>(kStallMs);
}
static_assert(!isStall(1000, 1001) && !isStall(5000, 0) &&
              !isStall(5000, 2001) && isStall(5001, 2001) &&
              isStall(3000, 0xFFFFFFF1));

// Znikanie i powrót radia: przy luźnym przewodzie zdarza się co chwilę, więc
// najwyżej jedna para wpisów na 10 minut
struct RadioWatch {
  bool lost = false;    // ostatni wpis mówił, że radio milczy
  uint32_t lostAt = 0;  // 0 = jeszcze nie milczało
  // 1 = wpisz "przestało odpowiadać", 2 = wpisz "znów odpowiada", 0 = nic
  constexpr int update(bool answers, uint32_t now) {
    if (!answers && !lost && (!lostAt || now - lostAt >= 10 * 60000UL)) {
      lost = true;
      lostAt = now | 1;
      return 1;
    }
    if (answers && lost) {
      lost = false;
      return 2;
    }
    return 0;
  }
};
constexpr bool radioWatchOk() {
  RadioWatch w;
  return w.update(true, 1000) == 0 && w.update(false, 2000) == 1 &&
         w.update(false, 3000) == 0 && w.update(true, 4000) == 2 &&
         w.update(false, 5000) == 0 && w.update(true, 6000) == 0 &&
         w.update(false, 700000) == 1;
}
static_assert(radioWatchOk());

constexpr uint32_t kReadingLogMs = 60 * 60000UL;

// Czy zapisać odczyt czujnika: pierwszy po starcie, po przerwie i co godzinę
enum class ReadingLog : uint8_t { None, First, Back, Hourly };
constexpr ReadingLog readingLog(bool heardBefore, bool hadData,
                                uint32_t sinceLogMs) {
  if (!heardBefore) return ReadingLog::First;
  if (!hadData) return ReadingLog::Back;
  return sinceLogMs >= kReadingLogMs ? ReadingLog::Hourly : ReadingLog::None;
}

// Długość tekstu bez uciętej na końcu polskiej litery (UTF-8)
constexpr size_t utf8Trim(const char *s, size_t len) {
  size_t i = len;
  while (i > 0 && (static_cast<uint8_t>(s[i - 1]) & 0xC0) == 0x80) i--;
  if (i == 0) return 0;
  uint8_t lead = static_cast<uint8_t>(s[i - 1]);
  size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
  return len - (i - 1) < need ? i - 1 : len;
}

}  // namespace Gw
