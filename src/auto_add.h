// Zasady auto dodawania urządzeń (przełączniki w Supli) i domyślne nazwy.
// Same obliczenia, bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Gw {

// Najsłabszy sygnał, przy którym urządzenie dodaje się samo (40 %).
// Odsiewa czujniki sąsiadów i opony przejeżdżających aut.
constexpr int AUTO_MIN_RSSI = -76;

// Czy urządzenie usłyszane przy włączonym przełączniku można dodać.
// count = ile ramek odebrano od uruchomienia bramki.
constexpr bool autoAddReady(uint16_t band, int rssi, uint32_t count) {
  // Licznik da się odczytać tylko własnym kluczem, więc obcych tu nie ma
  if (band == 868) return count >= 1;
  if (rssi < AUTO_MIN_RSSI) return false;
  // Czujniki Bluetooth potrafią dzielić pomiary na kilka ramek
  if (band == 2400) return count >= 3;
  return count >= 2;
}

// "BLE/A4C13800BAC6" + "Xiaomi TH Sensor" -> "Xiaomi TH Sensor BAC6"
// "Pilot/1A2B38" -> "Pilot 1A2B38"
constexpr void autoName(const char *key, const char *label, char *out,
                        size_t size) {
  size_t n = 0;
  if (label[0]) {
    size_t len = 0;
    while (key[len]) len++;
    while (label[n] && n + 6 < size) {
      out[n] = label[n];
      n++;
    }
    // nie tnij litery UTF-8 w połowie
    if (label[n]) {
      while (n > 0 && (static_cast<uint8_t>(label[n]) & 0xC0) == 0x80) n--;
    }
    out[n++] = ' ';
    for (size_t i = len > 4 ? len - 4 : 0; key[i]; i++) out[n++] = key[i];
  } else {
    while (key[n] && n + 1 < size) {
      out[n] = key[n] == '/' ? ' ' : key[n];
      n++;
    }
  }
  out[n] = '\0';
}

}  // namespace Gw
