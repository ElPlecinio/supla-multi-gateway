// SPDX-License-Identifier: GPL-3.0-or-later
#include "radio_group.h"

#include <Arduino.h>
#include <supla/control/virtual_relay.h>
#include <supla/log_wrapper.h>
#include <supla/protocol/supla_srpc.h>

#include "config.h"
#include "cloud_sync.h"
#include "event_log.h"

namespace Gw {
namespace {

constexpr uint32_t kWindowMs = RF_AUTO_ADD_MIN * 60UL * 1000UL;
constexpr uint32_t kWindowMaxMs = 24 * 3600000UL;
constexpr uint32_t kLeftMagic = 0x41444431;

// Każde dodanie kończy się restartem, a okno ma trwać dalej. Ta pamięć
// przetrwa restart programowy, ale nie wyłączenie zasilania.
struct Left {
  uint32_t magic;
  uint32_t ms[3];
};
RTC_NOINIT_ATTR Left left;

class RadioSwitch : public Supla::Control::VirtualRelay {
 public:
  RadioSwitch(uint8_t id, const char *name, const char *caption, int number)
      : Supla::Control::VirtualRelay(SUPLA_BIT_FUNC_STAIRCASETIMER),
        id(id),
        name(name) {
    auto ch = getChannel();
    if (!ch->setChannelNumber(number)) {
      SUPLA_LOG_ERROR("RF: cannot set channel number %d", number);
    }
    // Bez podurządzenia: w Supla Cloud przełączniki stoją na górze, obok
    // alarmu. Ten element tylko przesyła nazwę swojej grupy.
    ch->setDefaultFunction(SUPLA_CHANNELFNC_STAIRCASETIMER);
    ch->setFlag(SUPLA_CHANNEL_FLAG_ALWAYS_ALLOW_CHANNEL_DELETION);
    setInitialCaption(caption);
    setDefaultStateOff();
  }

  void onLoadConfig(SuplaDeviceClass *sdc) override {
    Supla::Control::VirtualRelay::onLoadConfig(sdc);
    // Do 0.7.0 był to zwykły włącznik i taka funkcja jest zapisana
    if (!isStaircaseFunction()) {
      setAndSaveFunction(SUPLA_CHANNELFNC_STAIRCASETIMER);
    }
  }

  // Zawsze automat schodowy. Supla może pamiętać zwykły włącznik; przyjęty,
  // wróciłby przy ponownym łączeniu, np. po usunięciu kanału w Supla Cloud.
  bool setAndSaveFunction(uint32_t function) override {
    if (function != 0) function = SUPLA_CHANNELFNC_STAIRCASETIMER;
    bool changed = Supla::Control::VirtualRelay::setAndSaveFunction(function);
    // Przy zmianie funkcji w trakcie pracy biblioteka wpisuje swoje 10 s
    if (changed && function != 0 && getStoredTurnOnDurationMs() == 10000) {
      setStoredTurnOnDurationMs(kWindowMs);
    }
    return changed;
  }

  void onInit() override {
    // 10 s to wartość domyślna biblioteki, czyli czasu nikt nie ustawiał
    uint32_t ms = getStoredTurnOnDurationMs();
    if (ms < 1000 || ms == 10000) {
      setStoredTurnOnDurationMs(kWindowMs);
    }
    Supla::Control::VirtualRelay::onInit();
  }

  // Czas włączenia ustawiony w Supla Cloud
  uint32_t windowMs() {
    uint32_t ms = getStoredTurnOnDurationMs();
    return ms >= 1000 ? ms : kWindowMs;
  }

  // Dalszy ciąg po restarcie: odliczanie od tego, co zostało
  void resume(uint32_t ms) {
    uint32_t full = getStoredTurnOnDurationMs();
    setStoredTurnOnDurationMs(ms);
    turnOn(ms);
    setStoredTurnOnDurationMs(full);
  }

  void onRegistered(Supla::Protocol::SuplaSrpc *s) override {
    Supla::Control::VirtualRelay::onRegistered(s);
    srpc = s;
    detailsSent = false;
  }

