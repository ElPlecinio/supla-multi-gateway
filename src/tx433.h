// Nadawanie kodów pilotów modułem CC1101 433 MHz. Na czas nadawania
// (ok. 0,4 s) odbiór jest wstrzymany.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tx_code.h"

namespace Gw {

// Czasy impulsów usłyszanego pilota (woła zadanie dekodera)
void txLearn(const FixedCode &c);
// Klucz nadajnika dla pilota "Pilot/1A2B38"; false = nie słyszany od startu
bool txKeyFor(const char *pilotKey, char *out, size_t size);
bool txSend(const char *txKey);  // dopisuje do kolejki
void txLoop();
bool txBusy();  // trwa nadawanie albo coś na nie czeka                   // w loop()

}  // namespace Gw
