// Hasło całego panelu WWW i aktualizacja programu przez WiFi (/update).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

namespace Gw {

// Przed uruchomieniem serwera WWW (setup)
void otaBegin(WebServer *server);
// W loop(): zatwierdza nową wersję albo wraca do poprzedniej
void otaLoop();
// Czy żądanie wysłała nasza strona, a nie obca witryna
bool otaFromOurPage();
// Czy plik jest programem dla tej płytki
bool otaImageIsOurs(const uint8_t *data, size_t len);

}  // namespace Gw
