// SPDX-License-Identifier: GPL-3.0-or-later
#include "ble_receiver.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
// Bez tego Arduino przy starcie oddaje pamięć Bluetooth i init() pada
#include <esp32-hal-alloc-ble-mem.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <supla/log_wrapper.h>

#include "decoder.h"
#include "raw_log.h"
#include "raw_store.h"
#include "rf_receiver.h"

namespace Gw {

BleReceiver bleReceiver;

namespace {

constexpr int kQueueLen = 16;
constexpr int kDataMax = 31;            // dane w zwykłym rozgłoszeniu BLE
constexpr int kPayloadMax = 62;         // całe rozgłoszenie z odpowiedzią
constexpr uint32_t kReadingMs = 10000;  // te same dane najwyżej co 10 s
constexpr uint32_t kNewPressMs = 1500;  // po takiej ciszy to nowe kliknięcie
constexpr int kSeenMax = 64;

struct Advert {
  uint64_t mac;
  int8_t rssi;
  uint8_t svcLen;
  uint8_t mfgLen;
  bool changingMac;  // telefon: adres zmienia się co kilkanaście minut
  char name[24];
  char uuid[40];
  uint8_t svc[kDataMax];
  uint8_t mfg[kDataMax];
  uint8_t rawLen;
  uint8_t raw[kPayloadMax];
};

struct Seen {
  uint64_t mac;
  uint32_t rawHash;    // ostatnio dekodowane dane
  uint32_t rawMs;
  uint32_t heardMs;    // ostatnia ramka, także pominięta
  uint32_t eventHash;  // ostatni stan: przycisk, otwarcie, ruch
  uint32_t pushMs;
  bool used;
  bool known;  // dekoder rozpoznał urządzenie
};

QueueHandle_t queue = nullptr;
TheengsDecoder decoder;  // używany tylko w zadaniu "ble"
Seen seen[kSeenMax];

void toHex(const uint8_t *data, int len, char *out) {
  static const char k[] = "0123456789abcdef";
  for (int i = 0; i < len; i++) {
    *out++ = k[data[i] >> 4];
    *out++ = k[data[i] & 15];
  }
  *out = '\0';
}

uint32_t hashOf(const void *data, size_t len, uint32_t h) {
  const uint8_t *p = static_cast<const uint8_t *>(data);
  while (len--) h = (h ^ *p++) * 16777619UL;  // FNV-1a
  return h;
}

// Wpis urządzenia; gdy brak miejsca, zajmuje najdawniej słyszane,
// zaczynając od nierozpoznanych (telefony ciągle zmieniają adres)
Seen *findSeen(uint64_t mac, uint32_t now) {
  Seen *slot = nullptr;
  for (Seen &s : seen) {
    if (s.used && s.mac == mac) return &s;
    if (slot && !slot->used) continue;
    if (!slot || !s.used || (slot->known && !s.known) ||
        (slot->known == s.known && now - s.rawMs > now - slot->rawMs)) {
      slot = &s;
    }
  }
  *slot = Seen();
  slot->used = true;
  slot->mac = mac;
  return slot;
}

// Kody przycisków Theengs: 1-5 kliknięcia, 9-11 długie wciśnięcie
int pressCode(int code) {
  if (code >= 1 && code <= 5) return code;
  return code >= 9 && code <= 11 ? 9 : 0;
}

// Pola Theengs -> pola rozumiane przez RfReceiver::parse(). Zwraca false,
// gdy ramka nie niesie nic, co można pokazać w Supli.
bool translate(JsonObjectConst o, JsonObject m, bool changingMac) {
  if (!o["encr"].isNull() && !o["cipher"].isNull()) return false;
  // Termometry Xiaomi wysyłają osobno napięcie i stan nóżek płytki.
  // Bez pominięcia każdy dostałby zbędne kanały.
  bool xiaomiTh = strncmp(o["model_id"] | "", "LYWSD03MMC", 10) == 0;

  static const char *const kDirect[][2] = {
      {"tempc", "temperature_C"}, {"hum", "humidity"},
      {"lux", "light_lux"},       {"darkness", "light_lux"},
      {"moi", "moisture"},        {"windspeed", "wind_avg_m_s"},
  };
  int n = 0;
  for (const auto &d : kDirect) {
    if (!o[d[0]].is<float>()) continue;
    m[d[1]] = o[d[0]].as<float>();
    n++;
  }
  if (o["pres"].is<float>()) {
    float p = o["pres"].as<float>();
    m["pressure_hPa"] = p < 20 ? p * 1000 : p;  // czujniki opon podają bary
    n++;
  }

  // Stany
  if (!xiaomiTh && o["open"].is<bool>()) {
    m["contact_open"] = o["open"].as<bool>() ? 1 : 0;
    n++;
  } else if (o["contact"].is<const char *>()) {
    m["contact_open"] = strcmp(o["contact"] | "", "closed") ? 1 : 0;
    n++;
  } else {
    for (const char *f : {"flag_reed", "alarm"}) {
      if (!o[f].is<bool>()) continue;
      m["contact_open"] = o[f].as<bool>() ? 1 : 0;
      n++;
      break;
    }
  }
  for (const char *f : {"motion", "moving"}) {
    if (!o[f].is<bool>()) continue;
    m["ble_motion"] = o[f].as<bool>();
    n++;
    break;
  }
  if (o["button"].is<int>()) {
    m["ble_press"] = pressCode(o["button"].as<int>());
    n++;
  } else if (o["action"].is<const char *>()) {
    m["ble_press"] = 1;
    n++;
  }

  // Bateria; samo napięcie pokazujemy, gdy czujnik nie podaje procentów
  JsonVariantConst b = o["batt"];
  if (b.is<float>()) m["battery_pct"] = static_cast<int>(b.as<float>());
  for (const char *f : {"batt_low", "lowbatt"}) {
    if (o[f].is<bool>()) m["battery_ok"] = o[f].as<bool>() ? 0 : 1;
  }

  JsonDocument gpDoc;
  JsonObject gp = gpDoc.to<JsonObject>();
  for (const GpField &f : GP_FIELDS) {
    if (!o[f.key].is<float>()) continue;
    if (strcmp(f.key, "volt") == 0 && (xiaomiTh || !b.isNull())) continue;
    gp[f.key] = o[f.key].as<float>();
  }
  // W części rolet Theengs podaje położenie w polu "open"
  if (o["open"].is<int>() && !xiaomiTh) gp["position"] = o["open"].as<int>();
  if (o["weight"].is<float>()) {
    if (strcmp(o["model_id"] | "", "SKALE") == 0) {
      gp["weight_g"] = gp["weight"];
      gp.remove("weight");
    } else if (strcmp(o["unit"] | "kg", "lb") == 0) {
      gp["weight"] = o["weight"].as<float>() * 0.45359237f;
    }
  }
  if (o["sum"].is<float>()) {
    bool kwh = strcmp(o["sumu"] | "", "kWh") == 0;
    gp[kwh ? "sum_kwh" : "sum_m3"] = o["sum"].as<float>();
    if (kwh && o["avg"].is<float>()) gp["avg_kw"] = o["avg"].as<float>();
  }
  n += gp.size();
  if (gp.size()) m["gp"] = gp;

  // Lokalizator nie mierzy niczego: liczy się samo to, że go słychać.
  // Telefony i zegarki (prmac) co chwilę zmieniają adres, więc odpadają.
  const char *type = o["type"] | "";
  bool tag = strcmp(type, "TRACK") == 0 || strcmp(type, "BCON") == 0;
  if (n == 0 && tag && !changingMac && !(o["prmac"] | false)) {
    m["ble_presence"] = 1;
    n++;
  }

  bool manyButtons = o["button1"].is<int>();
  if (n == 0 && !manyButtons) return false;
  char label[40];
  snprintf(label, sizeof(label), "%s %s", o["brand"] | "", o["model"] | "");
  m["label"] = label;
  return true;
}

uint32_t eventHash(JsonObjectConst o, bool *any) {
  static const char *const kFields[] = {
      "open",    "contact", "motion",  "moving",  "flag_reed", "alarm",
      "button",  "button1", "button2", "button3", "button4",   "action"};
  uint32_t h = 2166136261UL;
  bool button = false;
  char v[24];
  for (const char *f : kFields) {
    if (o[f].isNull()) continue;
    *any = true;
    if (strncmp(f, "button", 6) == 0 || strcmp(f, "action") == 0) button = true;
    size_t len = serializeJson(o[f], v, sizeof(v));
    h = hashOf(f, strlen(f), h);
    h = hashOf(v, len, h);
  }
  if (button) {
    int packet = o["packet"] | -1;
    h = hashOf(&packet, sizeof(packet), h);
  }
  return h;
}

void push(JsonObjectConst m) {
  char json[512];
  if (measureJson(m) >= sizeof(json)) return;
  serializeJson(m, json, sizeof(json));
  rfReceiver.pushRaw(json, false);
  bleReceiver.countReading();
}

}  // namespace

// Wołane z zadania NimBLE: tylko kopiuje dane, dekodowanie jest osobno
class BleCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice *d) override {
    Advert a = {};
    a.mac = static_cast<uint64_t>(d->getAddress());
    a.rssi = d->getRSSI();
    a.changingMac = d->getAddress().isRpa() || d->getAddress().isNrpa();
    strlcpy(a.name, d->getName().c_str(), sizeof(a.name));
    if (d->haveManufacturerData()) {
      std::string m = d->getManufacturerData();
      a.mfgLen = min<size_t>(m.size(), kDataMax);
      memcpy(a.mfg, m.data(), a.mfgLen);
    }
    const std::vector<uint8_t> &all = d->getPayload();
    a.rawLen = min<size_t>(all.size(), kPayloadMax);
    memcpy(a.raw, all.data(), a.rawLen);
    int n = d->getServiceDataCount();
    int i = 0;
    do {
      if (i < n) {
        std::string s = d->getServiceData(i);
        a.svcLen = min<size_t>(s.size(), kDataMax);
        memcpy(a.svc, s.data(), a.svcLen);
        strlcpy(a.uuid, d->getServiceDataUUID(i).toString().c_str(),
                sizeof(a.uuid));
      }
      if (!a.svcLen && !a.mfgLen) return;
      if (xQueueSend(queue, &a, 0) != pdTRUE) {
        bleReceiver.dropped = bleReceiver.dropped + 1;
      }
    } while (++i < n);
  }
};

