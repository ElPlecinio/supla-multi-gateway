// Co zrobić, gdy Supla odrzuci rejestrację i odeśle listę kanałów, które ma.
// Tak dowiadujemy się o kanałach usuniętych w Supla Cloud. Bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

#include "config.h"

namespace Gw {

constexpr int kSyncChannels = 128;
constexpr uint8_t kSyncTries = 3;

// Zbiór numerów kanałów - zapisany w pliku, nie zmieniać rozmiaru
struct ChanSet {
  uint8_t b[kSyncChannels / 8] = {};
  constexpr bool has(int n) const {
    return n >= 0 && n < kSyncChannels && (b[n / 8] >> (n % 8) & 1);
  }
  constexpr void set(int n) {
    if (n >= 0 && n < kSyncChannels) b[n / 8] |= 1 << (n % 8);
  }
  constexpr void clear(int n) {
    if (n >= 0 && n < kSyncChannels) b[n / 8] &= ~(1 << (n % 8));
  }
  constexpr bool empty() const {
    for (uint8_t v : b) {
      if (v) return false;
    }
    return true;
  }
  constexpr bool operator==(const ChanSet &o) const {
    for (int i = 0; i < kSyncChannels / 8; i++) {
      if (b[i] != o.b[i]) return false;
    }
    return true;
  }
};

struct SyncPlan {
  ChanSet deleted;  // usunięte w Supla Cloud
  ChanSet skip;     // pominąć w jednej rejestracji, potem dodać od nowa
  constexpr bool any() const { return !deleted.empty() || !skip.empty(); }
};

// mine = kanały tej rejestracji, confirmed = przyjęte kiedyś przez Suplę.
// Po usunięciu kanału Supla nie przyjmuje nowych, dopóki bramka nie zgłosi
// się z dokładnie tą samą listą. Brakujący kanał, którego Supla nigdy nie
// miała, to świeżo dodane urządzenie, a nie usunięte. Kanały stałe (alarm,
// auto dodawanie) zawsze wracają.
constexpr SyncPlan planSync(const ChanSet &mine, const ChanSet &confirmed,
                            const ChanSet &server, bool wrongType,
                            uint8_t tries) {
  SyncPlan p;
  // Pusta lista albo inny kłopot: niczego nie usuwać
  if (wrongType || server.empty()) return p;
  for (int n = 0; n < kSyncChannels; n++) {
    if (server.has(n) && !mine.has(n)) return SyncPlan();
    if (!mine.has(n) || server.has(n)) continue;
    if (n < RF_CH_MAX && confirmed.has(n)) {
      p.deleted.set(n);
    } else {
      p.skip.set(n);
    }
  }
  if (tries >= kSyncTries) p.skip = ChanSet();
  return p;
}

}  // namespace Gw
