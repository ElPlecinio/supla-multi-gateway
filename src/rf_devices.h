// Urządzenia radiowe dodawane z panelu WWW ("Dodaj" / "Usuń").
// Na starcie bramka nie ma żadnych kanałów. Dodanie urządzenia zapisuje je
// w /rf_devices.bin i tworzy tyle kanałów Supli, ile pomiarów nadaje.
// Numery kanałów są stałe i nie są używane ponownie, więc Supla nie myli
// nowego urządzenia z usuniętym.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <supla/device/subdevice_pairing_handler.h>
#include <supla/element.h>
#include <supla/local_action.h>

#include "config.h"
#include "rf_receiver.h"
#include "sync_rules.h"

namespace Supla {
class WebSender;
class HtmlElement;
}

namespace Gw {

// Typ kanału Supli. Wartości są zapisane w pliku - nie zmieniać kolejności.
enum class ChKind : uint8_t {
  None = 0,
  TempHumi = 1,   // termometr z wilgotnością
  Temp = 2,       // termometr
  Humi = 3,       // wilgotność
  Pressure = 4,   // ciśnienie
  Wind = 5,       // wiatr
  Rain = 6,       // opad
  Water = 7,      // licznik wody
  Heat = 8,       // licznik ciepła
  Contact = 9,    // czujnik otwarcia / ruchu / alarmu
  Button = 10,    // przycisk pilota -> Action Trigger
  Lux = 11,       // światło (pomiar ogólny)
  Uv = 12,        // UV (pomiar ogólny)
  Moisture = 13,  // wilgotność gleby (pomiar ogólny)
  Motion = 14,    // ruch
  Presence = 15,  // obecność lokalizatora
  Tx = 16,         // nadajnik 433 MHz (kod pilota)
  Gp = 32,        // 32 + numer wiersza GP_FIELDS
};

const char *chKindName(ChKind k);
// Siła sygnału w procentach: -100 dBm = 0 %, -40 dBm i więcej = 100 %
uint8_t rssiToPercent(int rssi);
const char *rangeName(uint8_t percent);
// Numer wiersza GP_FIELDS albo -1
inline int gpIndex(ChKind k) {
  int i = static_cast<int>(k) - static_cast<int>(ChKind::Gp);
  return i >= 0 && i < GP_COUNT ? i : -1;
}

struct ChannelRec {
  uint8_t kind = 0;    // ChKind
  uint8_t number = 0;  // numer kanału w Supli
};

// Rekord zapisany w pliku
struct DeviceRec {
  char key[RF_KEY_MAX + 1] = {};
  char name[RF_NAME_MAX + 1] = {};
  uint16_t band = 433;
  uint8_t nch = 0;
  ChannelRec ch[RF_DEV_MAX_CH];
};

// Źródło zdarzeń dla Action Triggera (zamiast fizycznego przycisku)
class RfButtonSource : public Supla::LocalAction {
 public:
  void fire(int event);
};

// To, co panel pokazuje w kafelku dodanego urządzenia
struct DeviceView {
  const char *summary;  // ostatni odczyt bez baterii
  bool heard;           // był odczyt od uruchomienia
  bool fresh;           // odczyt jest aktualny
  bool silent;          // milczy dłużej niż silentHours()
  bool batteryLow;
  int8_t batteryOk;     // -1 = brak informacji
  int8_t batteryPct;    // -1 = tylko dobra/słaba
  int16_t rssi;
  uint32_t frames;
  uint32_t agoS;
};

struct DiscoveredDevice {
  char key[RF_KEY_MAX + 1];
  char label[40];
  char summary[128];
  uint32_t firstSeenMs = 0;
  uint32_t lastSeenMs = 0;
  uint32_t count = 0;
  uint32_t noted = 0;  // ile z tego policzyła już lista "Kiedyś widziane"
  uint16_t caps = 0;  // suma bitów RfCap ze wszystkich ramek
  uint64_t gpMask = 0;  // jw. dla GP_FIELDS
  uint16_t band = 433;
  int16_t rssi = 0;
};

class RfDevices {
 public:
  // Wczytuje listę i tworzy kanały - w setup() przed SuplaDevice.begin()
  void createChannels();
  // Sekcja "Urządzenia radiowe" w panelu WWW
  void createWebElements();
  Supla::HtmlElement *webElement() const;
  // Sama sekcja urządzeń radiowych (lekka odpowiedź dla auto-odświeżania)
  void sendWebBox(Supla::WebSender *sender);
  // Kafelki bez przycisków i kluczy, do podglądu bez hasła
  void sendPreview(Supla::WebSender *sender);
  void handle(const RfEvent &ev);
  void loop();

