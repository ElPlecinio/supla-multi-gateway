// Ile kanałów jeszcze się zmieści: wolne numery w Supli i wolna pamięć RAM.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

// minFree: najmniej wolnego RAM od startu, reserve: ile ma zostać,
// perChannel: ile RAM bierze jeden kanał
constexpr int channelRoom(int freeChannels, uint32_t minFree, uint32_t reserve,
                          uint32_t perChannel) {
  if (freeChannels <= 0 || minFree <= reserve) return 0;
  uint32_t byRam = (minFree - reserve) / (perChannel ? perChannel : 1);
  return byRam < static_cast<uint32_t>(freeChannels) ? static_cast<int>(byRam)
                                                     : freeChannels;
}

}  // namespace Gw
