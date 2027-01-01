// Opisy kodów błędów do dziennika. Bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

// Supla potrzebuje chwili po powrocie WiFi; wcześniej test sieci obwiniałby
// jej serwer. Czasy w ms, 0 = nie było takiego zdarzenia.
constexpr uint32_t kWifiSettleMs = 60000;
constexpr bool wifiSettled(uint32_t wifiSince, uint32_t now) {
  return wifiSince && now - wifiSince >= kWifiSettleMs;
}

// Czy Supla przerwała się przez WiFi: nie ma go albo dopiero co zniknęło
constexpr uint32_t kWifiBlameMs = 30000;
constexpr bool lostByWifi(bool wifiUp, uint32_t wifiLost, uint32_t now) {
  return !wifiUp || (wifiLost && now - wifiLost < kWifiBlameMs);
}
static_assert(!wifiSettled(0, 90000) && !wifiSettled(50000, 60000) &&
              wifiSettled(50000, 110000) &&
              wifiSettled(0xFFFFFF00u, 60000));  // licznik ms się przekręcił
static_assert(lostByWifi(false, 0, 5000) && lostByWifi(true, 1000, 5000) &&
              !lostByWifi(true, 0, 5000) && !lostByWifi(true, 1000, 40000));

// Kody rozłączenia WiFi (wifi_err_reason_t); nullptr = nazwa z biblioteki
constexpr const char *wifiReasonText(int code) {
  switch (code) {
    case 2: return "wygasło uwierzytelnienie";
    case 3: return "punkt dostępowy odłączył bramkę";
    case 4: return "punkt dostępowy uznał bramkę za nieaktywną";
    case 5: return "punkt dostępowy ma za dużo urządzeń";
    case 6:
    case 7: return "punkt dostępowy nie zna już bramki";
    case 8: return "bramka sama się rozłączyła";
    case 15:
    case 204: return "brak zgody na klucz, hasło albo słaby sygnał";
    case 200: return "zanikł sygnał punktu dostępowego";
    case 201: return "nie widać sieci";
    case 202: return "odrzucone uwierzytelnienie";
    case 203: return "punkt dostępowy odmówił";
    case 205: return "nieudane łączenie";
    default: return nullptr;
  }
}

// errno z lwIP
constexpr const char *socketErrorText(int code) {
  switch (code) {
    case 103: return "połączenie przerwane";
    case 104: return "połączenie zresetowane przez drugą stronę";
    case 110:
    case 116: return "brak odpowiedzi";
    case 111: return "połączenie odrzucone";
    case 113:
    case 118: return "brak drogi do serwera";
    case 128: return "brak połączenia";
    default: return "błąd sieci";
  }
}

// Kod biblioteki Supla (jak esp_tls_errors.h)
constexpr const char *connectErrorText(int code) {
  switch (code) {
    case 0x8001: return "nie działa DNS (adres serwera)";
    case 0x8002: return "brak wolnego gniazda";
    case 0x8004: return "serwer nieosiągalny";
    case 0x8006: return "serwer nie odpowiada";
    case 0x8015: return "zły certyfikat CA";
    case 0x8017: return "nie udało się przygotować TLS";
    case 0x801A: return "nieudane szyfrowanie TLS";
    default: return "nieudane łączenie";
  }
}

}  // namespace Gw
