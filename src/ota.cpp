// SPDX-License-Identifier: GPL-3.0-or-later
#include "ota.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SuplaDevice.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <supla/log_wrapper.h>
#include <supla/storage/config.h>
#include <supla/storage/storage.h>

#include "ble_receiver.h"
#include "event_log.h"
#include "link_log.h"
#include "rf_devices.h"
#include "gw_settings.h"
#include "online_update.h"
#include "preview.h"
#include <esp_heap_caps.h>
#include "rgb_led.h"
#include "config.h"
#include "version_cmp.h"

// Nowy program musi się najpierw sprawdzić (otaLoop). Jeśli zawiesi się
// wcześniej, płytka po restarcie sama wróci do poprzedniej wersji.
extern "C" bool verifyRollbackLater() { return true; }

namespace Gw {

namespace {

constexpr const char *kUser = "admin";
constexpr const char *kRealm = "Bramka Supla";
constexpr const char *kPwdKey = "gw_ota_pwd";
constexpr size_t kPwdMin = 8;
constexpr size_t kPwdMax = 63;
constexpr uint32_t kConfirmMs = 20000;       // tyle pracy z WiFi = działa
constexpr uint32_t kGiveUpMs = 10 * 60000UL;  // tyle bez WiFi = cofnij

// Znacznik w pliku programu: chroni przed wgraniem programu innej płytki.
// Pierwszy znak nie może się w nim powtarzać (proste szukanie w strumieniu).
constexpr char kMarker[] = "GW-FW:S3-N16R8-MULTI";
constexpr size_t kMarkerLen = sizeof(kMarker) - 1;

WebServer *srv = nullptr;
bool allowed = false;    // bieżące przesyłanie jest zalogowane
bool success = false;
size_t markerPos = 0;
char error[96] = "";

bool loadPassword(char *out) {  // out: kPwdMax + 1
  out[0] = '\0';
  auto cfg = Supla::Storage::ConfigInstance();
  return cfg && cfg->getString(kPwdKey, out, kPwdMax + 1) && out[0];
}

// Panel otwieramy po adresie IP; obca nazwa oznacza próbę podszycia się
bool hostOk() {
  String h = srv->hostHeader();
  return h == WiFi.localIP().toString() || h == WiFi.softAPIP().toString();
}

// Żądania z naszej strony mają ten nagłówek; inna strona go nie doda
bool fromOurPage() { return hostOk() && srv->header("X-GW-OTA") == "1"; }

bool loggedIn() {
  char pwd[kPwdMax + 1];
  bool ok = loadPassword(pwd) && srv->authenticate(kUser, pwd);
  memset(pwd, 0, sizeof(pwd));
  return ok;
}

// Zapomniane hasło: tryb konfiguracji (przycisk BOOT) i połączenie z własną
// siecią WiFi bramki. Pozwala wejść do panelu i ustawić nowe hasło, ale nie
// wgrać program.
bool emergency() {
  return SuplaDevice.getDeviceMode() == Supla::DEVICE_MODE_CONFIG &&
         WiFi.softAPIP() != IPAddress() &&
         srv->client().localIP() == WiFi.softAPIP();
}

enum class Access { Allow, SetPassword, Login };

Access checkAccess(bool rescue, bool hasPwd, bool logged, bool updatePage) {
  if (rescue || logged) return Access::Allow;
  if (hasPwd) return Access::Login;
  return updatePage ? Access::Allow : Access::SetPassword;
}

// Wykonywane przed każdą stroną serwera, także stronami biblioteki Supla
bool guard(WebServer &server, Middleware::Callback next) {
  char pwd[kPwdMax + 1];
  bool hasPwd = loadPassword(pwd);
  memset(pwd, 0, sizeof(pwd));
  String uri = server.uri();
  bool updatePage = uri == "/update" || uri == "/update/haslo";
  switch (checkAccess(emergency(), hasPwd, hasPwd && loggedIn(), updatePage)) {
    case Access::Allow:
      return next();
    case Access::SetPassword:
      server.sendHeader("Location", "/update");
      server.send(302, "text/plain; charset=utf-8", "Najpierw ustaw hasło.");
      return true;
    case Access::Login:
      break;
  }
  // Sam podgląd i dziennik bez hasła, jeśli właściciel tak ustawił. Przeglądarka, która
  // już się logowała, dostaje pytanie o hasło i odpowiada na nie sama.
  if (server.method() == HTTP_GET && previewOpen() && hostOk() &&
      !server.hasHeader("Authorization") && !server.hasArg("panel")) {
    if (uri == "/podglad" || uri == "/dziennik" || uri == "/dziennik.txt") {
      return next();
    }
    if (uri == "/") {
      previewSendPage();
      return true;
    }
  }
  server.requestAuthentication(
      DIGEST_AUTH, kRealm,
      F("<meta charset=\"utf-8\"><p>Potrzebne hasło bramki (użytkownik: "
        "admin). Nie pamiętasz? Przytrzymaj przycisk BOOT, połącz się z "
        "siecią WiFi bramki i otwórz http://192.168.4.1/update</p>"));
  return true;
}

const char kHead[] =
    "<!DOCTYPE html><html lang=\"pl\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Aktualizacja bramki</title><style>"
    "body{font:15px/1.5 Helvetica,Arial,sans-serif;background:#00d151;"
    "color:#222;margin:0;padding:20px 10px 70px}"
    "div{background:#fff;border-radius:10px;padding:14px 16px;"
    "max-width:720px;margin:0 auto 12px;box-sizing:border-box}"
    "h3{font-weight:300;font-size:23px;margin:0 0 6px}p{margin:6px 0}"
    "p:empty{display:none}hr{border:0;border-top:1px solid #e6e8eb;"
    "margin:14px 0 10px}small{display:block;color:#666;margin:6px 0 0}"
    "input,button,select,.back{display:block;width:100%;box-sizing:border-box;"
    "font:inherit;border-radius:10px;padding:11px 12px;margin:8px 0 0}"
    "input,select{border:1px solid #ccc;background:#fff;color:#222}"
    "label{display:flex;align-items:center;gap:8px;margin:12px 0 0}"
    "input[type=checkbox]{width:18px;height:18px;margin:0;flex:none}"
    "input[type=file]{padding:6px;color:#666}"
    "input::file-selector-button{font:inherit;border:0;border-radius:7px;"
    "background:#e6e8eb;color:#222;padding:6px 12px;margin-right:10px;"
    "cursor:pointer}"
    "button,.back{color:#fff;background:#000;border:0;text-align:center;"
    "text-decoration:none;cursor:pointer}button:disabled{opacity:.4}"
    "[hidden]{display:none}progress{width:100%;margin-top:8px}"
    "nav{position:fixed;left:0;right:0;bottom:0;z-index:5;padding:8px 10px;"
    "background:#00d151}nav a{max-width:720px;margin:0 auto;"
    "box-sizing:border-box}"
    "nav .back{margin:0 auto}"
    "</style></head><body>";

const char kPwdForm[] =
    "<input type=\"password\" id=\"p1\" autocomplete=\"new-password\" "
    "placeholder=\"hasło, co najmniej 8 znaków\">"
    "<input type=\"password\" id=\"p2\" autocomplete=\"new-password\" "
    "placeholder=\"powtórz hasło\">"
    "<button onclick=\"setPwd()\">Zapisz hasło</button><p id=\"pm\"></p>"
    "</div><script>function setPwd(){var a=p1.value,m=pm;"
    "if(a!==p2.value){m.textContent='Hasła są różne.';return;}"
    "fetch('/update/haslo',{method:'POST',headers:{'X-GW-OTA':'1'},"
    "body:new URLSearchParams({p:a})}).then(function(r){"
    "return r.text().then(function(t){m.textContent=t;"
    "if(r.ok)setTimeout(function(){location.reload();},1500);});})"
    ".catch(function(){m.textContent='Brak połączenia z bramką.';});}"
    "</script>";

const char kUpload[] =
    "<p>Wybierz plik <b>bramka-s3-...bin</b>. Nie wyłączaj zasilania, dopóki "
    "bramka się nie uruchomi. WiFi, Supla i lista urządzeń zostają.</p>"
    "<input type=\"file\" id=\"f\" accept=\".bin\">"
    "<button id=\"b\" onclick=\"up()\">Wgraj</button>"
    "<progress id=\"g\" value=\"0\" max=\"100\" hidden></progress>"
    "<p id=\"m\"></p></div><script>function up(){var x=f.files[0];"
    "if(!x){m.textContent='Najpierw wybierz plik.';return;}"
    "b.disabled=true;g.hidden=false;m.textContent='Wgrywam...';"
    "var r=new XMLHttpRequest();r.open('POST','/update');"
    "r.setRequestHeader('X-GW-OTA','1');"
    "r.setRequestHeader('Content-Type','application/octet-stream');"
    "r.upload.onprogress=function(e){g.value=100*e.loaded/e.total;};"
    "r.onload=function(){m.textContent=r.responseText;"
    "if(r.status==200)setTimeout(wait,8000);else b.disabled=false;};"
    "r.onerror=function(){m.textContent='Połączenie przerwane. Program "
    "bramki się nie zmienił, spróbuj ponownie.';b.disabled=false;};"
    "r.send(x);}"
    "function wait(){fetch('/update',{cache:'no-store'}).then(function(){"
    "location.reload();}).catch(function(){setTimeout(wait,3000);});}"
    "</script>";

const char kOnline[] =
    "<div><h3>Nowa wersja z internetu</h3><p id=\"on\">Sprawdzam...</p>"
    "<progress id=\"og\" value=\"0\" max=\"100\" hidden></progress>"
    "<select id=\"ol\" onchange=\"on3()\" hidden></select>"
    "<p id=\"ot\"></p>"
    "<button id=\"oi\" onclick=\"on4()\" hidden>Zainstaluj</button>"
    "<button id=\"oc\" onclick=\"on2({a:'sprawdz'})\">Sprawdź teraz</button>"
    "<label><input type=\"checkbox\" id=\"ov\" "
    "onchange=\"on2({a:'dev',v:ov.checked?1:0})\">"
    "Pokaż wersje testowe (dev)</label>"
    "<small>Wersje testowe mogą mieć błędy. Możesz wybrać dowolną z nich albo "
    "wrócić do najnowszej głównej. Bramka sprawdza sama codziennie po 3 w "
    "nocy, a automatycznie instaluje tylko wersje główne.</small></div>"
    "<script>var od=0,oa=[];function on1(){fetch('/update/online',"
    "{cache:'no-store'}).then(function(r){return r.json();})"
    ".then(function(j){var busy=j.stan>0,t,k=ol.value;"
    "if(j.stan==1)t='Sprawdzam...';else if(j.stan==2)t='(1/2) Pobieram '+j.cel+"
    "': '+j.procent+' %';else if(j.stan==3||j.stan==4)t='(2/2) Aktualizuję: '+"
    "j.procent+' %. Nie odłączaj zasilania.';"
    "else if(j.stan==5){t='Gotowe. Bramka uruchamia się ponownie.';"
    "if(!od){od=1;setTimeout(wait,8000);}}"
    "else if(j.wersja)t='Dostępna nowsza wersja: '+j.wersja+'.';"
    "else t=j.sprawdzono?'Masz najnowszą wersję.':'Jeszcze nie sprawdzano.';"
    "if(!busy&&j.blad)t=j.blad+(j.wersja?' '+t:'');"
    "on.textContent=t;og.hidden=j.stan<2;og.value=j.procent;"
    "ov.checked=j.dev;ov.disabled=oc.disabled=busy;"
    "oa=busy?[]:j.lista;ol.textContent='';oa.forEach(function(x){"
    "ol.add(new Option(x.w+(x.d?' (testowa)':' (główna)')+"
    "(x.n?'':', starsza'),x.w));});"
    "if(oa.some(function(x){return x.w==k;}))ol.value=k;"
    "ol.hidden=oa.length<1;oi.hidden=oa.length<1;on3();"
    "if(busy&&!od)setTimeout(on1,1500);}).catch(function(){"
    "if(!od)setTimeout(on1,3000);});}"
    "function on3(){var x=oa[ol.selectedIndex];ot.textContent=x?x.o:'';}"
    "function on4(){var x=oa[ol.selectedIndex];if(x&&confirm('Zainstalować '+"
    "x.w+'? Bramka uruchomi się ponownie.'+(x.n?'':' To starsza wersja niż "
    "obecna: nowsze ustawienia mogą się w niej nie wczytać. Najpierw zapisz "
    "kopię ustawień, przycisk jest niżej na tej stronie.')))"
    "on2({a:'instaluj',w:x.w});}"
    "function on2(d){oc.disabled=ov.disabled=oi.disabled=true;"
    "fetch('/update/online',{method:'POST',headers:{'X-GW-OTA':'1'},"
    "body:new URLSearchParams(d)}).then(function(r){"
    "if(!r.ok)throw 0;setTimeout(function(){oi.disabled=false;on1();},1500);})"
    ".catch(function(){on.textContent='Nie udało się. Odśwież stronę.';});}"
    "on1();</script>";

const char kCopy[] =
    "<div><h3>Kopia ustawień</h3><p>W pliku jest lista urządzeń z nazwami i "
    "numerami kanałów oraz czarna lista. Nie ma w nim haseł, WiFi ani konta "
    "Supla.</p><a class=\"back\" href=\"/kopia\">Zapisz kopię na "
    "komputerze</a><hr><p>Wczytanie kopii zastąpi obecną listę urządzeń.</p>"
    "<input type=\"file\" id=\"cf\" accept=\".gwk\">"
    "<button id=\"cb\" onclick=\"cp()\">Wczytaj kopię</button>"
    "<p id=\"cm\"></p></div><script>function cp(){var x=cf.files[0];"
    "if(!x){cm.textContent='Najpierw wybierz plik.';return;}"
    "if(!confirm('Zastąpić obecną listę urządzeń zawartością pliku?'))return;"
    "cb.disabled=true;cm.textContent='Wczytuję...';"
    "var r=new XMLHttpRequest();r.open('POST','/kopia');"
    "r.setRequestHeader('X-GW-OTA','1');"
    "r.setRequestHeader('Content-Type','application/octet-stream');"
    "r.onload=function(){cm.textContent=r.responseText;"
    "if(r.status==200)setTimeout(wait,8000);else cb.disabled=false;};"
    "r.onerror=function(){cm.textContent='Połączenie przerwane. Spróbuj "
    "ponownie.';cb.disabled=false;};r.send(x);}</script>";

void sendPage() {
  if (!hostOk()) {
    srv->send(403, "text/plain; charset=utf-8",
              "Otwórz tę stronę po adresie IP bramki.");
    return;
  }
  char pwd[kPwdMax + 1];
  bool hasPwd = loadPassword(pwd);
  memset(pwd, 0, sizeof(pwd));
  String s;
  s.reserve(16384);
  s += kHead;
  s += F("<div><h3>Aktualizacja programu</h3><p>Teraz działa wersja <b>");
  s += GW_SW_VERSION;
  s += F("</b> (" GW_BOARD_NAME ").</p>");
  if (esp_ota_get_last_invalid_partition()) {
    s += F("<p><b>Ostatnia aktualizacja nie uruchomiła się poprawnie, więc "
           "bramka wróciła do poprzedniej wersji.</b></p>");
  }
  if (hasPwd && !loggedIn()) {  // wejście awaryjne, patrz emergency()
    s += F("<p>Ustaw nowe hasło bramki. Program wgrasz po zalogowaniu.</p>");
  } else if (hasPwd) {
    s += kUpload;
    s += kOnline;
    s += kCopy;
    s += F("<div><h3>Zmiana hasła bramki</h3>");
  } else {
    s += F("<p>Ustaw hasło bramki. Chroni cały panel i wgrywanie programu. "
           "Potem zalogujesz się jako <b>admin</b> i tym hasłem.</p>");
  }
  s += kPwdForm;
  s += F("<nav><a class=\"back\" href=\"/\">Wróć do panelu</a></nav></body></html>");
  srv->sendHeader("X-Frame-Options", "DENY");
  srv->sendHeader("Cache-Control", "no-store");
  srv->send(200, "text/html; charset=utf-8", s);
}

void handlePassword() {
  if (!fromOurPage()) {
    srv->send(403, "text/plain; charset=utf-8", "Niedozwolone żądanie.");
    return;
  }
  String p = srv->arg("p");
  if (p.length() < kPwdMin || p.length() > kPwdMax) {
    srv->send(400, "text/plain; charset=utf-8",
              "Hasło musi mieć od 8 do 63 znaków (polskie litery liczą się "
              "podwójnie).");
    return;
  }
  auto cfg = Supla::Storage::ConfigInstance();
  if (!cfg || !cfg->setString(kPwdKey, p.c_str())) {
    srv->send(500, "text/plain; charset=utf-8", "Nie udało się zapisać.");
    return;
  }
  cfg->commit();
  logEvent(LogLevel::Normal, "Zmieniono hasło bramki");
  srv->send(200, "text/plain; charset=utf-8", "Hasło zapisane.");
}

void fail(const char *msg) {
  if (!error[0]) strlcpy(error, msg, sizeof(error));
  if (Update.isRunning()) Update.abort();
  ledOta(false);
  bleReceiver.resume();
  SUPLA_LOG_ERROR("OTA: %s", error);
  logEvent(LogLevel::Important, "Nie wgrano programu z pliku: %s", error);
}

// Kolejne kawałki pliku; serwer woła to w trakcie odbierania
void handleData() {
  HTTPRaw &raw = srv->raw();
  switch (raw.status) {
    case RAW_START:
      success = false;
      error[0] = '\0';
      markerPos = 0;
      allowed = fromOurPage() && loggedIn();
      if (!allowed) return;
      if (netUpdateState() != NetUpdate::Idle) {
        strlcpy(error, "Trwa pobieranie z internetu.", sizeof(error));
        return;
      }
      SUPLA_LOG_INFO("OTA: start");
      loopExpectLong("Wgrywanie programu z pliku");
      bleReceiver.pause();
      ledOta(true);
      if (!Update.begin(UPDATE_SIZE_UNKNOWN)) fail(Update.errorString());
      break;
    case RAW_WRITE:
      if (!allowed || error[0]) return;
      for (size_t i = 0; i < raw.currentSize && markerPos < kMarkerLen; i++) {
        char c = static_cast<char>(raw.buf[i]);
        markerPos = c == kMarker[markerPos] ? markerPos + 1
                    : c == kMarker[0]       ? 1
                                            : 0;
      }
      if (Update.write(raw.buf, raw.currentSize) != raw.currentSize) {
        fail(Update.errorString());
      }
      break;
    case RAW_END:
      if (!allowed || error[0]) return;
      if (markerPos < kMarkerLen) {
        fail("To nie jest program dla tej bramki.");
      } else if (!Update.end(true)) {  // sprawdza sumę kontrolną pliku
        fail(Update.errorString());
      } else {
        success = true;
      }
      break;
    case RAW_ABORTED:
      if (allowed) fail("Przesyłanie przerwane.");
      break;
  }
}

void handleDone() {
  if (!allowed && fromOurPage()) {
    // Przeglądarka sama powtórzy wysyłanie z nowym logowaniem
    srv->requestAuthentication(DIGEST_AUTH, kRealm, "Potrzebne hasło.");
  } else if (!allowed) {
    srv->send(403, "text/plain; charset=utf-8", "Niedozwolone żądanie.");
  } else if (!success) {
    String s = F("Nie wgrano, działa dalej poprzednia wersja. Powód: ");
    s += error[0] ? error : "pusty plik";
    srv->send(400, "text/plain; charset=utf-8", s);
  } else {
    srv->send(200, "text/plain; charset=utf-8",
              "Wgrane. Bramka uruchamia się ponownie, strona odświeży się "
              "sama za kilkanaście sekund.");
    SUPLA_LOG_INFO("OTA: done, restart");
    logEvent(LogLevel::Normal, "Wgrano program z pliku");
    SuplaDevice.scheduleSoftRestart(1500);
  }
  allowed = false;
}

void sendOnline() {
  JsonDocument doc;
  doc["stan"] = static_cast<int>(netUpdateState());
  doc["procent"] = netUpdatePercent();
  doc["wersja"] = netUpdateVersion();
  doc["cel"] = netUpdateTarget();
  doc["dev"] = devVersions();
  doc["blad"] = netUpdateError();
  doc["sprawdzono"] = netUpdateChecked();
  JsonArray list = doc["lista"].to<JsonArray>();
  NetRelease r;
  for (int i = 0; netUpdateRelease(i, &r); i++) {
    // Starsza główna ma sens tylko jako powrót z wersji testowej
    bool useful = r.newer || devVersions() || isDevVersion(GW_SW_VERSION);
    if (r.running || !useful) continue;
    JsonObject o = list.add<JsonObject>();
    o["w"] = r.version;
    o["o"] = r.notes;
    o["d"] = r.dev;
    o["n"] = r.newer;
  }
  String s;
  serializeJson(doc, s);
  srv->sendHeader("Cache-Control", "no-store");
  srv->send(200, "application/json; charset=utf-8", s);
}

void handleOnline() {
  if (!fromOurPage() || !loggedIn()) {
    srv->send(403, "text/plain; charset=utf-8", "Niedozwolone żądanie.");
    return;
  }
  String action = srv->arg("a");
  if (action == "instaluj") {
    if (!netUpdateInstall(srv->arg("w").c_str())) {
      srv->send(409, "text/plain; charset=utf-8", "Nie ma tej wersji.");
      return;
    }
  } else {
    if (action == "dev") setDevVersions(srv->arg("v") == "1");
    netUpdateCheck();
  }
  srv->send(200, "text/plain; charset=utf-8", "OK");
}

uint8_t *copyBuf = nullptr;
size_t copyLen = 0;
bool copyAllowed = false;
bool copyTooBig = false;

uint8_t *copyAlloc() {
  return static_cast<uint8_t *>(heap_caps_malloc(
      RfDevices::copyMaxSize(), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

void sendCopy() {
  if (!hostOk()) {
    srv->send(403, "text/plain; charset=utf-8",
              "Otwórz tę stronę po adresie IP bramki.");
    return;
  }
  uint8_t *buf = copyAlloc();
  size_t len = buf ? rfDevices.makeCopy(buf, RfDevices::copyMaxSize()) : 0;
  if (len == 0) {
    srv->send(500, "text/plain; charset=utf-8", "Nie udało się zrobić kopii.");
  } else {
    srv->sendHeader("Content-Disposition",
                    "attachment; filename=\"bramka-kopia.gwk\"");
    srv->sendHeader("Cache-Control", "no-store");
    srv->setContentLength(len);
    srv->send(200, "application/octet-stream", "");
    webSendStart();
    if (webSend(srv, reinterpret_cast<const char *>(buf), len)) {
      logEvent(LogLevel::Detail, "Pobrano kopię ustawień");
    }
  }
  heap_caps_free(buf);
}

void handleCopyData() {
  HTTPRaw &raw = srv->raw();
  switch (raw.status) {
    case RAW_START:
      heap_caps_free(copyBuf);
      copyBuf = nullptr;
      copyLen = 0;
      copyTooBig = false;
      copyAllowed = fromOurPage() && loggedIn();
      if (copyAllowed) {
        copyBuf = copyAlloc();
        loopExpectLong("Wczytywanie kopii");
      }
      break;
    case RAW_WRITE:
      if (!copyBuf || copyTooBig) return;
      if (copyLen + raw.currentSize > RfDevices::copyMaxSize()) {
        copyTooBig = true;
        return;
      }
      memcpy(copyBuf + copyLen, raw.buf, raw.currentSize);
      copyLen += raw.currentSize;
      break;
    case RAW_END:
      break;
    case RAW_ABORTED:
      heap_caps_free(copyBuf);
      copyBuf = nullptr;
      break;
  }
}

void handleCopyDone() {
  if (!copyAllowed && fromOurPage()) {
    srv->requestAuthentication(DIGEST_AUTH, kRealm, "Potrzebne hasło.");
  } else if (!copyAllowed) {
    srv->send(403, "text/plain; charset=utf-8", "Niedozwolone żądanie.");
  } else if (copyBuf && !copyTooBig &&
             rfDevices.requestRestore(copyBuf, copyLen)) {
    copyBuf = nullptr;  // bufor przejęła lista urządzeń
    logEvent(LogLevel::Normal, "Wczytano kopię ustawień");
    srv->send(200, "text/plain; charset=utf-8",
              "Kopia przyjęta. Bramka uruchamia się ponownie, strona odświeży "
              "się sama za kilkanaście sekund.");
  } else {
    srv->send(400, "text/plain; charset=utf-8",
              "To nie jest poprawna kopia z tej bramki. Nic nie zmieniono.");
  }
  heap_caps_free(copyBuf);
  copyBuf = nullptr;
  copyAllowed = false;
}

}  // namespace

bool otaFromOurPage() { return fromOurPage(); }

bool otaImageIsOurs(const uint8_t *data, size_t len) {
  if (len < 1000 || data[0] != 0xE9) return false;  // znacznik pliku ESP32
  return memmem(data, len, kMarker, kMarkerLen) != nullptr;
}

void otaBegin(WebServer *server) {
  srv = server;
  static const char *kHeaders[] = {"X-GW-OTA"};
  srv->collectHeaders(kHeaders, 1);
  srv->addMiddleware(guard);
  srv->on("/update", HTTP_GET, sendPage);
  srv->on("/update", HTTP_POST, handleDone, handleData);
  srv->on("/update/online", HTTP_GET, sendOnline);
  srv->on("/update/online", HTTP_POST, handleOnline);
  srv->on("/kopia", HTTP_GET, sendCopy);
  srv->on("/kopia", HTTP_POST, handleCopyDone, handleCopyData);
  srv->on("/update/haslo", HTTP_POST, handlePassword);
}

void otaLoop() {
  static bool done = false;
  static uint32_t wifiSince = 0;
  if (done) return;
  esp_ota_img_states_t state;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) !=
          ESP_OK ||
      state != ESP_OTA_IMG_PENDING_VERIFY) {
    done = true;
    return;
  }
  uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiSince) wifiSince = now | 1;
    if (now - wifiSince >= kConfirmMs) {
      esp_ota_mark_app_valid_cancel_rollback();
      SUPLA_LOG_INFO("OTA: new version confirmed");
      done = true;
    }
    return;
  }
  wifiSince = 0;
  if (now >= kGiveUpMs) {
    SUPLA_LOG_ERROR("OTA: no WiFi with new version, going back");
    esp_ota_mark_app_invalid_rollback_and_reboot();
    done = true;  // nie ma do czego wracać
  }
}

}  // namespace Gw
