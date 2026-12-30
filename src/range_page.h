// Pomocnik ustawiania anteny, strona /zasieg: duży wskaźnik zasięgu jednego
// urządzenia i porównanie miejsc. Obliczenia robi przeglądarka.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

namespace Gw {

void rangePageBegin(WebServer *server);  // po otaBegin(), chroni ją hasło

}  // namespace Gw
