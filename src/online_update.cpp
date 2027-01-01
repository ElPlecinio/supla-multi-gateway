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
    "https://raw.githubusercontent.com/ElPlecinio/supla-multi-gateway/";
constexpr const char *kFeed = "s3.json";      // gałąź main: najnowsza wersja
constexpr const char *kDevFeed = "dev.json";  // gałąź dev: lista wersji
constexpr int kDevMax = 10;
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
  bool dev;
};

struct Releases {
  Release stable;
  Release dev[kDevMax];
  int devCount;
};

// Zadanie w tle pisze tylko do fresh; loop() zamienia je potem z shown.
// Obie listy są w PSRAM.
Releases *shown = nullptr;
Releases *fresh = nullptr;
volatile bool freshDone = false;  // zadanie skończyło sprawdzanie
volatile bool freshOk = false;
volatile bool readDev = false;  // ustawienie z chwili startu zadania
Release offer = {};  // wybrana do instalacji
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
size_t download(const char *name, bool dev, uint8_t *buf, size_t max,
                bool progress) {
  NetworkClientSecure client;
  client.useBuiltinCACertBundle();
  client.setHandshakeTimeout(20);
  HTTPClient http;
  http.setConnectTimeout(10000);
  http.setTimeout(10000);
  http.setReuse(false);
  http.setUserAgent("supla-multi-gateway");
  char url[200];
  snprintf(url, sizeof(url), "%s%s/wydania/%s", kBase, dev ? "dev" : "main",
           name);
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

bool parseRelease(JsonVariantConst doc, bool dev, Release *out) {
  Release r = {};
  strlcpy(r.version, doc["wersja"] | "", sizeof(r.version));
  strlcpy(r.file, doc["plik"] | "", sizeof(r.file));
  strlcpy(r.notes, doc["opis"] | "", sizeof(r.notes));
  r.size = doc["rozmiar"] | 0;
  r.dev = dev;
  if (versionNumber(r.version) < 0 || isDevVersion(r.version) != dev ||
      !isFileName(r.file) || r.size <= 100000 || r.size > kMaxFile ||
      !parseSha(doc["sha256"] | "", r.sha)) {
    return false;
  }
  *out = r;
  return true;
}

// Opis najnowszej wersji głównej albo lista wersji dev, do fresh
bool readFeed(bool dev) {
  constexpr size_t kMax = 12 * 1024;
  uint8_t *buf = static_cast<uint8_t *>(
      heap_caps_malloc(kMax, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!buf) {
    fail("Za mało pamięci.");
    return false;
  }
  bool ok = false;
  size_t n = download(dev ? kDevFeed : kFeed, dev, buf, kMax, false);
  if (n) {
    JsonDocument doc;
    bool json = !deserializeJson(doc, buf, n);
    if (json && !dev) {
      ok = parseRelease(doc.as<JsonVariantConst>(), false, &fresh->stable);
    } else if (json) {
      for (JsonVariantConst v : doc["wersje"].as<JsonArrayConst>()) {
        if (fresh->devCount >= kDevMax) break;
        if (parseRelease(v, true, &fresh->dev[fresh->devCount])) {
          fresh->devCount++;
        }
      }
      ok = fresh->devCount > 0;
    }
    if (!ok) fail("Opis wydania jest niepoprawny.");
  }
  heap_caps_free(buf);
  return ok;
}

// Brak listy dev nie przeszkadza w aktualizacji do wersji głównej
bool readFeeds() {
  if (!readFeed(false)) return false;
  if (readDev) readFeed(true);
  return true;
}

bool fetchImage() {
  uint8_t *buf = static_cast<uint8_t *>(
      heap_caps_malloc(offer.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!buf) {
    fail("Za mało pamięci na nowy program.");
    return false;
  }
  uint8_t sha[32];
  size_t n = download(offer.file, offer.dev, buf, offer.size, true);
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
  lastError[0] = '\0';
  bool ok = state == NetUpdate::Checking ? readFeeds() : fetchImage();
  if (state == NetUpdate::Checking) {
    freshOk = ok;
    freshDone = true;  // stan zmieni finishCheck() w loop()
  } else {
    state = ok ? NetUpdate::Ready : NetUpdate::Idle;
  }
  vTaskDeleteWithCaps(nullptr);
}

Releases *allocReleases() {
  return static_cast<Releases *>(heap_caps_calloc(
      1, sizeof(Releases), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

// Najnowsza wersja nowsza od działającej; testowe tylko po włączeniu
const Release *newest() {
  if (!shown) return nullptr;
  const Release *best = nullptr;
  if (isNewer(shown->stable.version, GW_SW_VERSION)) best = &shown->stable;
  if (!devVersions()) return best;
  for (int i = 0; i < shown->devCount; i++) {
    const Release &r = shown->dev[i];
    if (isNewer(r.version, best ? best->version : GW_SW_VERSION)) best = &r;
  }
  return best;
}

// W loop(), żeby lista nie zmieniła się w trakcie wysyłania strony
void finishCheck() {
  freshDone = false;
  if (freshOk) {
    Releases *old = shown;
    shown = fresh;
    fresh = old;
    checked = true;
    const Release *r = newest();
    SUPLA_LOG_INFO("Update: newer version: %s", r ? r->version : "none");
    if (r) {
      logEvent(LogLevel::Normal, "Jest nowa wersja programu: %s", r->version);
    } else {
      logEvent(LogLevel::Detail, "Sprawdzono aktualizacje, brak nowszej");
    }
  }
  state = NetUpdate::Idle;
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
  if (what == NetUpdate::Checking) {
    if (!shown) shown = allocReleases();
    if (!fresh) fresh = allocReleases();
    if (!shown || !fresh) {
      fail("Za mało pamięci.");
      return false;
    }
    memset(fresh, 0, sizeof(*fresh));
    freshDone = false;
    readDev = devVersions();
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
         strcmp(v, shown->stable.version) == 0;
}

}  // namespace

NetUpdate netUpdateState() { return state; }
int netUpdatePercent() { return percent; }
const char *netUpdateVersion() {
  const Release *r = newest();
  return r ? r->version : "";
}
const char *netUpdateTarget() { return offer.version; }
const char *netUpdateError() { return lastError; }
bool netUpdateChecked() { return checked; }
void netUpdateCheck() { wantCheck = true; }

bool netUpdateRelease(int index, NetRelease *out) {
  if (!shown || !checked || index < 0) return false;
  if (index > 0 && (!devVersions() || index > shown->devCount)) return false;
  const Release &r = index ? shown->dev[index - 1] : shown->stable;
  *out = {r.version, r.notes, r.dev, isNewer(r.version, GW_SW_VERSION),
          isSame(r.version, GW_SW_VERSION)};
  return true;
}

bool netUpdateInstall(const char *version) {
  NetRelease r;
  if (state != NetUpdate::Idle) return false;
  for (int i = 0; netUpdateRelease(i, &r); i++) {
    if (r.running || strcmp(r.version, version) != 0) continue;
    offer = i ? shown->dev[i - 1] : shown->stable;
    wantInstall = true;
    return true;
  }
  return false;
}

void netUpdateLoop() {
  static uint32_t tick = 0;
  if (state == NetUpdate::Ready || state == NetUpdate::Writing) {
    writeTick();
    return;
  }
  if (state == NetUpdate::Checking && freshDone) finishCheck();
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
    // Sama instaluje się tylko wersja główna, testową wybiera człowiek
    if (freshOk && autoUpdate() &&
        isNewer(shown->stable.version, GW_SW_VERSION) && !alreadyTried()) {
      netUpdateInstall(shown->stable.version);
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