  // Wołane z panelu WWW (inne zadanie) - wykonanie w loop()
  void requestAdd(const char *key, const char *name);
  // Nadajnik z kodem usłyszanego pilota ("Pilot/...")
  void requestAddTx(const char *pilotKey);
  void requestSend(const char *txKey);
  // Licznik wirtualny: "Licz/0-5|1500" = kanał 0 minus kanał 5, od 1500 l
  void requestAddVirtual(const char *spec, const char *name);
  // Prawdziwy licznik wody: numer jego kanału, inaczej -1
  int waterChannel(int i) const;
  int findChannel(int number) const;  // które urządzenie ma ten kanał
  // Dlaczego wynik licznika wirtualnego stoi; pusty tekst = liczy
  void virtualNote(int i, char *buf, size_t size) const;
  // "Dodaj" w Supla Cloud
  bool startPairing(Supla::Protocol::SuplaSrpc *srpc,
                    TCalCfg_SubdevicePairingResult *result);
  void requestRemove(const char *key);
  void requestBlock(const char *key, bool on);
  void requestRename(const char *key, const char *name);
  // Nowe urządzenie przejmuje nazwę i kanały starego
  void requestReplace(const char *oldKey, const char *newKey);
  // Zawartość pliku kopii (backup_file.h). Zwraca długość, 0 = błąd.
  static size_t copyMaxSize();
  size_t makeCopy(uint8_t *buf, size_t max) const;
  // Przejmuje bufor, jeśli plik jest poprawny; zapis i restart w loop()
  bool requestRestore(uint8_t *buf, size_t len);

  // Do panelu WWW
  int deviceCount() const { return count; }
  const DeviceRec &device(int i) const { return recs[i]; }
  const DiscoveredDevice *discovered(int i) const;
  int discoveredCount() const { return RF_DISCOVERED_MAX; }
  int findDevice(const char *key) const;
  int freeChannels() const;
  DeviceView view(int i) const;
  bool canReplace(int i, const DiscoveredDevice &d) const;
  int troubleCount() const { return troubles; }
  // Ile kanałów jeszcze się zmieści, liczone z wolnej pamięci i numerów
  int roomChannels() const;
  // Przy tym starcie listę trzeba było odtworzyć z kopii zapasowej
  bool listRestored() const { return restored; }
  bool pairingActive() const { return pairing; }
  bool restartPending() const { return restartAtMs != 0; }
  uint32_t lastSeenAgoS(int i) const;
  const char *lastSummary(const char *key) const;
  const DiscoveredDevice *findDiscovered(const char *key) const;
  // Ostatnia akcja pilota wysłana do Supli (0 = brak), np. ON_CLICK_2
  int lastAction(int i, uint32_t *agoS) const;

 private:
  struct Live {
    Supla::Element *el[RF_DEV_MAX_CH] = {};
    RfButtonSource *button = nullptr;
    uint32_t lastUpdateMs = 0;
    bool presenceKnown = false;  // stan obecności już ustalony
    bool present = false;
    uint32_t pressDurMs = 0;   // łączna długość bieżącego naciśnięcia
    uint32_t lastFrameMs = 0;  // koniec ostatniego nadania
    uint8_t clicks = 0;        // naciśnięcia w serii
    bool holdSent = false;
    bool hasData = false;
    int lastEvent = 0;         // ostatnio wysłane zdarzenie (do strony WWW)
    uint32_t lastEventMs = 0;
    bool heard = false;
    int8_t batteryOk = -1;
    int8_t batteryPct = -1;
    int16_t rssi = 0;
    uint32_t frames = 0;
    uint32_t loggedMs = 0;     // ostatni odczyt w dzienniku
    char summary[128] = {};
  };

