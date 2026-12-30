// Kanały usunięte w Supla Cloud: bramka usuwa wtedy także urządzenie.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sync_rules.h"

namespace Gw {

void syncLoad();   // przed utworzeniem kanałów
void syncBegin();  // przed SuplaDevice.begin()
// Kanału nie tworzyć przy tym starcie
bool syncSkipped(int channel);
// Kanał usunięty w panelu albo lista wczytana z kopii (-1 = wszystkie)
void syncForget(int channel);
// Wołane w pętli. true = potrzebny restart, *deleted = co usunąć z listy
bool syncTick(ChanSet *deleted);

}  // namespace Gw
