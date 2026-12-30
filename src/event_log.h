// Dziennik zdarzeń bramki, strona /dziennik. Wpisy leżą w PSRAM, a ostatnie
// ważniejsze także w pamięci, która przetrwa restart (nie brak zasilania).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

#include "log_policy.h"

namespace Gw {

void logBegin();  // w setup(), przed pierwszym wpisem
void logEvent(LogLevel level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void logLoop();  // połączenie z WiFi i Suplą
void logPageBegin(WebServer *server);  // po otaBegin(), chroni ją hasło

}  // namespace Gw
