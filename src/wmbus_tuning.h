// Wybór częstotliwości odbiornika 868 MHz podczas ciszy.
// Bez zależności od Arduino, żeby dało się to sprawdzić na komputerze.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

class WmbusTuning {
 public:
  static constexpr uint32_t kProbeMs = 120000;      // jedna próba
  static constexpr uint32_t kQuietMs = 30 * 60000;  // cisza przed szukaniem
  static constexpr uint32_t kKnownMs = 10 * 60000;  // powrót między próbami

  void begin(uint32_t now, int32_t startHz) {
    firstHz = knownHz = startHz;
    sinceMs = now;
  }

  // Odebrano poprawną ramkę przy tym dostrojeniu
  void onFrame(uint32_t now, int32_t hz) {
    known = true;
    knownHz = hz;
    probing = searching = false;
    sinceMs = now;
  }

  // Zwraca true, gdy trzeba przestroić odbiornik na hz.
  // Dopóki nic nie odebrano: kolejne odchyłki co 2 minuty (nowy moduł może
  // mieć inny kwarc). Potem: 30 minut na znanej częstotliwości, a dalej na
  // przemian 2 minuty próby i 10 minut na znanej. Licznik, który nadaje
  // rzadziej, nie jest przez to gubiony.
  bool poll(uint32_t now, int32_t &hz) {
    uint32_t wait = !known || probing ? kProbeMs
                    : searching       ? kKnownMs
                                      : kQuietMs;
    if (now - sinceMs <= wait) return false;
    sinceMs = now;
    if (known && probing) {
      probing = false;
      hz = knownHz;
      return true;
    }
    hz = nextOffset();
    if (known) probing = searching = true;
    return true;
  }

 private:
  int32_t nextOffset() {
    const int32_t offsets[] = {firstHz, 0, -77000, 40000, -40000};
    constexpr int kCount = sizeof(offsets) / sizeof(offsets[0]);
    for (int i = 0; i < kCount; i++) {
      scan = (scan + 1) % kCount;
      int32_t d = offsets[scan] - knownHz;
      // Pomiń próbę tuż obok częstotliwości, na której i tak słuchamy
      if (!known || d > 20000 || d < -20000) break;
    }
    return offsets[scan];
  }

  bool known = false;      // był już odbiór od uruchomienia
  bool probing = false;    // teraz trwa próba innej częstotliwości
  bool searching = false;  // cisza trwa dłużej niż kQuietMs
  int scan = 0;
  int32_t firstHz = 0;     // odchyłka startowa z config.h
  int32_t knownHz = 0;
  uint32_t sinceMs = 0;
};

}  // namespace Gw
