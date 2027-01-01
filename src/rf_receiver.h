// Odbiornik radiowy: CC1101 + rtl_433_ESP (433 MHz), w przyszłości wM-Bus 868.
// Dekoder rtl_433 działa we własnym zadaniu FreeRTOS. Jego callback tylko
// kopiuje JSON do kolejki, a parsowanie i obsługa Supli dzieje się w loop().
// Każde źródło (433, 868) wrzuca ramki w tym samym formacie JSON przez
// pushRaw(), więc reszta bramki nie musi wiedzieć, skąd przyszła ramka.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Arduino.h>

#include "config.h"
#include "gp_fields.h"

namespace Gw {

// Co niesie ramka. Z tych bitów bramka wybiera typy kanałów przy "Dodaj".
enum RfCap : uint16_t {
  CAP_TEMP = 1 << 0,      // temperatura °C
  CAP_HUMI = 1 << 1,      // wilgotność %
  CAP_PRESSURE = 1 << 2,  // ciśnienie hPa
  CAP_WIND = 1 << 3,      // wiatr m/s
  CAP_RAIN = 1 << 4,      // opad mm (licznik narastający)
  CAP_WATER = 1 << 5,     // licznik wody m³ (wM-Bus)
  CAP_CONTACT = 1 << 6,   // stan: otwarte/ruch/alarm
  CAP_BUTTON = 1 << 7,    // przycisk pilota
  CAP_LUX = 1 << 8,       // natężenie światła lx
  CAP_UV = 1 << 9,        // indeks UV
  CAP_MOISTURE = 1 << 10, // wilgotność gleby %
  CAP_HEAT = 1 << 11,     // licznik ciepła kWh (wM-Bus)
  CAP_PRESENCE = 1 << 13, // lokalizator Bluetooth jest w zasięgu
  CAP_MOTION = 1 << 12,   // ruch (Bluetooth: osobno od otwarcia)
};

struct RfEvent {
  char key[RF_KEY_MAX + 1];  // np. "Nexus-TH/123/1" albo "Pilot/483ED8"
  char model[32];
  char label[40] = {};       // producent i nazwa (Bluetooth)
  uint16_t caps = 0;         // RfCap
  uint16_t band = 433;       // pasmo w MHz (433, 868, 2400 = Bluetooth)
  float temperature = 0;     // °C
  float humidity = 0;        // %
  float pressure = 0;        // hPa
  float wind = 0;            // m/s (średnia)
  float rain = 0;            // mm
  double water = 0;          // m³
  double heat = 0;           // kWh
  float lux = 0;
  float uv = 0;
  float moisture = 0;        // %
  bool contact = false;      // true = otwarte / ruch / alarm
  bool motion = false;       // true = ruch
  int8_t press = -1;         // -1 = pilot 433 (liczy bramka), 0 = nic,
                             // 1-5 = liczba kliknięć, 9 = przytrzymanie
  uint64_t gpMask = 0;       // które GP_FIELDS są w ramce
  float gp[GP_COUNT] = {};
  int8_t batteryOk = -1;     // -1 = brak informacji
  int8_t batteryPct = -1;    // 0-100 %, -1 = brak informacji
  int16_t rssi = 0;
  uint32_t durationMs = 0;   // długość nadania (piloty), 0 = nieznana
};

class RfReceiver {
 public:
  bool begin();
  // Zwraca true i wypełnia ev, jeśli w kolejce czeka ramka do obsłużenia
  bool poll(RfEvent *ev);
  void loop();
  bool isRunning() const { return running; }
  // Dlaczego radio nie ruszyło, po polsku
  void describeFailure(char *out, size_t size) const;
  uint32_t receivedCount() const { return received; }
  uint32_t droppedCount() const { return dropped; }

  // Wywoływane z zadania dekodera (dowolnego źródła)
  void pushRaw(const char *json, bool from433 = true);

 private:
  static bool parse(const char *json, RfEvent *ev);

  bool start(int tries);
  void checkChip(uint32_t now);
  void logState(uint32_t now);

  bool running = false;
  volatile uint32_t received = 0;
  volatile uint32_t dropped = 0;
};

extern RfReceiver rfReceiver;

}  // namespace Gw
