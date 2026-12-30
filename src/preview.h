// Podgląd bez hasła: same odczyty, bez ustawień, kluczy i danych konta.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <WebServer.h>

namespace Gw {

void previewBegin(WebServer *server);  // GET /podglad: sama treść
void previewSendPage();

}  // namespace Gw
