// Wybór urządzenia po kliknięciu "Dodaj" w Supla Cloud. Bez sprzętu.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

constexpr uint16_t PAIR_WINDOW_S = 120;

// deliberate = pierwszy raz słyszane po kliknięciu albo naciśnięty przycisk.
// Takie wygrywa po 6 s; dopiero po 20 s bierzemy najsilniejsze ze znanych.
constexpr bool pairReady(uint32_t elapsedMs, bool deliberate) {
  return elapsedMs >= (deliberate ? 6000u : 20000u);
}

constexpr int pairScore(bool deliberate, int rssi) {
  return rssi + (deliberate ? 1000 : 0);
}

}  // namespace Gw
