// SPDX-License-Identifier: GPL-3.0-or-later
#include "rf_receiver.h"

#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
// Najpierw rtl_433_ESP.h: odsłania rejestry radia (RADIOLIB_LOW_LEVEL)
#include <rtl_433_ESP.h>
#include <RadioLib.h>
#include <esp_heap_caps.h>
#include <supla/log_wrapper.h>

#include "event_log.h"
#include "meter_fields.h"
#include "raw_log.h"
#include "scanner.h"
#include "tx433.h"

#ifndef RF_MODULE_FREQUENCY
#define RF_MODULE_FREQUENCY 433.92
#endif

// Radio z rtl_433_ESP.cpp
extern CC1101 radio;

namespace Gw {

RfReceiver rfReceiver;

namespace {

constexpr int kJsonMax = 512;
constexpr int kQueueLen = 16;

struct RawMsg {
  char json[kJsonMax];
};

rtl_433_ESP rf;
char rfMessageBuffer[kJsonMax];
QueueHandle_t rawQueue = nullptr;

// Ostatni rozpoznany sygnał. Obie funkcje zwrotne działają w zadaniu dekodera:
// najpierw wynik dekodowania, potem surowe impulsy tego samego sygnału.
constexpr uint32_t kAfterKnownMs = 1000;
uint32_t knownMs = 0;

void onRtl433Message(char *message) {
  // Fałszywe "Audiovox" z pilotów 24-bitowych: przy trzymaniu przycisku
  // biblioteka zgłasza je po kilka razy i zapychała kolejkę, przez co ramka
  // z decodeFixedCode() przepadała. Odrzucamy je już tutaj.
  if (message && strstr(message, "\"Audiovox-PROOE3B\"")) {
    return;
  }
  if (message && strstr(message, "\"model\"")) knownMs = millis() | 1;
  rfReceiver.pushRaw(message);
}

// Piloty ze stałym kodem (EV1527, PT2262 i zgodne): 24 bity PWM + impuls
// synchronizacji z długą przerwą, powtarzane przy trzymaniu przycisku.
// Biblioteka część z nich odrzuca albo bierze za inne urządzenie, dlatego
// dekodujemy je sami z surowych impulsów. Zwraca true, gdy ten sam kod
// wystąpił co najmniej 2 razy w jednym nadaniu.
constexpr int kFixedBits = 24;

// times: zmierzone czasy impulsów, potrzebne do ponownego nadania
bool decodeFixedCode(const int *pulse, const int *gap, int n, uint32_t *out,
                     FixedCode *times) {
  uint32_t candidate = 0;
  int repeats = 0;
  int start = 0;
  for (int i = 0; i < n; i++) {
    // przerwa synchronizacji (albo koniec nadania) zamyka ramkę
    bool last = (i == n - 1);
    if (!last && gap[i] < 4 * (pulse[start] + gap[start]) && i != start) {
      continue;
    }
    if (!last && i == start && gap[i] < 4000) {
      continue;
    }
    int len = i - start;  // bity przed impulsem synchronizacji
    if (len == kFixedBits) {
      long sum = 0;
      for (int k = start; k < i; k++) {
        sum += pulse[k] + gap[k];
      }
      long avg = sum / len;
      bool ok = avg > 400 && avg < 4000;
      uint32_t code = 0;
      long sumShort = 0;
      for (int k = start; ok && k < i; k++) {
        long t = pulse[k] + gap[k];
        sumShort += pulse[k] < gap[k] ? pulse[k] : gap[k];
        ok = t > avg * 6 / 10 && t < avg * 14 / 10;
        code = (code << 1) | (pulse[k] > gap[k] ? 1u : 0u);
      }
      if (ok && code != 0 && code != 0xFFFFFFu) {
        if (repeats > 0 && code == candidate) {
          repeats++;
        } else {
          candidate = code;
          repeats = 1;
        }
        // Ostatnia przerwa w nadaniu jest ucięta, więc bierzemy wcześniejszą
        if (!last && gap[i] >= 3000 && gap[i] <= 32000) {
          times->gapUs = static_cast<uint16_t>(gap[i]);
        }
        if (repeats >= 2) {
          *out = code;
          times->code = code;
          times->shortUs = static_cast<uint16_t>(sumShort / len);
          times->longUs = static_cast<uint16_t>((sum - sumShort) / len);
          if (!times->gapUs) {
            times->gapUs = static_cast<uint16_t>(
                times->shortUs < 1000 ? 31 * times->shortUs : 31000);
          }
          return true;
        }
      }
    }
    start = i + 1;
  }
  return false;
}

// Kontrola modułu: po zaniku napięcia CC1101 wraca do ustawień fabrycznych
// i milczy, choć program uważa go za sprawny
constexpr int kRegs = 0x2F;  // rejestry ustawień 0x00-0x2E
constexpr uint8_t kStateRx = 13;
uint8_t goodRegs[kRegs];  // zapamiętane po udanym starcie
volatile uint32_t signals = 0;  // wszystkie sygnały, także nierozpoznane

// Bez 0x22 (nadawanie), 0x23-0x26 (strojenie) i 0x27-0x2B (kalibracja
// i testy): te zmieniają się same, a na odbiór nie mają wpływu
constexpr bool isStableReg(int reg) { return reg < 0x22 || reg > 0x2B; }
static_assert(isStableReg(0x0D) && isStableReg(0x21) && !isStableReg(0x22) &&
              !isStableReg(0x2B) && isStableReg(0x2C));

struct RegCheck {
  int count;  // ile rejestrów ma inną wartość niż po starcie
  int reg;    // pierwszy z nich
  uint8_t value;
};

RegCheck checkRegs() {
  RegCheck c = {};
  for (int i = 0; i < kRegs; i++) {
    if (!isStableReg(i)) continue;
    uint8_t v = radio.SPIreadRegister(i);
    // Pojedynczy błąd odczytu to nie awaria
    if (v != goodRegs[i]) v = radio.SPIreadRegister(i);
    if (v == goodRegs[i]) continue;
    if (!c.count) {
      c.reg = i;
      c.value = v;
    }
    c.count++;
  }
  return c;
}

void restartRx() {
  radio.SPIsendCommand(RADIOLIB_CC1101_CMD_IDLE);
  radio.SPIsendCommand(RADIOLIB_CC1101_CMD_RX);
}

// Wołane z zadania dekodera biblioteki, po jej własnych dekoderach
void onRawPulses(const int *pulse, const int *gap, unsigned int count,
                 unsigned long duration, int rssi) {
  signals = signals + 1;
  const int n = static_cast<int>(count);
  if (n < 16) {
    return;
  }
  char json[kJsonMax];
  uint32_t code = 0;
  FixedCode times;
  if (decodeFixedCode(pulse, gap, n, &code, &times)) {
    knownMs = millis() | 1;
    txLearn(times);
    snprintf(json, sizeof(json),
             "{\"model\":\"Pilot\",\"code\":\"%06lX\",\"rssi\":%d,"
             "\"dur_ms\":%lu}",
             static_cast<unsigned long>(code), rssi,
             static_cast<unsigned long>(duration / 1000));
    rfReceiver.pushRaw(json);
    return;
  }
  // Urywki i echa tuż po rozpoznanym nadaniu to nie jest nowe urządzenie
  if (knownMs && millis() - knownMs < kAfterKnownMs) return;
  rawNote433(pulse, gap, n, rssi, duration / 1000);
}

// Dopisuje "/wartość" pola JSON do klucza (liczba albo tekst)
void appendField(char *key, size_t keySize, JsonVariantConst v) {
  if (v.isNull()) {
    return;
  }
  char part[24];
  if (v.is<const char *>()) {
    snprintf(part, sizeof(part), "/%s", v.as<const char *>());
  } else if (v.is<long long>()) {
    snprintf(part, sizeof(part), "/%lld", v.as<long long>());
  } else {
    snprintf(part, sizeof(part), "/%g", v.as<double>());
  }
  strncat(key, part, keySize - strlen(key) - 1);
}

}  // namespace

bool RfReceiver::begin() {
  rawQueue = xQueueCreate(kQueueLen, sizeof(RawMsg));
  if (!rawQueue) {
    SUPLA_LOG_ERROR("RF: queue alloc failed");
    return false;
  }
  // Raz na jakiś czas CC1101 nie odpowiada zaraz po włączeniu zasilania
  return start(3);
}

bool RfReceiver::start(int tries) {
  for (int i = 0; i < tries && !rtl_433_ESP::isInitialized(); i++) {
    if (i) delay(200);
    rf.initReceiver(RF_MODULE_RECEIVER_GPIO, RF_MODULE_FREQUENCY);
  }
  rf.setCallback(onRtl433Message, rfMessageBuffer, kJsonMax);
  rf.setRawPulsesCallback(onRawPulses);
  running = rtl_433_ESP::isInitialized() &&
            rtl_433_ESP::lastError() == rtl_433_ESPError::None;
  if (running) {
    rtl_433_ESP::spiTake(portMAX_DELAY);
    for (int i = 0; i < kRegs; i++) goodRegs[i] = radio.SPIreadRegister(i);
    rtl_433_ESP::spiGive();
    rf.enableReceiver();
    SUPLA_LOG_INFO("RF: CC1101 433 MHz receiver started (%.2f MHz)",
                   (double)RF_MODULE_FREQUENCY);
  } else {
    SUPLA_LOG_ERROR("RF: CC1101 init failed (error %d) - check wiring",
                    static_cast<int>(rtl_433_ESP::lastError()));
  }
  return running;
}

void RfReceiver::describeFailure(char *out, size_t size) const {
  const auto e = rtl_433_ESP::lastError();
  if (e == rtl_433_ESPError::OutOfMemory) {
    snprintf(out, size, "za mało pamięci, największy wolny blok %u B",
             static_cast<unsigned>(heap_caps_get_largest_free_block(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_32BIT)));
  } else if (e == rtl_433_ESPError::RadioInitialization) {
    const int v = radio.getChipVersion();
    snprintf(out, size, "%s (wersja układu 0x%02X)",
             v <= 0 || v == 0xFF ? "moduł milczy, sprawdź przewody i zasilanie"
                                 : "moduł odpowiada, ale nie przyjmuje ustawień",
             static_cast<unsigned>(v) & 0xFF);
  } else {
    snprintf(out, size, "błąd programu %d", static_cast<int>(e));
  }
}

void RfReceiver::checkChip(uint32_t now) {
  static uint32_t last = 0;
  static uint32_t tunedAt = 0;
  static uint32_t fixes = 0;
  static RadioWatch watch;
  if (now - last < 15000 || txBusy() || scanUses433()) return;
  last = now;
  if (!rtl_433_ESP::spiTake(50)) return;
  const int version = radio.getChipVersion();
  const bool answers = version > 0 && version != 0xFF;
  const RegCheck lost = answers ? checkRegs() : RegCheck{};
  const int changed = lost.count;
  int state = radio.SPIreadRegister(RADIOLIB_CC1101_REG_MARCSTATE) & 0x1F;
  if (answers && changed) {
    radio.SPIsendCommand(RADIOLIB_CC1101_CMD_IDLE);
    for (int i = 0; i < kRegs; i++) radio.SPIwriteRegister(i, goodRegs[i]);
    restartRx();
  } else if (answers && state != kStateRx) {
    delay(3);  // mógł się właśnie stroić
    state = radio.SPIreadRegister(RADIOLIB_CC1101_REG_MARCSTATE) & 0x1F;
    if (state != kStateRx) restartRx();
  } else if (answers && now - tunedAt >= 5 * 60000UL) {
    // Strojenie od nowa: po zmianie temperatury układ potrafi ogłuchnąć
    const auto s = rtl_433_ESP::statusSnapshot();
    if (s.currentRssi <= s.rssiThreshold) {
      tunedAt = now;
      restartRx();
    }
  }
  const int left = changed ? checkRegs().count : 0;
  rtl_433_ESP::spiGive();

  if (int what = watch.update(answers, now)) {
    logEvent(what == 1 ? LogLevel::Important : LogLevel::Normal,
             what == 1
                 ? "Radio 433 MHz przestało odpowiadać (wersja układu 0x%02X)"
                 : "Radio 433 MHz znów odpowiada (wersja układu 0x%02X)",
             static_cast<unsigned>(version) & 0xFF);
  }
  const bool stopped = answers && !changed && state != kStateRx;
  if (!answers || (!changed && !stopped)) return;
  fixes++;
  if (fixes > 5 && fixes % 50) return;  // nie zapełniać dziennika
  if (changed) {
    logEvent(LogLevel::Important,
             "Radio 433 MHz zgubiło ustawienia: %d, rejestr 0x%02X ma %02X "
             "zamiast %02X, %s, raz nr %lu",
             changed, lost.reg, lost.value, goodRegs[lost.reg],
             left ? "nie udało się przywrócić" : "przywrócone",
             static_cast<unsigned long>(fixes));
  } else {
    logEvent(LogLevel::Important,
             "Radio 433 MHz przerwało odbiór (stan %d), wznowione, raz nr %lu",
             state, static_cast<unsigned long>(fixes));
  }
}

// Stan odbioru po 1 i 5 minutach od startu, potem co godzinę
void RfReceiver::logState(uint32_t now) {
  static uint32_t next = 60000;
  if (static_cast<int32_t>(now - next) < 0 || scanUses433()) return;
  next = now + (now < 4 * 60000UL ? 4 * 60000UL : 60 * 60000UL);
  const auto s = rtl_433_ESP::statusSnapshot();
  logEvent(LogLevel::Normal,
           "Radio 433 MHz: tło %d dBm, próg %d, teraz %d; sygnały %lu, "
           "odczytane %lu, utracone %u",
           s.averageRssi, s.rssiThreshold, s.currentRssi,
           static_cast<unsigned long>(signals),
           static_cast<unsigned long>(received),
           s.droppedCaptureBuffers + s.droppedDecoderQueue);
}

void RfReceiver::loop() {
  if (running) {
    rf.loop();
    const uint32_t now = millis();
    checkChip(now);
    logState(now);
    return;
  }
  // Moduł nie ruszył: ponawiaj co minutę, po 10 próbach co 10 minut
  static uint32_t last = 0;
  static uint32_t tries = 0;
  if (!rawQueue || millis() - last < (tries < 10 ? 60000UL : 600000UL)) return;
  last = millis();
  tries++;
  if (start(1)) {
    logEvent(LogLevel::Normal, "Radio 433 MHz ruszyło po ponowieniu nr %lu",
             static_cast<unsigned long>(tries));
  }
}

void RfReceiver::pushRaw(const char *json, bool from433) {
  if (!rawQueue || !json) {
    return;
  }
  RawMsg msg;
  strncpy(msg.json, json, sizeof(msg.json) - 1);
  msg.json[sizeof(msg.json) - 1] = '\0';
  if (xQueueSend(rawQueue, &msg, 0) == pdTRUE) {
    if (from433) received = received + 1;
  } else {
    dropped++;
  }
}

bool RfReceiver::poll(RfEvent *ev) {
  if (!rawQueue) {
    return false;
  }
  RawMsg msg;
  while (xQueueReceive(rawQueue, &msg, 0) == pdTRUE) {
    // Podgląd każdej ramki na USB (uruchamianie, dobór pilotów)
    SUPLA_LOG_INFO("RF RX: %s", msg.json);
    if (parse(msg.json, ev)) {
      return true;
    }
  }
  return false;
}

// Pierwsze istniejące pole z listy jako liczba
static bool firstNumber(JsonDocument &doc, const char *const *names, size_t n,
                        double *out) {
  for (size_t i = 0; i < n; i++) {
    JsonVariantConst v = doc[names[i]];
    if (!v.isNull() && (v.is<double>() || v.is<long long>())) {
      *out = v.as<double>();
      return true;
    }
  }
  return false;
}

// Stan "otwarte/ruch/alarm" (true) z typowych pól rtl_433
static bool contactState(JsonDocument &doc, bool *open) {
  static const char *const kTrue[] = {"contact_open", "motion", "alarm",
                                      "water_alarm", "smoke"};
  for (const char *f : kTrue) {
    JsonVariantConst v = doc[f];
    if (!v.isNull()) {
      *open = v.as<int>() != 0;
      return true;
    }
  }
  JsonVariantConst closed = doc["closed"];
  if (!closed.isNull()) {
    *open = closed.as<int>() == 0;
    return true;
  }
  return false;
}

#define NUM(arr, out) firstNumber(doc, arr, sizeof(arr) / sizeof(arr[0]), out)

bool RfReceiver::parse(const char *json, RfEvent *ev) {
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, json);
  if (err) {
    SUPLA_LOG_DEBUG("RF: bad JSON: %s", err.c_str());
    return false;
  }
  const char *model = doc["model"] | "";
  if (model[0] == '\0') {
    // statusy biblioteki i ramki bez dekodera
    return false;
  }
  if (strcmp(model, "Audiovox-PROOE3B") == 0) {
    // Fałszywe dopasowanie zwykłych pilotów 24-bitowych (oryginał nadaje na
    // 303 MHz, tylko w USA). Właściwy kod daje decodeFixedCode().
    return false;
  }