  bool iterateConnected() override {
    if (!detailsSent && srpc) {
      detailsSent = true;
      TDS_SubdeviceDetails d = {};
      d.SubDeviceId = id;
      strlcpy(d.Name, name, sizeof(d.Name));
      // Supla Cloud pokazuje to jako "P/C: ..."; wersję programu pomijamy,
      // bo jest taka sama dla wszystkich grup
      static const char *const kModules[] = {
          "ESP32-S3 Bluetooth LE", "CC1101 433,92 MHz", "CC1101 868,95 MHz"};
      strlcpy(d.ProductCode, kModules[id - 1], sizeof(d.ProductCode));
      srpc->sendSubdeviceDetails(&d);
      return false;
    }
    return Supla::Control::VirtualRelay::iterateConnected();
  }

 private:
  uint8_t id;
  const char *name;
  Supla::Protocol::SuplaSrpc *srpc = nullptr;
  bool detailsSent = false;
};

struct Group {
  RadioSwitch *sw = nullptr;
  bool on = false;
  uint32_t since = 0;   // początek w tym uruchomieniu
  uint32_t length = 0;  // ile ma jeszcze trwać od since
};
Group groups[3];

}  // namespace

uint8_t radioGroupId(uint16_t band) {
  return band == 2400 ? 1 : band == 868 ? 3 : 2;
}

void radioGroupsCreate() {
  static const char *const kNames[] = {"Bluetooth", "Radio 433 MHz",
                                       "Radio 868 MHz"};
  static const char *const kCaptions[] = {"Auto dodawanie Bluetooth",
                                          "Auto dodawanie 433",
                                          "Auto dodawanie 868"};
  for (int i = 0; i < 3; i++) {
    if (syncSkipped(RF_CH_SWITCH + i)) continue;
    groups[i].sw =
        new RadioSwitch(i + 1, kNames[i], kCaptions[i], RF_CH_SWITCH + i);
  }
  if (left.magic != kLeftMagic) left = {kLeftMagic, {0, 0, 0}};
}

void radioGroupsLoop() {
  uint32_t now = millis();
  static bool first = true;
  for (int i = 0; i < 3; i++) {
    Group &g = groups[i];
    if (!g.sw) continue;
    if (first && left.ms[i] > 0 && left.ms[i] <= kWindowMaxMs) {
      g.on = true;
      g.since = now;
      g.length = left.ms[i];
      g.sw->resume(g.length);
      SUPLA_LOG_INFO("RF: auto add %d continues, %lu s left", i + 1,
                     static_cast<unsigned long>(g.length / 1000));
    }
    bool on = g.sw->isOn();
    if (on && !g.on) {
      g.since = now;
      g.length = g.sw->windowMs();
      SUPLA_LOG_INFO("RF: auto add %d on", i + 1);
      logEvent(LogLevel::Normal, "Włączono auto dodawanie (%s)",
               i == 0 ? "Bluetooth" : i == 1 ? "433 MHz" : "868 MHz");
    }
    if (on && now - g.since >= g.length) {
      g.sw->turnOff();
      on = false;
      SUPLA_LOG_INFO("RF: auto add %d time is up", i + 1);
    }
    if (!on && g.on) {
      logEvent(LogLevel::Normal, "Wyłączono auto dodawanie (%s)",
               i == 0 ? "Bluetooth" : i == 1 ? "433 MHz" : "868 MHz");
    }
    g.on = on;
    left.ms[i] = on ? g.length - (now - g.since) : 0;
  }
  first = false;
}

bool autoAddActive(uint16_t band, uint32_t *sinceMs) {
  const Group &g = groups[radioGroupId(band) - 1];
  if (sinceMs) *sinceMs = g.since;
  return g.on;
}

uint32_t autoAddLeftS(uint16_t band) {
  int i = radioGroupId(band) - 1;
  return groups[i].on ? left.ms[i] / 1000 + 1 : 0;
}

}  // namespace Gw
