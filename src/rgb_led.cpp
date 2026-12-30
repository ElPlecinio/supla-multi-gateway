// SPDX-License-Identifier: GPL-3.0-or-later
#include "rgb_led.h"

#include <Arduino.h>
#include <SuplaDevice.h>
#include <WiFi.h>
#include <supla/network/html/status_led_parameters.h>
#include <supla/network/web_sender.h>
#include <supla/storage/config.h>
#include <supla/storage/config_tags.h>
#include <supla/storage/storage.h>

#include "config.h"
#include "led_pattern.h"
#include "radio_group.h"
#include "rf_devices.h"
#include "rf_receiver.h"
#include "wmbus_receiver.h"

namespace Gw {

namespace {

constexpr uint32_t kFlashMs = 120;

bool ota = false;
uint32_t flashColor = 0;
uint32_t flashAt = 0;

int readMode() {
  int8_t v = LED_ALL;
  auto cfg = Supla::Storage::ConfigInstance();
  if (cfg) cfg->getInt8(Supla::ConfigTag::StatusLedCfgTag, &v);
  return v;
}

void show(uint32_t color) {
  static uint32_t shown = 0xFFFFFFFF;  // przy starcie zawsze ustaw kolor
  if (color == shown) return;
  shown = color;
  rgbLedWrite(RGB_LED_GPIO, color >> 16, (color >> 8) & 0xFF, color & 0xFF);
}

// Objaśnienie sygnałów pod ustawieniem; musi się zgadzać z ledColor()
constexpr const char kLegend[] =
    "<style>.gwl{margin:8px 0;text-align:left}.gwl summary{cursor:pointer;"
    "padding:8px 10px;font-weight:bold;background:#eef1f4;color:#222;"
    "border-radius:6px}.gwl td{padding:6px 4px;color:#222}"
    ".gwl i{display:inline-block;width:12px;height:12px;margin-right:8px;"
    "border:1px solid #999;border-radius:50%;vertical-align:-1px}</style>"
    "<details class=\"gwl\"><summary>Co oznaczają sygnały diody</summary>"
    "<table>"
    "<tr><td><i style=\"background:#00a63f\"></i>zielony, krótko co 4 s</td>"
    "<td>wszystko działa</td></tr>"
    "<tr><td><i style=\"background:#00a63f\"></i>zielony, miga szybko</td>"
    "<td>auto dodawanie włączone, szuka nowych urządzeń</td></tr>"
    "<tr><td><i style=\"background:#fff\"></i>biały błysk</td>"
    "<td>odebrano sygnał 433 (np. pilot)</td></tr>"
    "<tr><td><i style=\"background:#00c8d7\"></i>błękitny błysk</td>"
    "<td>odebrano licznik 868</td></tr>"
    "<tr><td><i style=\"background:#a020c0\"></i>fioletowy, 1 mignięcie</td>"
    "<td>moduł 433 nie odpowiada - sprawdź przewody</td></tr>"
    "<tr><td><i style=\"background:#a020c0\"></i>fioletowy, 2 mignięcia</td>"
    "<td>moduł 868 nie odpowiada - sprawdź przewody</td></tr>"
    "<tr><td><i style=\"background:#a020c0\"></i>fioletowy, na zmianę 1 i 2</td>"
    "<td>nie odpowiadają oba moduły</td></tr>"
    "<tr><td><i style=\"background:#f0b400\"></i>żółty miga</td>"
    "<td>brak połączenia z Suplą</td></tr>"
    "<tr><td><i style=\"background:#e02020\"></i>czerwony miga</td>"
    "<td>brak WiFi</td></tr>"
    "<tr><td><i style=\"background:#2060ff\"></i>niebieski miga</td>"
    "<td>tryb konfiguracji</td></tr>"
    "<tr><td><i style=\"background:#fff\"></i>biały ciągle</td>"
    "<td>trwa aktualizacja - nie odłączaj zasilania</td></tr>"
    "</table><p>\"Tylko problemy\" pomija zielony i błyski po odebraniu "
    "sygnału.</p></details>";

// To samo ustawienie, co "Status LED" biblioteki Supla, tylko po polsku
class LedHtml : public Supla::Html::StatusLedParameters {
 public:
  void send(Supla::WebSender *sender) override {
    int mode = readMode();
    sender->labeledField("led", "Dioda", [&]() {
      sender->selectTag("led", "led").body([&]() {
        sender->selectOption(LED_ALL, "wszystkie sygnały", mode == LED_ALL);
        sender->selectOption(LED_PROBLEMS, "tylko problemy",
                             mode == LED_PROBLEMS);
        sender->selectOption(LED_OFF, "zawsze wyłączona", mode == LED_OFF);
      });
    });
    sender->send(kLegend);
  }
};

}  // namespace

void ledCreateHtml() { new LedHtml(); }

void ledFrame(uint16_t band) {
  if (band == 433) {
    flashColor = 0x202020;  // biały
  } else if (band == 868) {
    flashColor = 0x002020;  // błękitny
  } else {
    return;  // Bluetooth nadaje bez przerwy
  }
  flashAt = millis();
}

void ledOta(bool active) {
  ota = active;
  if (active && readMode() != LED_OFF) show(0x101010);
}

void ledLoop() {
  uint32_t now = millis();
  if (flashColor && now - flashAt >= kFlashMs) flashColor = 0;
  static uint32_t modeAt = 0;
  static int mode = LED_ALL;
  if (!modeAt || now - modeAt >= 1000) {
    modeAt = now | 1;
    mode = readMode();
  }
  LedState s = {};
  s.now = now;
  s.mode = mode;
  s.ota = ota;
  s.config = SuplaDevice.getDeviceMode() == Supla::DEVICE_MODE_CONFIG;
  s.wifi = WiFi.status() == WL_CONNECTED;
  s.supla = SuplaDevice.getCurrentStatus() == STATUS_REGISTERED_AND_READY;
  s.radio433 = rfReceiver.isRunning();
  s.radio868 = wmbusReceiver.isRunning();
  s.adding = autoAddLeftS(2400) || autoAddLeftS(433) || autoAddLeftS(868) ||
             rfDevices.pairingActive();
  s.flash = flashColor;
  show(ledColor(s));
}

}  // namespace Gw
