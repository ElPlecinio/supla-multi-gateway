// Odbiornik wM-Bus T1 (868,95 MHz) na drugim CC1101: liczniki wody Apator.
// Moduł jest na tej samej magistrali SPI co 433 MHz. Biblioteka rtl_433_ESP
// i ten kod używają jednego obiektu SPI, którego blokada pilnuje kolejności.
// Odczyty trafiają do rfReceiver.pushRaw() tak samo jak ramki 433 MHz.
// Opis ramki i odszyfrowania: docs/licznik-wody-apator.md
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Arduino.h>

#include "wmbus_tuning.h"

namespace Gw {

class WmbusReceiver {
 public:
  // Wołać przed uruchomieniem 433 MHz: odcina moduł od magistrali (CS = 1)
  void prepareBus();
  // Wołać po rfReceiver.begin(), które uruchamia magistralę SPI
  void begin();

  // Skaner przejmuje moduł. pause(true) czeka, aż odbiornik go zwolni.
  bool pause(bool on);

  bool isRunning() const { return running; }
  uint32_t frameCount() const { return frames; }      // ramki z dobrym CRC
  uint32_t badKeyCount() const { return badKey; }     // klucz nie pasuje
  uint32_t otherCount() const { return others; }      // inne typy liczników
  int offsetKhz() const { return offsetHz / 1000; }   // bieżące dostrojenie

 private:
  static void taskEntry(void *arg);
  void task();
  bool initChip();
  void tune(int32_t hz);
  void receive();
  void handleFrame(const uint8_t *f, int len, int rssi, int feHz);

  volatile bool running = false;
  volatile bool pauseAsked = false;
  volatile bool paused = false;
  volatile uint32_t frames = 0;
  volatile uint32_t badKey = 0;
  volatile uint32_t others = 0;
  volatile int32_t offsetHz = 0;
  WmbusTuning tuning;
};

extern WmbusReceiver wmbusReceiver;

}  // namespace Gw