  *ev = RfEvent();
  strncpy(ev->model, model, sizeof(ev->model) - 1);

  // Klucz: model / id / kanał [/ przycisk]
  strncpy(ev->key, model, sizeof(ev->key) - 1);
  appendField(ev->key, sizeof(ev->key), doc["id"]);
  appendField(ev->key, sizeof(ev->key), doc["channel"]);

  double v = 0;
  static const char *const kTempC[] = {"temperature_C", "temperature_1_C"};
  static const char *const kTempF[] = {"temperature_F", "temperature_1_F"};
  if (NUM(kTempC, &v)) {
    ev->caps |= CAP_TEMP;
    ev->temperature = v;
  } else if (NUM(kTempF, &v)) {
    ev->caps |= CAP_TEMP;
    ev->temperature = (v - 32.0) * 5.0 / 9.0;
  }
  static const char *const kHumi[] = {"humidity", "humidity_1"};
  if (NUM(kHumi, &v)) {
    ev->caps |= CAP_HUMI;
    ev->humidity = v;
  }
  static const char *const kHpa[] = {"pressure_hPa"};
  static const char *const kKpa[] = {"pressure_kPa"};
  if (NUM(kHpa, &v)) {
    ev->caps |= CAP_PRESSURE;
    ev->pressure = v;
  } else if (NUM(kKpa, &v)) {
    ev->caps |= CAP_PRESSURE;
    ev->pressure = v * 10.0;
  }
  static const char *const kWindMs[] = {"wind_avg_m_s", "wind_speed_m_s",
                                        "wind_max_m_s"};
  static const char *const kWindKmh[] = {"wind_avg_km_h", "wind_speed_km_h",
                                         "wind_max_km_h"};
  static const char *const kWindMph[] = {"wind_avg_mi_h", "wind_max_mi_h"};
  if (NUM(kWindMs, &v)) {
    ev->caps |= CAP_WIND;
    ev->wind = v;
  } else if (NUM(kWindKmh, &v)) {
    ev->caps |= CAP_WIND;
    ev->wind = v / 3.6;
  } else if (NUM(kWindMph, &v)) {
    ev->caps |= CAP_WIND;
    ev->wind = v * 0.44704;
  }
  static const char *const kRainMm[] = {"rain_mm"};
  static const char *const kRainIn[] = {"rain_in"};
  if (NUM(kRainMm, &v)) {
    ev->caps |= CAP_RAIN;
    ev->rain = v;
  } else if (NUM(kRainIn, &v)) {
    ev->caps |= CAP_RAIN;
    ev->rain = v * 25.4;
  }
  // Liczniki wM-Bus (nazwy pól jak w wmbusmeters)
  static const char *const kWater[] = {"total_m3"};
  if (NUM(kWater, &v)) {
    ev->caps |= CAP_WATER;
    ev->water = v;
  }
  static const char *const kHeat[] = {"total_energy_consumption_kwh"};
  if (NUM(kHeat, &v)) {
    ev->caps |= CAP_HEAT;
    ev->heat = v;
  }
  static const char *const kLux[] = {"light_lux", "lux"};
  if (NUM(kLux, &v)) {
    ev->caps |= CAP_LUX;
    ev->lux = v;
  }
  static const char *const kUv[] = {"uvi", "uv"};
  if (NUM(kUv, &v)) {
    ev->caps |= CAP_UV;
    ev->uv = v;
  }
  static const char *const kMoist[] = {"moisture"};
  if (NUM(kMoist, &v)) {
    ev->caps |= CAP_MOISTURE;
    ev->moisture = v;
  }
  bool open = false;
  if (contactState(doc, &open)) {
    ev->caps |= CAP_CONTACT;
    ev->contact = open;
  }

