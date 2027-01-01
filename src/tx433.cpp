// SPDX-License-Identifier: GPL-3.0-or-later
#include "tx433.h"

#include <Arduino.h>
// Najpierw rtl_433_ESP.h: odsłania rejestry radia (RADIOLIB_LOW_LEVEL)
#include <rtl_433_ESP.h>
#include <RadioLib.h>
#include <esp_heap_caps.h>
#include <string.h>
#include <supla/log_wrapper.h>

#include "event_log.h"
#include "rf_receiver.h"
#include "scanner.h"

// Radio z rtl_433_ESP.cpp
extern CC1101 radio;

namespace Gw {
namespace {

constexpr int kPin = RF_MODULE_GDO0;
constexpr int8_t kPowerDbm = 10;
constexpr uint8_t kPinOff = 0x2E;   // GDO0 odłączone: steruje nim ESP32
constexpr uint8_t kPinData = 0x0D;  // GDO0 podaje odebrany sygnał
constexpr int kHeard = 10;
constexpr int kQueue = 4;

FixedCode heard[kHeard];
int heardNext = 0;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

FixedCode queue[kQueue];
int queued = 0;
rmt_data_t *symbols = nullptr;  // != nullptr: trwa nadawanie
uint32_t startedMs = 0;

bool startTx(const FixedCode &c) {
  symbols = static_cast<rmt_data_t *>(
      heap_caps_calloc(TX_SYMBOLS, sizeof(rmt_data_t),
                       MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (!symbols) return false;
  makePulses(c, [](int i, uint16_t on, uint16_t off) {
    symbols[i].level0 = 1;
    symbols[i].duration0 = on;
    symbols[i].level1 = 0;
    symbols[i].duration1 = off;
  });
  if (!rtl_433_ESP::spiTake(200)) {
    heap_caps_free(symbols);
    symbols = nullptr;
    return false;
  }
  rtl_433_ESP::disableReceiver();
  radio.SPIsendCommand(RADIOLIB_CC1101_CMD_IDLE);
  // Najpierw moduł puszcza przewód, dopiero potem ESP32 go przejmuje
  int state = radio.SPIsetRegValue(RADIOLIB_CC1101_REG_IOCFG0, kPinOff, 5, 0);
  state |= radio.setOutputPower(kPowerDbm);
  bool ok = state == RADIOLIB_ERR_NONE &&
            rmtInit(kPin, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, 1000000);
  if (ok) {
    rmtSetEOT(kPin, 0);
    radio.SPIsendCommand(RADIOLIB_CC1101_CMD_TX);
    delayMicroseconds(1000);  // strojenie nadajnika
    ok = rmtWriteAsync(kPin, symbols, TX_SYMBOLS);
  }
  rtl_433_ESP::spiGive();
  startedMs = millis();
  return ok;
}

void endTx() {
  rtl_433_ESP::spiTake(portMAX_DELAY);
  radio.SPIsendCommand(RADIOLIB_CC1101_CMD_IDLE);
  rmtDeinit(kPin);
  pinMode(kPin, INPUT);
  radio.SPIsetRegValue(RADIOLIB_CC1101_REG_IOCFG0, kPinData, 5, 0);
  radio.SPIsendCommand(RADIOLIB_CC1101_CMD_RX);
  rtl_433_ESP::spiGive();
  rtl_433_ESP::enableReceiver();
  heap_caps_free(symbols);
  symbols = nullptr;
}

}  // namespace

void txLearn(const FixedCode &c) {
  if (!fixedCodeOk(c)) return;
  portENTER_CRITICAL(&mux);
  int slot = -1;
  for (int i = 0; i < kHeard; i++) {
    if (heard[i].code == c.code) slot = i;
  }
  if (slot < 0) {
    slot = heardNext;
    heardNext = (heardNext + 1) % kHeard;
  }
  heard[slot] = c;
  portEXIT_CRITICAL(&mux);
}

bool txKeyFor(const char *pilotKey, char *out, size_t size) {
  if (strncmp(pilotKey, "Pilot/", 6) != 0) return false;
  uint32_t code = strtoul(pilotKey + 6, nullptr, 16);
  FixedCode c;
  portENTER_CRITICAL(&mux);
  for (const auto &h : heard) {
    if (h.code == code) c = h;
  }
  portEXIT_CRITICAL(&mux);
  if (!fixedCodeOk(c)) return false;
  snprintf(out, size, "TX/%06lX/%u/%u/%u", static_cast<unsigned long>(c.code),
           c.shortUs, c.longUs, c.gapUs);
  return true;
}

bool txSend(const char *txKey) {
  FixedCode c;
  if (!rfReceiver.isRunning() || !parseTxKey(txKey, &c) || queued >= kQueue) {
    return false;
  }
  queue[queued++] = c;
  return true;
}

bool txBusy() { return symbols || queued; }

void txLoop() {
  if (symbols) {
    if (rmtTransmitCompleted(kPin) || millis() - startedMs > 3000) endTx();
    return;
  }
  if (!queued) return;
  if (scanRelease433()) return;  // skaner zaraz odda moduł
  FixedCode c = queue[0];
  queued--;
  memmove(&queue[0], &queue[1], queued * sizeof(queue[0]));
  bool ok = startTx(c);
  SUPLA_LOG_INFO("RF TX: %06lX %s", static_cast<unsigned long>(c.code),
                 ok ? "sent" : "FAILED");
  if (ok) {
    logEvent(LogLevel::Detail, "Nadano kod %06lX na 433 MHz",
             static_cast<unsigned long>(c.code));
  } else {
    logEvent(LogLevel::Important, "Nie udało się nadać kodu %06lX",
             static_cast<unsigned long>(c.code));
    if (symbols) endTx();
  }
}

}  // namespace Gw