static BleCallbacks callbacks;

bool BleReceiver::begin() {
  queue = xQueueCreate(kQueueLen, sizeof(Advert));
  if (!queue || !NimBLEDevice::init("")) {
    SUPLA_LOG_ERROR("BLE: init failed");
    return false;
  }
  if (xTaskCreatePinnedToCore(taskEntry, "ble", 8192, this, 1, nullptr, 0) !=
      pdPASS) {
    SUPLA_LOG_ERROR("BLE: task failed");
    return false;
  }
  NimBLEScan *scan = NimBLEDevice::getScan();
  // true = także powtórki, bo termometr nadaje ciągle z tego samego adresu
  scan->setScanCallbacks(&callbacks, true);
  // Format BTHome wymaga nazwy, którą czujnik podaje dopiero na zapytanie
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(50);  // reszta czasu radia zostaje dla WiFi
  scan->setMaxResults(0);
  running = scan->start(0, false, true);
  if (running) {
    SUPLA_LOG_INFO("BLE: scan started");
  } else {
    SUPLA_LOG_ERROR("BLE: scan start failed");
  }
  return running;
}

void BleReceiver::pause() {
  if (running) NimBLEDevice::getScan()->stop();
}

void BleReceiver::resume() {
  if (running && !NimBLEDevice::getScan()->isScanning()) {
    NimBLEDevice::getScan()->start(0, false, true);
  }
}

