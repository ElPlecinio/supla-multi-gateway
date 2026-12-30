// Trzy grupy w Supla Cloud (podurządzenia): Bluetooth, 433 i 868 MHz.
// Przełączniki "Auto dodawanie" są poza grupami, na górze listy kanałów.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

// Numer podurządzenia w Supli. Nie zmieniać: Supla je pamięta.
uint8_t radioGroupId(uint16_t band);
// Tworzy przełączniki - przed kanałami urządzeń i SuplaDevice.begin()
void radioGroupsCreate();
void radioGroupsLoop();
// Od kiedy (millis) działa auto dodawanie dla pasma
bool autoAddActive(uint16_t band, uint32_t *sinceMs);
// Ile sekund zostało do samoczynnego wyłączenia, 0 = wyłączone
uint32_t autoAddLeftS(uint16_t band);

}  // namespace Gw