  // Dodatkowe pola z Bluetooth (ble_receiver.cpp)
  if (!doc["ble_motion"].isNull()) {
    ev->caps |= CAP_MOTION;
    ev->motion = doc["ble_motion"].as<bool>();
  }
  if (!doc["ble_presence"].isNull()) ev->caps |= CAP_PRESENCE;
  if (!doc["ble_press"].isNull()) {
    ev->caps |= CAP_BUTTON;
    ev->press = doc["ble_press"].as<int>();
  }
  JsonObjectConst gp = doc["gp"];
  for (int i = 0; !gp.isNull() && i < GP_COUNT; i++) {
    JsonVariantConst g = gp[GP_FIELDS[i].key];
    if (g.is<float>()) {
      ev->gpMask |= 1ULL << i;
      ev->gp[i] = g.as<float>();
    }
  }
  if (gp.isNull()) {
    ev->gpMask |= readMeter(
        [&](const char *name, double *out) {
          return firstNumber(doc, &name, 1, out);
        },
        ev->gp);
  }
  strlcpy(ev->label, doc["label"] | "", sizeof(ev->label));

  if (ev->caps == 0 && ev->gpMask == 0) {
    // Piloty: rtl_433 podaje przycisk w jednym z tych pól
    static const char *const kButtonFields[] = {"button", "cmd", "unit",
                                                "code", "key", "state"};
    for (const char *field : kButtonFields) {
      if (!doc[field].isNull()) {
        appendField(ev->key, sizeof(ev->key), doc[field]);
        ev->caps |= CAP_BUTTON;
        break;
      }
    }
  }

  if (!doc["battery_ok"].isNull()) {
    ev->batteryOk = doc["battery_ok"].as<int>() ? 1 : 0;
  }
  int pct = doc["battery_pct"] | -1;
  if (pct >= 0 && pct <= 100) {
    ev->batteryPct = pct;
    ev->batteryOk = pct >= 10 ? 1 : 0;
  }
  ev->rssi = doc["rssi"] | 0;
  ev->durationMs = doc["dur_ms"] | 0UL;
  float mhz = doc["mhz"] | 0.0f;
  int band = doc["band"] | 0;
  if (band > 0) {
    ev->band = band;
  } else if (mhz > 600) {
    ev->band = 868;
  }
  return true;
}

}  // namespace Gw
