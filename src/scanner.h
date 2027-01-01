// Skaner częstotliwości, strona /skaner: szuka nadajników poza zwykłymi
// częstotliwościami bramki. W czasie skanu moduł nie odbiera urządzeń.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

namespace Gw {

void scanPageBegin(WebServer *server);  // po otaBegin(), chroni ją hasło
// Bramka chce nadać na 433 MHz: przerywa skan albo nasłuch.
// true = moduł jest jeszcze zajęty
bool scanRelease433();
bool scanUses433();  // skan albo nasłuch zajmuje moduł 433

}  // namespace Gw