void BleReceiver::taskEntry(void *arg) {
  static_cast<BleReceiver *>(arg)->task();
}

void BleReceiver::task() {
  Advert a;
  for (;;) {
    xQueueReceive(queue, &a, portMAX_DELAY);
    uint32_t now = millis();
    Seen *dev = findSeen(a.mac, now);
    uint32_t raw = hashOf(a.svc, a.svcLen, 2166136261UL);
    raw = hashOf(a.mfg, a.mfgLen, raw);
    // Te same dane powtarzane w kółko: nie dekoduj znowu
    bool gap = now - dev->heardMs > kNewPressMs;
    dev->heardMs = now;
    if (dev->rawHash == raw && !gap && now - dev->rawMs < kReadingMs) continue;
    dev->rawHash = raw;
    dev->rawMs = now;

    char svc[2 * kDataMax + 1], mfg[2 * kDataMax + 1], mac[18];
    toHex(a.svc, a.svcLen, svc);
    toHex(a.mfg, a.mfgLen, mfg);
    snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X",
             static_cast<unsigned>(a.mac >> 40 & 0xFF),
             static_cast<unsigned>(a.mac >> 32 & 0xFF),
             static_cast<unsigned>(a.mac >> 24 & 0xFF),
             static_cast<unsigned>(a.mac >> 16 & 0xFF),
             static_cast<unsigned>(a.mac >> 8 & 0xFF),
             static_cast<unsigned>(a.mac & 0xFF));

    JsonDocument doc;
    JsonObject o = doc.to<JsonObject>();
    o["id"] = mac;
    o["rssi"] = a.rssi;
    if (a.name[0]) o["name"] = a.name;
    if (a.mfgLen) o["manufacturerdata"] = mfg;
    if (a.svcLen) {
      o["servicedatauuid"] = a.uuid;
      o["servicedata"] = svc;
    }
    // Nieznane albo bez odczytów: surowe dane na stronę /nierozpoznane.
    // Telefony zmieniają adres, więc tylko zapchałyby miejsce.
    // Lokalizator Google też je zmienia, ale nazwa zostaje ta sama.
    auto noteRaw = [&](const char *why) {
      if (a.name[0] && rawIsFindHub(a.raw, a.rawLen)) {
        char now[32];
        snprintf(now, sizeof(now), "adres %s", mac);
        rawNoteBle(a.name, "Lokalizator Google (Find Hub)", now, a.raw,
                   a.rawLen, a.rssi);
        return;
      }
      if (a.changingMac || dev->pushMs) return;
      rawNoteBle(mac, a.name, why, a.raw, a.rawLen, a.rssi);
    };
    if (decoder.decodeBLEJson(o) <= 0) {
      noteRaw("");
      continue;
    }
    dev->known = true;

    JsonDocument out;
    JsonObject m = out.to<JsonObject>();
    if (!translate(o, m, a.changingMac)) {
      char why[40];
      snprintf(why, sizeof(why), "%s %s%s", o["brand"] | "", o["model"] | "",
               o["encr"].isNull() || o["cipher"].isNull() ? "" : " (szyfr)");
      noteRaw(why);
      continue;
    }
    if (!dev->pushMs) rawForgetBle(mac);
    char id[13];
    snprintf(id, sizeof(id), "%012llX", static_cast<unsigned long long>(a.mac));
    m["model"] = "BLE";
    m["id"] = id;
    m["rssi"] = a.rssi;
    m["band"] = 2400;

    // Pomiary najwyżej co 10 s, ale zmiana stanu i przycisk od razu.
    // "packet" to numer nadania, więc drugie takie samo kliknięcie też widać.
    bool hasEvent = false;
    uint32_t ev = eventHash(o, &hasEvent);
    // Pilot bez numeru nadania: takie samo kliknięcie poznajemy po ciszy
    bool pressNoId = o["packet"].isNull() &&
                     (o["button"].is<int>() || o["action"].is<const char *>());
    bool changed = hasEvent && (ev != dev->eventHash || (pressNoId && gap));
    if (hasEvent) dev->eventHash = ev;
    if (!changed && dev->pushMs && now - dev->pushMs < kReadingMs) continue;
    dev->pushMs = now | 1;

    if (!changed && !m["ble_press"].isNull()) m["ble_press"] = 0;
    if (!o["button1"].is<int>()) push(m);
    // Czujnik z kilkoma przyciskami: każdy jest osobnym pilotem na liście
    for (int b = 1; b <= 4; b++) {
      char f[8];
      snprintf(f, sizeof(f), "button%d", b);
      if (!o[f].is<int>()) continue;
      JsonDocument one;
      one["model"] = "BLE";
      one["id"] = id;
      one["channel"] = b;
      one["label"] = m["label"];
      one["rssi"] = a.rssi;
      one["band"] = 2400;
      if (!m["battery_pct"].isNull()) one["battery_pct"] = m["battery_pct"];
      one["ble_press"] = changed ? pressCode(o[f].as<int>()) : 0;
      push(one.as<JsonObject>());
    }
  }
}

}  // namespace Gw
