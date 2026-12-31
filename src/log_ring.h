// Pamięć dziennika: błędy i zwykłe wpisy mają osobne miejsce, więc zwykłe
// nigdy nie wypychają błędów. Czyta się je razem, od najnowszego. Bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

template <class E>
struct LogRing {
  E *data = nullptr;
  size_t cap = 0;
  uint32_t count = 0;  // ile wpisano od początku

  constexpr void put(const E &e) {
    if (!cap) return;
    data[count % cap] = e;
    count++;
  }
  constexpr size_t used() const { return count < cap ? count : cap; }
  constexpr uint32_t oldest() const { return count - used(); }
  constexpr const E &at(uint32_t n) const { return data[n % cap]; }
};

// Przegląda dwa zbiory od najnowszego wpisu według pola seq
template <class E>
struct LogCursor {
  uint32_t a;
  uint32_t b;
  constexpr LogCursor(const LogRing<E> &ra, const LogRing<E> &rb)
      : a(ra.count), b(rb.count) {}
  constexpr const E *next(const LogRing<E> &ra, const LogRing<E> &rb) {
    const bool ha = a <= ra.count && a > ra.oldest();
    const bool hb = b <= rb.count && b > rb.oldest();
    if (!ha && !hb) return nullptr;
    if (ha && (!hb || ra.at(a - 1).seq > rb.at(b - 1).seq)) {
      return &ra.at(--a);
    }
    return &rb.at(--b);
  }
};

}  // namespace Gw
