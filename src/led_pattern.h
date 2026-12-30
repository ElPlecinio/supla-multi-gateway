// Jaki kolor ma mieć dioda w danej chwili. Same obliczenia, bez sprzętu.
// Kolor to 0xRRGGBB; wartości są małe, żeby dioda nie świeciła po pokoju.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

enum LedMode { LED_ALL = 0, LED_PROBLEMS = 1, LED_OFF = 2 };

struct LedState {
  uint32_t now;      // ms
  int mode;          // LedMode
  bool ota;          // trwa wgrywanie programu
  bool config;       // tryb konfiguracji
  bool wifi;         // połączono z WiFi
  bool supla;        // połączono z Suplą
  bool radio433;     // moduł odpowiada
  bool radio868;
  bool adding;       // auto dodawanie albo "Dodaj" w Supla Cloud
  uint32_t flash;    // kolor błysku po odebraniu ramki, 0 = brak
};

constexpr uint32_t ledColor(const LedState &s) {
  bool half = s.now % 1000 < 500;
  if (s.mode == LED_OFF) return 0;
  if (s.ota) return 0x101010;                     // biała, ciągle
  if (s.config) return half ? 0x000018 : 0;       // niebieska
  if (!s.wifi) return half ? 0x180000 : 0;        // czerwona
  if (!s.supla) return half ? 0x140A00 : 0;       // żółta
  if (s.mode == LED_ALL && s.flash) return s.flash;
  if (s.mode == LED_ALL && s.adding) {            // zielona, szybko
    return s.now % 300 < 150 ? 0x001800 : 0;
  }
  uint32_t t = s.now % 4000;
  if (!s.radio433 || !s.radio868) {               // fioletowa: 1 albo 2 razy
    bool odd = s.now % 8000 >= 4000;
    bool two = s.radio433 || (!s.radio868 && odd);
    bool on = t < 150 || (two && t >= 400 && t < 550);
    return on ? 0x140014 : 0;
  }
  if (s.mode == LED_ALL && t < 60) return 0x001000;  // zielona: wszystko gra
  return 0;
}

}  // namespace Gw
