// SPDX-License-Identifier: GPL-3.0-or-later
#include "online_update.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <SuplaDevice.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <freertos/idf_additions.h>
#include <mbedtls/sha256.h>
#include <string.h>
#include <supla/log_wrapper.h>
#include <supla/storage/config.h>
#include <supla/storage/storage.h>
#include <time.h>

#include "ble_receiver.h"
#include "config.h"
#include "event_log.h"
#include "gw_settings.h"
#include "ota.h"
#include "rgb_led.h"
#include "version_cmp.h"

namespace Gw {
namespace {

constexpr const char *kBase =
    "https://raw.githubusercontent.com/ElPlecinio/supla-multi-gateway/main/"
    "wydania/";
constexpr const char *kFeed = "s3.json";
constexpr const char *kTriedKey = "gw_upd_try";
constexpr size_t kMaxFile = 6 * 1024 * 1024;
constexpr uint32_t kMinRam = 18000;  // tyle RAM trzeba na drugie połączenie
constexpr uint32_t kStack = 12 * 1024;

struct Release {
  char version[21];
  char file[64];
  char notes[240];
  size_t size;
  uint8_t sha[32];
};

// Pisze tylko zadanie w tle, zanim zmieni stan; reszta wtedy czyta
Release offer = {};
char lastError[96] = "";
volatile NetUpdate state = NetUpdate::Idle;
volatile int percent = 0;
volatile bool wantCheck = false;
volatile bool wantInstall = false;
bool checked = false;
bool automatic = false;  // bieżące sprawdzenie jest nocne
uint8_t *image = nullptr;
size_t written = 0;

void fail(const char *text) {
  strlcpy(lastError, text, sizeof(lastError));
  SUPLA_LOG_WARNING("Update: %s", text);
  logEvent(LogLevel::Normal, "Aktualizacja: %s", text);
}

// Pobiera plik do buf; zwraca długość, 0 = błąd (opis w lastError)
size_t download(const char *name, uint8_t *buf, size_t max, bool progress) {
  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  client.setHandshakeTimeout(20);
  HTTPClient http;
  http.setConnectTimeout(10000);
  http.setTimeout(10000);
  http.setReuse(false);
  http.setUserAgent("supla-multi-gateway");
  char url[200];
  snprintf(url, sizeof(url), "%s%s", kBase, name);
  if (!http.begin(client, url)) {
    fail("Nie udało się rozpocząć połączenia.");
    return 0;
  }
  int code = http.GET();
  if (code != 200) {
    char t[96];
    if (code == 404) {
      snprintf(t, sizeof(t), "W repozytorium nie ma jeszcze wydania.");
    } else {
      snprintf(t, sizeof(t), "Brak połączenia z repozytorium (%d).", code);
    }
    fail(t);
    http.end();
    return 0;
  }
  int total = http.getSize();
  if (total <= 0 || static_cast<size_t>(total) > max) {
    fail("Plik w repozytorium ma złą długość.");
    http.end();
    return 0;
  }
  auto stream = http.getStreamPtr();
  size_t got = 0;
  uint32_t last = millis();
  while (got < static_cast<size_t>(total) && millis() - last < 15000) {
    int n = stream->available();
    if (n <= 0) {
      if (!http.connected()) break;
      delay(10);
      continue;
    }
    size_t part = total - got;
    if (part > 4096) part = 4096;
    n = stream->read(buf + got, part);
    if (n > 0) {
      got += n;
      last = millis();
      if (progress) percent = static_cast<int>(got * 100ULL / total);
    }
    delay(1);
  }
  http.end();
  if (got != static_cast<size_t>(total)) {
    fail("Pobieranie przerwane.");
    return 0;
  }
  return got;
}

bool readFeed() {
  constexpr size_t kMax = 2048;
  uint8_t *buf = static_cast<uint8_t *>(
      heap_caps_calloc(1, kMax + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!buf) {
    fail("Za mało pamięci.");
    return false;
  }
  bool ok = false;
  size_t n = download(kFeed, buf, kMax, false);
  if (n) {
    JsonDocument doc;
    Release r = {};
    if (!deserializeJson(doc, buf, n)) {
      strlcpy(r.version, doc["wersja"] | "", sizeof(r.version));
      strlcpy(r.file, doc["plik"] | "", sizeof(r.file));
      strlcpy(r.notes, doc["opis"] | "", sizeof(r.notes));
      r.size = doc["rozmiar"] | 0;
      ok = versionNumber(r.version) >= 0 && isFileName(r.file) &&
           r.size > 100000 && r.size <= kMaxFile &&
           parseSha(doc["sha256"] | "", r.sha);
    }
    if (!ok) {
      fail("Opis wydania jest niepoprawny.");
    } else {
      if (!isNewer(r.version, GW_SW_VERSION)) r.version[0] = '\0';
      offer = r;
      checked = true;
      SUPLA_LOG_INFO("Update: newer version: %s",
                     r.version[0] ? r.version : "none");
      if (r.version[0]) {
        logEvent(LogLevel::Normal, "Jest nowa wersja programu: %s", r.version);
      } else {
        logEvent(LogLevel::Detail, "Sprawdzono aktualizacje, brak nowszej");
      }
    }
  }
  heap_caps_free(buf);
  return ok;
}

bool fetchImage() {
  uint8_t *buf = static_cast<uint8_t *>(
      heap_caps_malloc(offer.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!buf) {
    fail("Za mało pamięci na nowy program.");
    return false;
  }
  uint8_t sha[32];
  size_t n = download(offer.file, buf, offer.size, true);
  bool ok = n == offer.size;
  if (n && !ok) fail("Plik ma inną długość niż w opisie.");
  if (ok) {
    ok = mbedtls_sha256(buf, n, sha, 0) == 0 &&
         memcmp(sha, offer.sha, sizeof(sha)) == 0;
    if (!ok) fail("Suma kontrolna pliku się nie zgadza.");
  }
  if (ok && !otaImageIsOurs(buf, n)) {
    ok = false;
    fail("To nie jest program dla tej bramki.");
  }
  if (!ok) {
    heap_caps_free(buf);
    return false;
  }
  image = buf;
  return true;
}

// Stos w PSRAM: to zadanie nie może nic zapisywać w pamięci flash
void task(void *) {
  bool ok = state == NetUpdate::Checking ? readFeed() : fetchImage();
  if (ok) lastError[0] = '\0';
  state = ok && state == NetUpdate::Downloading ? NetUpdate::Ready
                                                : NetUpdate::Idle;
  vTaskDeleteWithCaps(nullptr);
}

bool startTask(NetUpdate what) {
  if (WiFi.status() != WL_CONNECTED) {
    fail("Brak WiFi.");
    return false;
  }
  if (heap_caps_get_free_size(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL) <
      kMinRam) {
    fail("Za mało wolnej pamięci RAM, spróbuj później.");
    return false;
  }
  percent = 0;
  state = what;
  if (xTaskCreateWithCaps(task, "gw_update", kStack, nullptr, 1, nullptr,
                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    state = NetUpdate::Idle;
    fail("Za mało pamięci.");
    return false;
  }
  return true;
}

void endWrite(const char *errorText) {
  heap_caps_free(image);
  image = nullptr;
  if (errorText) {
    if (Update.isRunning()) Update.abort();
    fail(errorText);
    state = NetUpdate::Idle;
    ledOta(false);
    bleReceiver.resume();
  } else {
    state = NetUpdate::Done;
    SUPLA_LOG_INFO("Update: %s written, restart", offer.version);
    logEvent(LogLevel::Normal, "Zainstalowano wersję %s", offer.version);
    SuplaDevice.scheduleSoftRestart(1500);
  }
}

// Po kawałku, żeby Supla i radia pracowały dalej
void writeTick() {
  if (state == NetUpdate::Ready) {
    if (Update.isRunning()) {  // ktoś właśnie wgrywa plik z komputera
      heap_caps_free(image);
      image = nullptr;
      state = NetUpdate::Idle;
      fail("Trwa inne wgrywanie.");
      return;
    }
    bleReceiver.pause();
    ledOta(true);
    written = 0;
    percent = 0;
    state = NetUpdate::Writing;
    if (!Update.begin(offer.size)) endWrite(Update.errorString());
    return;
  }
  size_t part = offer.size - written;
  if (part > 8192) part = 8192;
  if (Update.write(image + written, part) != part) {
    endWrite(Update.errorString());
    return;
  }
  written += part;
  percent = static_cast<int>(written * 100ULL / offer.size);
  if (written == offer.size) {
    endWrite(Update.end(true) ? nullptr : Update.errorString());
  }
}

// Raz na dobę, między 3:00 a 3:59 (minuta zależna od płytki)
bool nightTime() {
  static int lastDay = -1;
  time_t now = time(nullptr);
  struct tm t;
  if (now < 1700000000 || !localtime_r(&now, &t)) return false;
  static const int minute = (ESP.getEfuseMac() >> 40) % 50;
  if (t.tm_hour != 3 || t.tm_min < minute || t.tm_yday == lastDay) return false;
  lastDay = t.tm_yday;
  return true;
}

// Wersja, która już raz nie ruszyła, nie wraca co noc
bool alreadyTried() {
  char v[32] = "";
  auto cfg = Supla::Storage::ConfigInstance();
  return cfg && cfg->getString(kTriedKey, v, sizeof(v)) &&
         strcmp(v, offer.version) == 0;
}

}  // namespace

NetUpdate netUpdateState() { return state; }
int netUpdatePercent() { return percent; }
const char *netUpdateVersion() { return offer.version; }
const char *netUpdateNotes() { return offer.notes; }
const char *netUpdateError() { return lastError; }
bool netUpdateChecked() { return checked; }
void netUpdateCheck() { wantCheck = true; }
void netUpdateInstall() { wantInstall = true; }

void netUpdateLoop() {
  static uint32_t tick = 0;
  if (state == NetUpdate::Ready || state == NetUpdate::Writing) {
    writeTick();
    return;
  }
  if (state != NetUpdate::Idle || millis() - tick < 1000) return;
  tick = millis();
  if (wantInstall) {
    wantInstall = false;
    if (offer.version[0] && startTask(NetUpdate::Downloading)) {
      auto cfg = Supla::Storage::ConfigInstance();
      if (cfg) {
        cfg->setString(kTriedKey, offer.version);
        cfg->commit();
      }
    }
    return;
  }
  if (automatic) {  // nocne sprawdzenie właśnie się skończyło
    automatic = false;
    if (offer.version[0] && !lastError[0] && autoUpdate() && !alreadyTried()) {
      wantInstall = true;
      return;
    }
  }
  bool night = nightTime();
  if (wantCheck || night) {
    wantCheck = false;
    automatic = startTask(NetUpdate::Checking) && night;
  }
}

}  // namespace Gw
