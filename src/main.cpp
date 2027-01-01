// ESP32 Supla Multi-Gateway - część radiowa (ESP32 DevKit V1 albo ESP32-C3 Super Mini)
//  - CC1101 433 MHz + rtl_433_ESP: stacje pogody, czujniki, piloty
//  - CC1101 868 MHz wM-Bus T1: licznik wody Apator
//  - FRAM MB85RC256V: pamięć stanu
// SPDX-License-Identifier: GPL-3.0-or-later

#include <Arduino.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <SuplaDevice.h>
#include <supla/actions.h>
#include <supla/control/button.h>
#include <supla/device/status_led.h>
#include <supla/network/esp_web_server.h>
#include <supla/network/esp_wifi.h>
#include <supla/network/html/device_info.h>
#include <supla/network/html/protocol_parameters.h>
#include <supla/network/html/wifi_parameters.h>
#include <supla/network/html_element.h>
#include <supla/network/web_sender.h>
#include <supla/storage/littlefs_config.h>

#include "ble_receiver.h"
#include "config.h"
#include "fram_i2c_storage.h"
#include "cloud_sync.h"
#include "event_log.h"
#include "link_log.h"
#include "gw_settings.h"
#include "panel_page.h"
#include "tx433.h"
#include "online_update.h"
#include "ota.h"
#include "preview.h"
#include "meter_keys.h"
#include "range_page.h"
#include "raw_log.h"
#include "scanner.h"
#include "radio_group.h"
#include "rf_devices.h"
#include "rf_receiver.h"
#include "rgb_led.h"
#include "wmbus_receiver.h"

Gw::FramI2cStorage fram(FRAM_SDA, FRAM_SCL, FRAM_I2C_ADDR, FRAM_SIZE_BYTES);
Supla::LittleFsConfig configSupla(2048);
Supla::ESPWifi wifi;
static Gw::PanelPage panelPage;
Supla::EspWebServer suplaServer(&panelPage);
Supla::Device::StatusLed statusLed(STATUS_LED_GPIO, STATUS_LED_INVERTED);

// Przy małej ilości wolnej pamięci (łączenie TLS) odpowiada 503 zamiast strony.
// Jest pierwszy na liście obsługi, więc wyprzedza strony biblioteki Supla.
class LowMemGuard : public RequestHandler {
 public:
  bool canHandle(WebServer &server, HTTPMethod method,
                 const String &uri) override {
    (void)server;
    (void)method;
    Gw::webRequest(uri.c_str());  // każde żądanie przechodzi najpierw tędy
    if (uri != "/" && uri != "/rf" && uri != "/beta") return false;
    return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL) <
               GW_WEB_MIN_BLOCK ||
           heap_caps_get_free_size(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL) < GW_WEB_MIN_FREE;
  }
  bool handle(WebServer &server, HTTPMethod method,
              const String &uri) override {
    (void)method;
    SUPLA_LOG_WARNING("WWW: low memory (free %u, block %u), 503 for %s",
                      heap_caps_get_free_size(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL),
                      heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL),
                      uri.c_str());
    server.sendHeader("Retry-After", "5");
    server.send(503, "text/html; charset=utf-8",
                "<meta http-equiv=\"refresh\" content=\"5\"><p>Bramka łączy "
                "się z serwerem Supla. Strona odświeży się sama za kilka "
                "sekund.</p>");
    return true;
  }
};

