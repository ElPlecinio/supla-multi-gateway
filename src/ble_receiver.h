// Termometry Bluetooth LE: skan NimBLE + dekoder Theengs (ten sam, którego
// używa Theengs Gateway). Odczyty trafiają do rfReceiver.pushRaw(), więc
// "Dodaj" i kanały Supli działają tak samo jak przy 433 MHz.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

class BleReceiver {
 public:
  bool begin();  // po rfReceiver.begin(), bo korzysta z jego kolejki
  bool isRunning() const { return running; }
  void pause();   // na czas aktualizacji programu
  void resume();
  uint32_t readingCount() const { return readings; }  // odczyty i zdarzenia
  void countReading() { readings = readings + 1; }    // tylko z zadania "ble"
  uint32_t droppedCount() const { return dropped; }   // przepełniona kolejka

 private:
  static void taskEntry(void *arg);
  void task();

  bool running = false;
  volatile uint32_t readings = 0;
  volatile uint32_t dropped = 0;
  friend class BleCallbacks;
};

extern BleReceiver bleReceiver;

}  // namespace Gw
