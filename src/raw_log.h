// Nierozpoznane urządzenia: surowe dane do porównania i rozkodowania, strona
// /nierozpoznane. Leżą w PSRAM (stałe ok. 612 KB) i znikają po restarcie.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

namespace Gw {

void rawLogBegin();  // w setup(), przed uruchomieniem radia

// Wołane z zadań odbiorników
void rawNote433(const int *pulse, const int *gap, int n, int rssi,
                uint32_t durMs);                            // tylko z dekodera
void rawNote868(const uint8_t *frame, int len, int rssi);  // ramka bez CRC
// why: co już wiadomo, np. nazwa rozpoznanego, ale zaszyfrowanego czujnika
// key: adres albo nazwa, gdy urządzenie zmienia adres
void rawNoteBle(const char *key, const char *name, const char *why,
                const uint8_t *payload, int len, int rssi);
void rawForgetBle(const char *mac);  // jednak udało się go odczytać

int rawDeviceCount();
void rawPageBegin(WebServer *server);  // po otaBegin(), chroni ją hasło

}  // namespace Gw