// Stan modułów radiowych w sekcji informacji o urządzeniu
class RfStatusHtml : public Supla::HtmlElement {
 public:
  RfStatusHtml() : Supla::HtmlElement(Supla::HTML_SECTION_DEVICE_INFO) {}
  void send(Supla::WebSender *sender) override {
    char buf[160];
    sender->send(
        "<style>.gwt{max-width:940px;margin:16px auto;padding:10px 14px;"
        "box-sizing:border-box;background:#fff;color:#222;border-radius:8px;"
        "text-align:left;font-size:14px}"
        ".gwt table{width:100%;border-collapse:collapse;margin:0}"
        ".gwt td,.gwt th{padding:6px 4px;border:0;border-top:1px solid #e6e8eb;"
        "text-align:left;vertical-align:top;font-weight:normal}"
        ".gwt th{width:34%;color:#666}"
        ".gwt .h th{border-top:0;padding-top:12px;font-weight:bold;color:#222}"
        ".gwt small{display:block;color:#666;font-size:12px}"
        ".gwt .ok{color:#00852b}.gwt .bad{color:#c62828}"
        ".gwt a{display:block;margin:12px 0 4px;padding:10px;"
        "border-radius:6px;background:#00a63f;color:#fff;text-align:center;"
        "text-decoration:none;font-weight:bold}</style>"
        "<div class=\"gwt\"><table>");

    if (Gw::netUpdateVersion()[0]) {
      sender->send("<tr><th>Nowa wersja</th><td><b class=\"ok\">");
      sender->sendSafe(Gw::netUpdateVersion());
      sender->send("</b><small>zainstalujesz ją na stronie aktualizacji, "
                   "przycisk na dole</small></td></tr>");
    }
    head(sender, "Radia");
    snprintf(buf, sizeof(buf), "<small>ramek: %lu, utraconych: %lu</small>",
             static_cast<unsigned long>(Gw::rfReceiver.receivedCount()),
             static_cast<unsigned long>(Gw::rfReceiver.droppedCount()));
    radio(sender, "433 MHz", Gw::rfReceiver.isRunning(), buf);
    snprintf(buf, sizeof(buf),
             "<small>ramek: %lu, zły klucz: %lu, inne liczniki: %lu, "
             "dostrojenie: %d kHz</small>",
             static_cast<unsigned long>(Gw::wmbusReceiver.frameCount()),
             static_cast<unsigned long>(Gw::wmbusReceiver.badKeyCount()),
             static_cast<unsigned long>(Gw::wmbusReceiver.otherCount()),
             Gw::wmbusReceiver.offsetKhz());
    radio(sender, "868 MHz", Gw::wmbusReceiver.isRunning(), buf);
    snprintf(buf, sizeof(buf), "<small>odczytów: %lu, pominiętych: %lu</small>",
             static_cast<unsigned long>(Gw::bleReceiver.readingCount()),
             static_cast<unsigned long>(Gw::bleReceiver.droppedCount()));
    radio(sender, "Bluetooth", Gw::bleReceiver.isRunning(), buf);
    snprintf(buf, sizeof(buf),
             "%d<small>surowe dane do porównania, przycisk na dole</small>",
             Gw::rawDeviceCount());
    row(sender, "Nierozpoznane", buf);
    int wifiRssi = WiFi.RSSI();
    uint8_t pct = Gw::rssiToPercent(wifiRssi);
    snprintf(buf, sizeof(buf),
             "%u %% - %s<small>%d dBm, kanał %d, AP %s</small>", pct,
             Gw::rangeName(pct), wifiRssi, static_cast<int>(WiFi.channel()),
             WiFi.BSSIDstr().c_str());
    row(sender, "Zasięg WiFi", buf);

    head(sender, "Bramka");
    snprintf(buf, sizeof(buf),
             "%d<small>zajęte kanały: %d z %d, zmieści się jeszcze: %d</small>",
             Gw::rfDevices.deviceCount(),
             RF_CH_MAX - Gw::rfDevices.freeChannels(), RF_CH_MAX,
             Gw::rfDevices.roomChannels());
    row(sender, "Dodane urządzenia", buf);
    uint32_t up = millis() / 1000;
    snprintf(buf, sizeof(buf), "%lu dni %lu godz. %lu min",
             static_cast<unsigned long>(up / 86400),
             static_cast<unsigned long>((up / 3600) % 24),
             static_cast<unsigned long>((up / 60) % 60));
    row(sender, "Czas pracy", buf);
    row(sender, "Ostatni restart", resetReason());
    const uint32_t ram = MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL;
    unsigned long ramFree = heap_caps_get_free_size(ram);
    unsigned long ramTotal = heap_caps_get_total_size(ram);
    snprintf(buf, sizeof(buf),
             "wolne %lu %% (%lu z %lu KB)<small>najmniej: %lu %% (%lu KB), "
             "największy blok: %lu KB</small>",
             percent(ramFree, ramTotal), ramFree / 1024, ramTotal / 1024,
             percent(heap_caps_get_minimum_free_size(ram), ramTotal),
             static_cast<unsigned long>(
                 heap_caps_get_minimum_free_size(ram) / 1024),
             static_cast<unsigned long>(
                 heap_caps_get_largest_free_block(ram) / 1024));
    row(sender, "RAM", buf);
    snprintf(buf, sizeof(buf), "wolne %lu %% (%lu z %lu KB)",
             percent(ESP.getFreePsram(), ESP.getPsramSize()),
             static_cast<unsigned long>(ESP.getFreePsram() / 1024),
             static_cast<unsigned long>(ESP.getPsramSize() / 1024));
    row(sender, "PSRAM", buf);
    snprintf(buf, sizeof(buf), "zajęte %lu %% (%lu z %lu KB)",
             percent(ESP.getSketchSize(),
                     esp_ota_get_running_partition()->size),
             static_cast<unsigned long>(ESP.getSketchSize() / 1024),
             static_cast<unsigned long>(
                 esp_ota_get_running_partition()->size / 1024));
    row(sender, "Program", buf);
    snprintf(buf, sizeof(buf), GW_BOARD_NAME "<small>%lu MHz, FRAM: %s</small>",
             static_cast<unsigned long>(ESP.getCpuFreqMHz()),
             fram.isPresent() ? "OK" : "brak");
    row(sender, "Płytka", buf);
    sender->send(
        "</table><a href=\"/update\">Aktualizacja i kopia ustawień</a>"
        "<a href=\"/dziennik\">Dziennik zdarzeń</a> "
        "<a href=\"/nierozpoznane\">Nierozpoznane urządzenia</a> "
        "<a href=\"/zasieg\">Pomocnik ustawiania anteny</a></div>");
  }

