// Przyczyny przerw w dzienniku: WiFi, serwer Supli, zatrzymania programu
// i strony WWW, których przeglądarka nie odbiera.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

namespace Gw {

void linkLogBegin();  // przed SuplaDevice.begin()
void linkLogLoop();   // co obieg loop()

// Pomiar obiegu loop(): loopTurn() na początku, loopMark() przed każdą częścią
void loopTurn();
void loopMark(const char *part);
// Bieżący obieg potrwa dłużej i to nie jest błąd, np. "Wgrywanie pliku"
void loopExpectLong(const char *what);
void webRequest(const char *uri);  // jaką stronę bramka właśnie wysyła

// Wysyłanie strony z limitem czasu, żeby słabe łącze nie zatrzymało bramki.
// false = przerwane, dalej nie wysyłać.
void webSendStart();
bool webSend(WebServer *server, const char *data, size_t len);

}  // namespace Gw