  void load();
  bool save();
  void createElements(int i);
  void apply(int i, const RfEvent &ev);
  void buttonTick(int i, uint32_t now);
  void presenceTick(int i, uint32_t now);
  void setUnavailable(int i);
  void remember(const RfEvent &ev);
  void processRequests();
  void autoAddTick(uint32_t now);
  void pairTick(uint32_t now);
  void endPairing(uint8_t result, const char *name);
  void scheduleRestart(uint32_t now);
  bool doAdd(const char *key, const char *name);
  bool doAddTx(const char *pilotKey);
  bool doAddVirtual(const char *spec, const char *name);
  void virtualStart();
  void virtualTick(uint32_t now);
  void virtualFeed(int number, int64_t litres);
  void virtualShow(int i, int64_t litres);
  bool doRemove(const char *key);
  bool removeDeleted(const ChanSet &deleted);
  void syncWithCloud(uint32_t now);
  void doRename(const char *key, const char *name);
  void doReplace(const char *oldKey, const char *newKey);
  bool doRestore();
  bool silent(int i, uint32_t now) const;
  void healthTick(uint32_t now);
  void seenTick(uint32_t now);
  int planChannels(uint16_t caps, uint64_t gpMask, ChKind *out) const;
  int allocNumber();

  bool allocLists();
  // RF_DEV_MAX pozycji w PSRAM
  DeviceRec *recs = nullptr;
  Live *live = nullptr;
  uint32_t ramPerChannel = RF_RAM_PER_CH;
  int count = 0;
  uint8_t nextNumber = 0;
  bool restored = false;
  DiscoveredDevice found[RF_DISCOVERED_MAX];

  // Prośby z panelu WWW
  volatile bool addPending = false;
  volatile bool removePending = false;
  char addKey[RF_KEY_MAX + 1] = {};
  char addName[RF_NAME_MAX + 1] = {};
  char removeKey[RF_KEY_MAX + 1] = {};
  volatile bool blockPending = false;
  bool blockOn = false;
  char blockKey[RF_KEY_MAX + 1] = {};
  volatile bool renamePending = false;
  char renameKey[RF_KEY_MAX + 1] = {};
  char renameName[RF_NAME_MAX + 1] = {};
  volatile bool replacePending = false;
  char replaceOld[RF_KEY_MAX + 1] = {};
  char replaceNew[RF_KEY_MAX + 1] = {};
  volatile bool restorePending = false;
  uint8_t *restoreBuf = nullptr;
  size_t restoreLen = 0;
  bool frozen = false;  // wczytana kopia czeka na restart, nie nadpisywać
  Supla::Element *alarm = nullptr;
  uint32_t healthCheckMs = 0;
  uint32_t seenCheckMs = 0;
  int troubles = 0;
  uint32_t restartAtMs = 0;
  volatile bool addTxPending = false;
  char addTxKey[RF_KEY_MAX + 1] = {};
  volatile bool addVirtPending = false;
  char addVirtSpec[64] = {};
  char addVirtName[RF_NAME_MAX + 1] = {};
  bool virtStarted = false;
  bool virtShown = false;
  volatile bool sendPending = false;
  char sendKey[RF_KEY_MAX + 1] = {};
  Supla::Protocol::SuplaSrpc *pairSrpc = nullptr;
  bool pairing = false;
  uint32_t pairStartMs = 0;
  uint32_t autoSinceMs = 0;  // od kiedy czeka pierwsze do auto dodania
  uint32_t autoCheckMs = 0;
};

extern RfDevices rfDevices;

}  // namespace Gw