 private:
  static unsigned long percent(uint32_t part, uint32_t total) {
    return total ? static_cast<unsigned long>((part * 100ULL + total / 2) /
                                              total)
                 : 0;
  }
  static void head(Supla::WebSender *sender, const char *title) {
    sender->send("<tr class=\"h\"><th colspan=\"2\">");
    sender->send(title);
    sender->send("</th></tr>");
  }
  static void row(Supla::WebSender *sender, const char *name,
                  const char *value) {
    sender->send("<tr><th>");
    sender->send(name);
    sender->send("</th><td>");
    sender->send(value);
    sender->send("</td></tr>");
  }
  static void radio(Supla::WebSender *sender, const char *name, bool ok,
                    const char *details) {
    sender->send("<tr><th>");
    sender->send(name);
    sender->send(ok ? "</th><td><b class=\"ok\">działa</b>"
                    : "</th><td><b class=\"bad\">nie odpowiada</b>");
    sender->send(details);
    sender->send("</td></tr>");
  }


 public:
  static const char *resetReason() {
    switch (esp_reset_reason()) {
      case ESP_RST_POWERON: return "włączenie zasilania";
      case ESP_RST_EXT: return "przycisk EN/RST";
      case ESP_RST_SW: return "programowy (np. po zapisie)";
      case ESP_RST_PANIC: return "BŁĄD programu (panic)";
      case ESP_RST_INT_WDT:
      case ESP_RST_TASK_WDT:
      case ESP_RST_WDT: return "watchdog (zawieszenie)";
      case ESP_RST_DEEPSLEEP: return "wybudzenie";
      case ESP_RST_BROWNOUT: return "spadek napięcia zasilania";
      default: return "inny";
    }
  }
};

