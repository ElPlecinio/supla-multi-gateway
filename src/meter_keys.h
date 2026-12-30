// Własne klucze liczników wody. Bez wpisu bramka używa klucza fabrycznego
// (same zera). Klucz zostaje w bramce: nie ma go w kopii ustawień, na stronie
// ani w dzienniku.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

#include "meter_key.h"

namespace Gw {

constexpr size_t kMeterFrame = 29;  // ramka Apatora bez CRC

struct MeterIssue {
  char key[20];  // jak na liście urządzeń: "Apator/12345678"
  int16_t rssi;
  uint32_t agoS;
  bool custom;  // nie pasuje klucz wpisany przez użytkownika
};

void meterKeysLoad();  // w setup(), przed odbiornikiem 868
// Stan w litrach, -1 = klucz nie pasuje, -2 = jeszcze niepewne.
int64_t meterRead(const uint8_t *frame, int rssi);
// Liczniki słyszane ostatnio, których klucz nie pasuje
int meterIssues(MeterIssue *out, int max);
bool meterKeyFails(const char *key);
void meterKeysTick();  // w loop(): wpisy do dziennika
void meterKeysPageBegin(WebServer *server);  // po otaBegin()

}  // namespace Gw
