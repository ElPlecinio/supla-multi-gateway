// SPDX-License-Identifier: GPL-3.0-or-later
#include "meter_keys.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <mbedtls/aes.h>
#include <string.h>

#include "block_list.h"
#include "event_log.h"
#include "list_io.h"
#include "list_store.h"
#include "ota.h"
#include "rf_devices.h"

namespace Gw {
namespace {

constexpr int kKeysMax = 8;
constexpr int kMetersMax = 24;  // także liczniki sąsiadów
constexpr int kFrames = 3;
constexpr const char *kFile = "/rf_wmkey.bin";
constexpr const char *kBackup = "wmkeys";

struct KeyRec {  // zapisywany w pliku, nie zmieniać rozmiaru
  uint8_t id[4];
  uint8_t key[16];
};
static_assert(sizeof(KeyRec) == 20);

struct Meter {
  uint8_t id[4];
  bool used;
  bool noted;  // zgłoszony w dzienniku
  int16_t rssi;
  uint32_t seenMs;
  KeyTrack track;
  uint8_t frames[kFrames][kMeterFrame];  // ostatnie, do sprawdzenia klucza
  uint8_t have;
  uint8_t next;
};

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;  // zadanie 868 i strona WWW
KeyRec keys[kKeysMax];
int keyCount = 0;
Meter *meters = nullptr;  // w PSRAM
WebServer *web = nullptr;

int64_t decrypt(const uint8_t *f, const uint8_t *key) {
  uint8_t iv[16], p[16];
  memcpy(iv, f + 2, 8);
  memset(iv + 8, f[11], 8);
  mbedtls_aes_context c;
  mbedtls_aes_init(&c);
  mbedtls_aes_setkey_dec(&c, key, 128);
  mbedtls_aes_crypt_cbc(&c, MBEDTLS_AES_DECRYPT, 16, iv, f + 13, p);
  mbedtls_aes_free(&c);
  if (p[0] != 0x2F) return -1;
  static const int kMul[4] = {1, 10, 100, 1000};
  uint32_t v = p[2] | p[3] << 8 | static_cast<uint32_t>(p[4]) << 16;
  return (static_cast<int64_t>(v) * 16 + (p[1] & 15)) * kMul[(p[1] >> 4) & 3];
}

int keyIndex(const uint8_t *id) {  // pod blokadą
  for (int i = 0; i < keyCount; i++) {
    if (memcmp(keys[i].id, id, 4) == 0) return i;
  }
  return -1;
}

Meter *findMeter(const uint8_t *id) {  // pod blokadą
  for (int i = 0; meters && i < kMetersMax; i++) {
    if (meters[i].used && memcmp(meters[i].id, id, 4) == 0) return &meters[i];
  }
  return nullptr;
}

Meter *slotFor(const uint8_t *id) {  // pod blokadą
  if (!meters) return nullptr;
  if (Meter *m = findMeter(id)) return m;
  Meter *slot = &meters[0];
  for (int i = 0; i < kMetersMax; i++) {
    if (!meters[i].used) {
      slot = &meters[i];
      break;
    }
    if (millis() - meters[i].seenMs > millis() - slot->seenMs) {
      slot = &meters[i];
    }
  }
  *slot = Meter();
  slot->used = true;
  memcpy(slot->id, id, 4);
  return slot;
}

void keyName(const uint8_t *id, char *out, size_t size) {
  snprintf(out, size, "Apator/%02X%02X%02X%02X", id[3], id[2], id[1], id[0]);
}

bool parseName(const char *name, uint8_t *id) {
  char check[20];
  unsigned v = 0;
  if (sscanf(name, "Apator/%8x", &v) != 1) return false;
  for (int i = 0; i < 4; i++) id[i] = v >> (8 * i);
  keyName(id, check, sizeof(check));
  return strcmp(check, name) == 0;
}

bool saveKeys() {
  uint8_t img[sizeof(ListHeader) + sizeof(keys)];
  ListHeader h = {kListMagic, sizeof(KeyRec), static_cast<uint8_t>(keyCount),
                  0};
  size_t len = sizeof(h) + keyCount * sizeof(KeyRec);
  memcpy(img, &h, sizeof(h));
  memcpy(img + sizeof(h), keys, keyCount * sizeof(KeyRec));
  bool ok = writeListFile(kFile, img, len);
  writeListBackup(kBackup, img, len);
  memset(img, 0, sizeof(img));
  return ok;
}

void answer(int code, const char *text) {
  web->sendHeader("Cache-Control", "no-store");
  web->send(code, "text/plain; charset=utf-8", text);
}

// Zapisuje klucz tylko wtedy, gdy odczytuje nim ostatnie ramki licznika
void handleKey() {
  if (!otaFromOurPage()) {
    answer(403, "Niedozwolone żądanie.");
    return;
  }
  uint8_t id[4];
  uint8_t key[16] = {};
  if (!parseName(web->arg("l").c_str(), id)) {
    answer(400, "Nie ma takiego licznika.");
    return;
  }
  bool factory = web->arg("f") == "1";
  if (!factory && !parseMeterKey(web->arg("k").c_str(), key)) {
    answer(400, "Klucz ma mieć 32 znaki: cyfry i litery od A do F.");
    return;
  }
  factory = isFactoryKey(key);

  uint8_t frames[kFrames][kMeterFrame];
  int have = 0;
  portENTER_CRITICAL(&mux);
  if (Meter *m = findMeter(id)) {
    have = m->have;
    memcpy(frames, m->frames, sizeof(frames));
  }
  bool full = keyIndex(id) < 0 && keyCount >= kKeysMax;
  portEXIT_CRITICAL(&mux);
  if (have < 2) {
    answer(409, "Za mało odebranych ramek. Poczekaj minutę i spróbuj ponownie.");
    return;
  }
  for (int i = 0; i < have; i++) {
    if (decrypt(frames[i], key) >= 0) continue;
    answer(400, factory ? "Klucz fabryczny nie pasuje do tego licznika."
                        : "Ten klucz nie pasuje do tego licznika. Nic nie "
                          "zmieniono.");
    return;
  }
  if (!factory && full) {
    answer(409, "Bramka zapamięta najwyżej 8 własnych kluczy.");
    return;
  }
  portENTER_CRITICAL(&mux);
  int k = keyIndex(id);
  if (factory) {
    if (k >= 0) keys[k] = keys[--keyCount];
  } else {
    if (k < 0) k = keyCount++;
    memcpy(keys[k].id, id, 4);
    memcpy(keys[k].key, key, 16);
  }
  if (Meter *m = findMeter(id)) {
    m->track = KeyTrack();
    m->track.proven = true;  // sprawdzony na kilku ramkach
    m->noted = false;
  }
  portEXIT_CRITICAL(&mux);
  memset(key, 0, sizeof(key));
  bool saved = saveKeys();
  logEvent(LogLevel::Normal, "%s: %s", web->arg("l").c_str(),
           factory ? "przywrócono klucz fabryczny" : "zapisano nowy klucz");
  answer(saved ? 200 : 500,
         saved ? "Klucz pasuje i jest zapisany. Odczyt pojawi się za chwilę."
               : "Klucz pasuje, ale nie udało się go zapisać na stałe.");
}

}  // namespace

void meterKeysLoad() {
  meters = static_cast<Meter *>(heap_caps_calloc(
      kMetersMax, sizeof(Meter), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  uint8_t img[sizeof(ListHeader) + sizeof(keys)];
  size_t len = readListFile(kFile, img, sizeof(img));
  if (!listComplete(img, len, sizeof(KeyRec), kKeysMax)) {
    len = readListBackup(kBackup, img, sizeof(img));
    if (!listComplete(img, len, sizeof(KeyRec), kKeysMax)) return;
    writeListFile(kFile, img, len);
  }
  keyCount = listRecords(img, len, sizeof(KeyRec), kKeysMax);
  memcpy(keys, img + sizeof(ListHeader), keyCount * sizeof(KeyRec));
  memset(img, 0, sizeof(img));
}

int64_t meterRead(const uint8_t *frame, int rssi) {
  uint8_t key[16] = {};
  portENTER_CRITICAL(&mux);
  int k = keyIndex(frame + 4);
  if (k >= 0) memcpy(key, keys[k].key, 16);
  portEXIT_CRITICAL(&mux);

  int64_t litres = decrypt(frame, key);
  bool sure = litres >= 0;
  portENTER_CRITICAL(&mux);
  if (Meter *m = slotFor(frame + 4)) {
    m->rssi = rssi;
    m->seenMs = millis();
    memcpy(m->frames[m->next], frame, kMeterFrame);
    m->next = (m->next + 1) % kFrames;
    if (m->have < kFrames) m->have++;
    sure = keyFrame(m->track, litres >= 0);
  }
  portEXIT_CRITICAL(&mux);
  return litres < 0 ? -1 : sure ? litres : -2;
}

int meterIssues(MeterIssue *out, int max) {
  int n = 0;
  uint32_t now = millis();
  for (int i = 0; meters && i < kMetersMax && n < max; i++) {
    portENTER_CRITICAL(&mux);
    Meter &m = meters[i];
    bool bad = m.used && m.track.failed &&
               now - m.seenMs <= RF_NEARBY_MIN * 60000UL;
    uint8_t id[4];
    memcpy(id, m.id, 4);
    MeterIssue r = {};
    r.rssi = m.rssi;
    r.agoS = (now - m.seenMs) / 1000;
    r.custom = keyIndex(id) >= 0;
    portEXIT_CRITICAL(&mux);
    if (!bad) continue;
    keyName(id, r.key, sizeof(r.key));
    if (!blockList.contains(r.key)) out[n++] = r;
  }
  return n;
}

bool meterKeyFails(const char *key) {
  uint8_t id[4];
  if (!parseName(key, id)) return false;
  portENTER_CRITICAL(&mux);
  Meter *m = findMeter(id);
  bool bad = m && m->track.failed;
  portEXIT_CRITICAL(&mux);
  return bad;
}

// Dziennik pisze pętla główna, bo zadanie 868 ma na to za mały stos
void meterKeysTick() {
  for (int i = 0; meters && i < kMetersMax; i++) {
    portENTER_CRITICAL(&mux);
    Meter &m = meters[i];
    bool tell = m.used && m.track.failed && !m.noted;
    if (tell) m.noted = true;
    if (m.track.proven) m.noted = false;
    uint8_t id[4];
    memcpy(id, m.id, 4);
    portEXIT_CRITICAL(&mux);
    if (!tell) continue;
    char name[20];
    keyName(id, name, sizeof(name));
    bool added = rfDevices.findDevice(name) >= 0;
    logEvent(added ? LogLevel::Important : LogLevel::Detail,
             "%s: klucz licznika nie pasuje", name);
  }
}

void meterKeysPageBegin(WebServer *server) {
  web = server;
  web->on("/licznik/klucz", HTTP_POST, handleKey);
}

}  // namespace Gw
