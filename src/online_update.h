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
const char *netUpdateTarget();    // wersja, która jest właśnie instalowana
const char *netUpdateError();     // "" = ostatnia próba bez błędu
bool netUpdateChecked();          // czy było już udane sprawdzenie

// Wersje do wyboru, pierwsza jest najnowsza główna; false = koniec listy
struct NetRelease {
  const char *version;
  const char *notes;
  bool dev;
  bool newer;
  bool running;
};
bool netUpdateRelease(int index, NetRelease *out);

void netUpdateCheck();    // prośby z panelu, praca w tle
bool netUpdateInstall(const char *version);  // false = nie ma jej na liście
void netUpdateLoop();     // w loop()

}  // namespace Gw
