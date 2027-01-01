// Dziennik zdarzeń bramki, strona /dziennik. Błędy mają osobne
// miejsce i plik, więc znikają tylko przez nowsze błędy albo przycisk. Pozostałe
// leżą w PSRAM, a 30 ostatnich ważniejszych przetrwa restart.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

#include "log_policy.h"

namespace Gw {

void logBegin();  // w setup(), przed pierwszym wpisem
void logEvent(LogLevel level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void logCrashDump();  // po logBegin()
void logSaveLoop();  // w loop(): nowe błędy do pliku
void logPageBegin(WebServer *server);  // po otaBegin(), chroni ją hasło

}  // namespace Gw