#ifdef GW_DIAG
// Diagnostyka pamięci (-DGW_DIAG): nieudane przydziały i wolna sterta w logu
#include <esp_heap_caps.h>
#include <esp_rom_sys.h>
static void onAllocFailed(size_t size, uint32_t caps, const char *fn) {
  esp_rom_printf("DIAG: brak pamieci: %u B caps=%x %s, wolne %u, blok %u\n",
                 (unsigned)size, (unsigned)caps, fn ? fn : "?",
                 (unsigned)heap_caps_get_free_size(caps),
                 (unsigned)heap_caps_get_largest_free_block(caps));
}
static void logHeap(const char *where) {
  Serial.printf("DIAG %s: wolne %u, min %u, blok %u\n", where,
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                (unsigned)ESP.getMaxAllocHeap());
}
#endif

void tlsUsePsram();

class PairingHandler : public Supla::Device::SubdevicePairingHandler {
 public:
  bool startPairing(Supla::Protocol::SuplaSrpc *srpc,
                    TCalCfg_SubdevicePairingResult *result) override {
    return Gw::rfDevices.startPairing(srpc, result);
  }
};

void setup() {
  tlsUsePsram();
  Serial.begin(115200);
  Gw::logBegin();
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:
    case ESP_RST_EXT:
    case ESP_RST_SW:
      Gw::logEvent(Gw::LogLevel::Normal, "Start bramki " GW_SW_VERSION ": %s",
                   RfStatusHtml::resetReason());
      break;
    default:
      Gw::logEvent(Gw::LogLevel::Important,
                   "Start bramki " GW_SW_VERSION " po problemie: %s",
                   RfStatusHtml::resetReason());
  }
  Gw::logCrashDump();
  Gw::wmbusReceiver.prepareBus();
#ifdef GW_DIAG
  heap_caps_register_failed_alloc_callback(onAllocFailed);
  logHeap("start");
#endif

  SuplaDevice.setName(GW_NAME);
  SuplaDevice.setSwVersion(GW_SW_VERSION);
  SuplaDevice.setCustomHostnamePrefix(GW_HOSTNAME_PREFIX);

  // Panel WWW
  new Supla::Html::DeviceInfo(&SuplaDevice);
  new RfStatusHtml();
  new Supla::Html::WifiParameters;
  new Supla::Html::ProtocolParameters;
  Gw::settingsCreateHtml();
  Gw::ledCreateHtml();

  // Kanały Supli: urządzenia radiowe dodane na stronie ("Dodaj")
  Gw::syncLoad();
  Gw::radioGroupsCreate();
  Gw::rfDevices.createChannels();
  Gw::meterKeysLoad();
  Gw::rfDevices.createWebElements();
  suplaServer.getServerPtr()->addHandler(new LowMemGuard());
  Gw::otaBegin(suplaServer.getServerPtr());
  Gw::logPageBegin(suplaServer.getServerPtr());
  Gw::previewBegin(suplaServer.getServerPtr());
  Gw::rangePageBegin(suplaServer.getServerPtr());
  Gw::rawPageBegin(suplaServer.getServerPtr());
  Gw::scanPageBegin(suplaServer.getServerPtr());
  Gw::meterKeysPageBegin(suplaServer.getServerPtr());
  // GET /rf: sama sekcja urządzeń radiowych dla auto-odświeżania strony
  suplaServer.getServerPtr()->on("/rf", HTTP_GET, []() {
    Supla::EspSender sender(suplaServer.getServerPtr());
    Gw::rfDevices.sendWebBox(&sender);
  });

  // BOOT: przytrzymanie = tryb konfiguracji
  auto cfgButton = new Supla::Control::Button(CONFIG_BUTTON_GPIO, true, true);
  cfgButton->configureAsConfigButton(&SuplaDevice);

  // WiFi: przeszukaj wszystkie kanały i wybierz najsilniejszy punkt
  // dostępowy o tej nazwie (domyślnie ESP32 bierze pierwszy znaleziony,
  // np. router na kanale 1 zamiast bliższego AP z CAPsMAN)
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);

  // Kanały urządzeń radiowych można kasować w Supla Cloud
  SuplaDevice.addFlags(SUPLA_DEVICE_FLAG_ALWAYS_ALLOW_CHANNEL_DELETION);
  // Kanał usunięty w Supla Cloud ma zniknąć także z bramki
  Gw::syncBegin();
  // Przycisk dodawania podurządzeń w Supla Cloud
  SuplaDevice.addFlags(SUPLA_DEVICE_FLAG_CALCFG_SUBDEVICE_PAIRING);
  static PairingHandler pairingHandler;
  SuplaDevice.setSubdevicePairingHandler(&pairingHandler);

  SuplaDevice.setInitialMode(Supla::InitialMode::StartInCfgMode);
  // 25 = pierwsza wersja protokołu, która przesyła podurządzenia (grupy)
  Gw::linkLogBegin();
  SuplaDevice.begin(GW_PROTO);

