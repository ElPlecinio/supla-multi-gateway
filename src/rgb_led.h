// Wbudowana dioda RGB jako diagnostyka bramki (kolory: led_pattern.h)
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

void ledLoop();
void ledFrame(uint16_t band);  // odebrano ramkę: 433 albo 868 (MHz)
void ledOta(bool active);      // działa od razu, także poza loop()
void ledCreateHtml();          // ustawienie diody w panelu

}  // namespace Gw
