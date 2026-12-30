// Nowe wersje z publicznego repozytorium: sprawdzanie o 3 w nocy, pobranie
// i instalacja. Plik trafia najpierw do PSRAM i dopiero po sprawdzeniu sumy
// kontrolnej jest zapisywany w pamięci programu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>

namespace Gw {

enum class NetUpdate { Idle, Checking, Downloading, Ready, Writing, Done };

NetUpdate netUpdateState();
int netUpdatePercent();           // postęp pobierania albo zapisu
const char *netUpdateVersion();   // nowsza wersja, "" = brak
const char *netUpdateNotes();     // co nowego
const char *netUpdateError();     // "" = ostatnia próba bez błędu
bool netUpdateChecked();          // czy było już udane sprawdzenie

void netUpdateCheck();    // prośby z panelu, praca w tle
void netUpdateInstall();
void netUpdateLoop();     // w loop()

}  // namespace Gw