#ifdef GW_DIAG
  logHeap("przed radiem");
#endif
  Gw::rawLogBegin();
  Gw::rfReceiver.begin();
  Gw::wmbusReceiver.begin();
  Gw::bleReceiver.begin();
  if (!Gw::rfReceiver.isRunning()) {
    char why[90];
    Gw::rfReceiver.describeFailure(why, sizeof(why));
    Gw::logEvent(Gw::LogLevel::Important, "Radio 433 MHz nie działa: %s", why);
  }
#ifdef GW_DIAG
  logHeap("po radiu");
#endif
}

void loop() {
  Gw::loopTurn();
  Gw::loopMark("Supla, WiFi i strony WWW");
  SuplaDevice.iterate();
  Gw::loopMark("odbiór radiowy");
  Gw::radioGroupsLoop();

  Gw::rfReceiver.loop();
  Gw::RfEvent ev;
  // kilka ramek na obieg, żeby nie blokować Supli
  for (int i = 0; i < 4 && Gw::rfReceiver.poll(&ev); i++) {
    Gw::ledFrame(ev.band);
    Gw::rfDevices.handle(ev);
  }
  Gw::loopMark("lista urządzeń");
  Gw::rfDevices.loop();
  Gw::loopMark("nadawanie 433 MHz");
  Gw::txLoop();
  Gw::loopMark("dziennik i aktualizacje");
  Gw::linkLogLoop();
  Gw::logSaveLoop();
  Gw::otaLoop();
  Gw::netUpdateLoop();
  Gw::ledLoop();

  static Gw::RadioWatch watch868;
  if (int what = watch868.update(Gw::wmbusReceiver.isRunning(), millis())) {
    Gw::logEvent(what == 1 ? Gw::LogLevel::Important : Gw::LogLevel::Normal,
                 what == 1 ? "Radio 868 MHz nie odpowiada, sprawdź przewody"
                           : "Radio 868 MHz znów odpowiada");
  }

  // W trybie konfiguracji Bluetooth nie skanuje: WiFi i Bluetooth mają wspólne
  // radio, a ciągłe skanowanie zagłusza sieć, którą nadaje bramka.
  static bool bleOff = false;
  const bool cfgMode = SuplaDevice.getDeviceMode() == Supla::DEVICE_MODE_CONFIG;
  if (cfgMode != bleOff) {
    bleOff = cfgMode;
    if (cfgMode) {
      Gw::bleReceiver.pause();
    } else {
      Gw::bleReceiver.resume();
    }
    SUPLA_LOG_INFO("BLE: scan %s", cfgMode ? "paused (config mode)" : "resumed");
  }
  // Strona płytki także w zwykłej pracy (dodawanie urządzeń radiowych).
  // Dostęp chroni hasło ustawiane przy pierwszym wejściu (ota.cpp, guard).
  static bool webStarted = false;
  if (!webStarted && WiFi.status() == WL_CONNECTED) {
    webStarted = true;
    SuplaDevice.handleAction(0, Supla::START_LOCAL_WEB_SERVER);
  }
#ifdef GW_DIAG
  static uint32_t lastHeapMs = 0;
  if (millis() - lastHeapMs >= 1000) {
    lastHeapMs = millis();
    logHeap("petla");
  }
#endif
}
