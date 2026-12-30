// SPDX-License-Identifier: GPL-3.0-or-later
#include "rf_devices.h"

#include <LittleFS.h>
#include <SuplaDevice.h>
#include <esp_random.h>
#include <math.h>
#include <memory>
#include <supla/actions.h>
#include <supla/control/action_trigger.h>
#include <supla/events.h>
#include <supla/control/virtual_relay.h>
#include <supla/log_wrapper.h>
#include <supla/protocol/supla_srpc.h>
#include <supla/network/html_element.h>
#include <supla/network/web_sender.h>
#include <supla/network/web_server.h>
#include <supla/sensor/general_purpose_measurement.h>
#include <supla/sensor/pressure.h>
#include <supla/sensor/rain.h>
#include <supla/sensor/virtual_binary.h>
#include <supla/sensor/virtual_hygromometer.h>
#include <supla/sensor/virtual_impulse_counter.h>
#include <supla/sensor/virtual_therm_hygro_meter.h>
#include <supla/sensor/virtual_thermometer.h>
#include <supla/sensor/wind.h>
#include <supla/storage/config.h>
#include <supla/storage/storage.h>

#include "auto_add.h"
#include "block_list.h"
#include "cloud_sync.h"
#include "seen_list.h"
#include "virtual_meters.h"
#include "list_io.h"
#include "device_room.h"
#include "backup_file.h"
#include "device_health.h"
#include "meter_keys.h"
#include "gw_settings.h"
#include <esp_heap_caps.h>
#include <new>
#include "list_store.h"
#include "event_log.h"
#include "pair_rules.h"
#include "radio_group.h"
#include "tx433.h"

namespace Gw {

RfDevices rfDevices;

namespace {

constexpr const char *kFile = "/rf_devices.bin";
constexpr const char *kBackupKey = "devices";
constexpr size_t kImageMax = sizeof(ListHeader) + RF_DEV_MAX * sizeof(DeviceRec);
constexpr uint32_t kRestartDelayMs = 1500;

// Czujniki Supli, które biorą wartość z getValue() - tu z pamięci
template <class Base>
class VirtualValue : public Base {
 public:
  double getValue() override { return value; }
  void set(double v) { value = v; }
  void clear() { value = -1.0; }  // *_NOT_AVAILABLE dla tych typów

 private:
  double value = -1.0;
};
using VPressure = VirtualValue<Supla::Sensor::Pressure>;
using VWind = VirtualValue<Supla::Sensor::Wind>;
using VRain = VirtualValue<Supla::Sensor::Rain>;

// Źródła sygnału, według których panel grupuje urządzenia
struct BandGroup {
  uint16_t band;
  const char *title;
  const char *hint;  // gdy nic nie wykryto
};
const BandGroup GROUPS[] = {
    {2400, "Bluetooth", "Na razie nic nowego. Czujniki nadają zwykle co "
                        "kilka-kilkadziesiąt sekund."},
    {433, "Radio 433 MHz (piloty, stacje pogody)",
     "Na razie nic nowego. Naciśnij przycisk pilota albo poczekaj na "
     "nadawanie czujnika (zwykle co 30-60 s)."},
    {868, "Radio 868 MHz (licznik wody)",
     "Na razie nic nowego. Licznik nadaje sam, czasem trzeba poczekać kilka "
     "minut."},
};

// Pasmo spoza listy trafia do 433, żeby żadne urządzenie nie zniknęło
uint16_t groupBand(uint16_t band) {
  return band == 2400 || band == 868 ? band : 433;
}

void appendf(char *buf, size_t size, const char *fmt, double v) {
  size_t len = strlen(buf);
  if (len + 3 >= size) return;
  if (len > 0) {
    strncat(buf, ", ", size - len - 1);
    len = strlen(buf);
  }
  snprintf(buf + len, size - len, fmt, v);
}

void appendText(char *buf, size_t size, const char *text) {
  size_t len = strlen(buf);
  if (len > 0) strncat(buf, ", ", size - len - 1);
  strncat(buf, text, size - strlen(buf) - 1);
}

void summarize(const RfEvent &ev, char *buf, size_t size,
               bool withBattery = true) {
  buf[0] = '\0';
  if (ev.caps & CAP_TEMP) appendf(buf, size, "%.1f °C", ev.temperature);
  if (ev.caps & CAP_HUMI) appendf(buf, size, "%.0f %%", ev.humidity);
  if (ev.caps & CAP_PRESSURE) appendf(buf, size, "%.0f hPa", ev.pressure);
  if (ev.caps & CAP_WIND) appendf(buf, size, "wiatr %.1f m/s", ev.wind);
  if (ev.caps & CAP_RAIN) appendf(buf, size, "opad %.1f mm", ev.rain);
  if (ev.caps & CAP_WATER) appendf(buf, size, "%.3f m³", ev.water);
  if (ev.caps & CAP_HEAT) appendf(buf, size, "%.1f kWh", ev.heat);
  if (ev.caps & CAP_LUX) appendf(buf, size, "%.0f lx", ev.lux);
  if (ev.caps & CAP_UV) appendf(buf, size, "UV %.1f", ev.uv);
  if (ev.caps & CAP_MOISTURE) appendf(buf, size, "gleba %.0f %%", ev.moisture);
  if (ev.caps & CAP_CONTACT) {
    appendText(buf, size, ev.contact ? "stan: aktywny" : "stan: spokój");
  }
  if (ev.caps & CAP_PRESENCE) appendText(buf, size, "jest w zasięgu");
  if (ev.caps & CAP_MOTION) {
    appendText(buf, size, ev.motion ? "ruch" : "brak ruchu");
  }
  for (int i = 0; i < GP_COUNT; i++) {
    if (!(ev.gpMask >> i & 1)) continue;
    const GpField &f = GP_FIELDS[i];
    char t[64];
    snprintf(t, sizeof(t), "%s %.*f %s", f.label, f.precision, ev.gp[i],
             f.unit);
    if (strlen(buf) + strlen(t) + 3 > size) break;
    appendText(buf, size, t);
  }
  if (ev.caps & CAP_BUTTON) appendText(buf, size, "przycisk");
  if (withBattery && ev.batteryOk == 0) appendText(buf, size, "słaba bateria");
}

static const char *clickName(int ev) {
  switch (ev) {
    case Supla::ON_CLICK_1: return "wciśnięcie 1x";
    case Supla::ON_CLICK_2: return "wciśnięcie 2x";
    case Supla::ON_CLICK_3: return "wciśnięcie 3x";
    case Supla::ON_CLICK_4: return "wciśnięcie 4x";
    case Supla::ON_CLICK_5: return "wciśnięcie 5x";
    default: return "akcja";
  }
}

// Włącznik w Supli: włączenie nadaje kod pilota, po chwili sam się wyłącza
class TxButton : public Supla::Control::VirtualRelay {
 public:
  explicit TxButton(const char *key)
      : Supla::Control::VirtualRelay(
            SUPLA_BIT_FUNC_POWERSWITCH | SUPLA_BIT_FUNC_LIGHTSWITCH |
            SUPLA_BIT_FUNC_CONTROLLINGTHEGATE |
            SUPLA_BIT_FUNC_CONTROLLINGTHEGARAGEDOOR |
            SUPLA_BIT_FUNC_CONTROLLINGTHEGATEWAYLOCK |
            SUPLA_BIT_FUNC_CONTROLLINGTHEDOORLOCK) {
    strlcpy(txKey, key, sizeof(txKey));
    getChannel()->setDefaultFunction(SUPLA_CHANNELFNC_POWERSWITCH);
    setDefaultStateOff();
  }
  void turnOn(_supla_int_t = 0) override {
    Supla::Control::VirtualRelay::turnOn(0);
    onSinceMs = millis();
    // Odtworzenie stanu przy starcie niczego nie nadaje
    if (armed) txSend(txKey);
  }
  void iterateAlways() override {
    Supla::Control::VirtualRelay::iterateAlways();
    armed = true;
    if (isOn() && millis() - onSinceMs >= 1000) turnOff();
  }

 private:
  char txKey[RF_KEY_MAX + 1];
  uint32_t onSinceMs = 0;
  bool armed = false;
};

bool isTx(const DeviceRec &d) {
  return d.nch == 1 && static_cast<ChKind>(d.ch[0].kind) == ChKind::Tx;
}

bool isVirtual(const DeviceRec &d) { return isVirtKey(d.key); }

// Sekcja "Urządzenia radiowe" w panelu WWW
class RfDevicesHtml : public Supla::HtmlElement {
 public:
  RfDevicesHtml() : Supla::HtmlElement(Supla::HTML_SECTION_FORM) {}

  void send(Supla::WebSender *sender) override {
    sender->send(
        "<script>function rfAct(b,a){var f=b.form;"
        "if(a=='rf_del'&&!confirm('Usunąć to urządzenie i jego kanały? "
        "Trafi na czarną listę, więc samo się nie doda.'))"
        "return;var k=b.dataset.k,w='',h='';if(a=='rf_add')"
        "w=document.getElementById('rfn'+b.dataset.i).value;"
        "if(a=='rf_ren'){w=document.getElementById('rfm'+b.dataset.i).value"
        ".trim();if(!w){alert('Wpisz nazwę.');return;}}"
        "if(a=='rf_rep'){var e=document.getElementById('rfs'+b.dataset.i);"
        "if(!e.value){alert('Najpierw wybierz z listy, które urządzenie "
        "zastąpić.');return;}"
        "if(!confirm('To urządzenie przejmie nazwę i kanały po: '"
        "+e.options[e.selectedIndex].text+'. Kontynuować?'))return;"
        "f.rf_old.value=e.value;}"
        "if(a=='rf_vm'){var V=function(i){var e=document.getElementById(i);"
        "return e?e.value.trim():'';};w=V('vmn');var c=[V('vm0')],s=V('vms')"
        ".replace(',','.');for(var i=1;i<4;i++)if(V('vm'+i))c.push(V('vm'+i));"
        "if(!w||!c[0]||c.length<2){alert('Wpisz nazwę i wybierz co najmniej "
        "dwa liczniki.');return;}"
        "for(var i=0;i<c.length;i++)if(c.indexOf(c[i])!=i){"
        "alert('Ten sam licznik jest wybrany dwa razy.');return;}"
        "s=s?Number(s):0;if(!(s>=0&&s<1000000)){alert('Stan początkowy wpisz "
        "w m³, na przykład 12,5.');return;}"
        "h='Licz/'+c.join('-')+'|'+Math.round(s*1000);}"
        "if(a=='rf_tx'&&!confirm('Bramka utworzy w Supli przycisk, który "
        "nadaje ten sam kod co pilot. Kontynuować?'))return;"
        // Najpierw świeży token: po restarcie bramki ten ze strony jest
        // nieważny i zapis kończył się "Invalid POST request".
        "b.disabled=true;fetch('/rf',{cache:'no-store'})"
        ".then(function(r){if(!r.ok)throw 0;return r.text();})"
        ".then(function(t){var m=t.match(/data-csrf=\"([0-9A-Fa-f]+)\"/);"
        "if(!m)throw 0;var x=document.createElement('div');x.innerHTML=t;"
        "var q=x.querySelectorAll('button'),ok=false;"
        "for(var i=0;i<q.length;i++)if(q[i].dataset.k==k)ok=true;"
        "if(!ok){b.disabled=false;alert(a=='rf_add'||a=='rf_rep'?'Bramka była uruchamiana "
        "ponownie i jeszcze nie słyszy tego urządzenia. Naciśnij pilota albo "
        "poczekaj na odczyt i spróbuj jeszcze raz.':"
        "'Tego urządzenia nie ma już na liście. Odśwież stronę.');return;}"
        "f.csrf.value=m[1];f[a].value=h||k;f.rf_name.value=w;"
        "HTMLFormElement.prototype.submit.call(f);})"
        ".catch(function(){b.disabled=false;alert('Bramka teraz nie "
        "odpowiada. Spróbuj ponownie za kilka sekund.');});}"
        // Klucz licznika: bramka od razu sprawdza go na odebranych ramkach
        "function wmKey(b,f){var e=document.getElementById(b.dataset.e),"
        "m=e.parentNode.querySelector('.wm');"
        "if(!f&&!e.value.trim()){m.textContent='Wpisz klucz.';return;}"
        "b.disabled=true;m.textContent='Sprawdzam...';"
        "fetch('/licznik/klucz',{method:'POST',headers:{'X-GW-OTA':'1'},"
        "body:new URLSearchParams({l:b.dataset.k,k:f?'':e.value,f:f?1:0})})"
        ".then(function(r){return r.text().then(function(t){"
        "m.textContent=t;b.disabled=false;if(r.ok)e.value='';});})"
        ".catch(function(){b.disabled=false;"
        "m.textContent='Bramka teraz nie odpowiada.';});}"
        // Co 5 s pobiera z /rf samą sekcję RF (1-2 KB zamiast całej strony,
        // której budowa w trakcie łączenia TLS kończyła się brakiem pamięci).
        // Wstrzymuje się, gdy karta jest ukryta albo ktoś wpisuje nazwę.
        // Zwinięte grupy pamięta przeglądarka, bo odświeżanie podmienia listę
        "function rfGet(k){try{return localStorage.getItem(k);}"
        "catch(e){return null;}}"
        "function rfFold(){var d=document.querySelectorAll('#rfbox details');"
        "for(var i=0;i<d.length;i++){"
        "var v=rfGet(d[i].dataset.g);if(v!==null)d[i].open=v!='0';}}"
        "document.addEventListener('toggle',function(e){"
        "var g=e.target.dataset&&e.target.dataset.g;if(!g)return;"
        "try{localStorage.setItem(g,e.target.open?'1':'0');}catch(x){}},true);"
        "var B=null;setInterval(function(){if(document.hidden)return;"
        "var b=document.getElementById('rfbox');if(!b)return;"
        "var n=b.querySelectorAll('input,select');"
        "for(var i=0;i<n.length;i++)if(n[i].value!=(n[i].dataset.v||'')||"
        "n[i]===document.activeElement)return;"
        "fetch('/rf',{cache:'no-store'})"
        // Po restarcie bramki (inny numer startu) przeładowuje całą stronę,
        // bo stary token CSRF formularza jest już nieważny.
        ".then(function(r){return r.ok?r.text():null;}).then(function(t){"
        "if(!t)return;var m=t.match(/data-boot=\"(\\d+)\"/);"
        "if(B===null){var e=document.getElementById('rfboot');"
        "B=e?e.dataset.boot:'';}"
        "if(m&&B&&m[1]!==B){location.reload();return;}"
        "b.innerHTML=t;rfFold();}).catch(function(){});},5000);</script>"
        "<input type=\"hidden\" name=\"rf_add\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_name\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_del\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_block\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_unblock\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_ren\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_rep\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_old\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_tx\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_send\" value=\"\">"
        "<input type=\"hidden\" name=\"rf_vm\" value=\"\">"
        // Strona Supli powiększa przyciski i odstępy tabel, dlatego wiersze
        // mają własny wygląd (opis po lewej, przycisk po prawej).
        "<style>.rfd{display:flex;align-items:center;gap:10px;padding:8px 0;"
        "border-top:1px solid #e6e8eb}.rfd>div{flex:1;min-width:0}"
        ".rfd code{font-size:12px;color:#666;overflow-wrap:anywhere}"
        ".rfd small{display:block;color:#666;font-size:12px}"
        "#rfbox details{margin:8px 0}"
        "#rfbox summary{cursor:pointer;padding:8px 10px;font-weight:bold;"
        "background:#eef1f4;color:#222;border-radius:6px}"
        ".rfd .rfb{flex:none;display:flex;flex-direction:column;gap:6px}"
        ".rfd .rfb button+button{background:#777}"
        ".rfd .weak{color:#c62828;font-weight:bold}"
        ".rfd .on{color:#00a000;font-weight:bold}"
        ".rfd input,.rfd select,.rft input{width:100%;max-width:220px;"
        "margin-top:4px;padding:3px 8px;box-sizing:border-box;font-size:13px;"
        "border:1px solid #ccc;border-radius:6px;background:#fff;color:#222}"
        ".rfg{display:grid;gap:10px;padding:10px 0;"
        "grid-template-columns:repeat(auto-fill,minmax(200px,1fr))}"
        ".rft{border:1px solid #dfe3e8;border-radius:10px;padding:10px 12px;"
        "background:#fff;color:#222;min-width:0;text-align:left}"
        ".rft.warn{border:2px solid #c62828}"
        ".rft .nm{font-weight:bold;overflow-wrap:anywhere}"
        ".rft .val{font-size:26px;line-height:1.3;overflow-wrap:anywhere}"
        ".rft .old{color:#999}.rft .hot{color:#00852b}"
        ".rft small{display:block;color:#666;font-size:12px}"
        ".rft .msg{color:#c62828;font-weight:bold}"
        ".rft .bar{height:6px;border-radius:3px;background:#e6e8eb;"
        "margin:2px 0 6px;overflow:hidden}"
        ".rft .bar i{display:block;height:6px}"
        ".rft .ok{background:#00a63f}.rft .mid{background:#e0a100}"
        ".rft .bad{background:#c62828}"
        "#rfbox .rft details{margin:6px 0 0}"
        "#rfbox .rft summary{background:none;padding:2px 0;font-size:12px;"
        "font-weight:normal;color:#666}"
        ".rft code{font-size:12px;overflow-wrap:anywhere}"
        // Rozwinięty kafelek zajmuje cały wiersz, sąsiad wskakuje w lukę
        ".rfg{grid-auto-flow:dense}"
        ".rft:has(details[open]){grid-column:1/-1}"
        ".rft button,.rft .act a{width:auto;margin:0;padding:8px 12px;"
        "font-size:13px;line-height:1.3;box-shadow:none;border-radius:8px;"
        "box-sizing:border-box}.rft>button{margin-top:6px}"
        ".rft .ren,.rft .act{display:flex;flex-wrap:wrap;gap:8px;"
        "margin-top:10px}"
        ".rft .ren input{flex:1 1 150px;width:auto;max-width:none;"
        "min-width:0;margin:0;padding:7px 10px;border-radius:8px}"
        ".rft .act>*{flex:1 1 110px;text-align:center}"
        ".rft .act a,.rft .act button{background:#eef1f4;color:#222;"
        "border:1px solid #dfe3e8;text-decoration:none}"
        ".rft .act button[onclick*=rf_del]{background:#fff;color:#c62828;"
        "border-color:#c62828}"
        ".rfd button{flex:none;width:auto;margin:0;padding:6px 12px;"
        "font-size:13px;box-shadow:none}</style>");

    sender->send("<div id=\"rfbox\">");
    sendBox(sender);
    sender->send("</div><script>rfFold();</script>");
  }

  // Same kafelki, bez przycisków, kluczy i tokenu
  void sendPreview(Supla::WebSender *sender) {
    int n = rfDevices.deviceCount();
    if (n == 0) sender->send("<p>Nie ma jeszcze urządzeń.</p>");
    for (const auto &g : GROUPS) {
      bool any = false;
      for (int i = 0; i < n; i++) {
        if (groupBand(rfDevices.device(i).band) != g.band) continue;
        if (!any) {
          sender->send("<h4>");
          sender->send(g.title);
          sender->send("</h4><div class=\"rfg\">");
          any = true;
        }
        sendTile(sender, i, true);
      }
      if (any) sender->send("</div>");
    }
  }

  // Zawartość sekcji RF; także odpowiedź na GET /rf
  void sendBox(Supla::WebSender *sender) {
    static uint32_t bootId = esp_random() % 1000000000UL;
    auto server = Supla::WebServer::Instance();
    const char *token = server ? server->getCsrfToken() : nullptr;
    char boot[128];
    snprintf(boot, sizeof(boot),
             "<i id=\"rfboot\" data-boot=\"%lu\" data-csrf=\"%s\"></i>",
             static_cast<unsigned long>(bootId), token ? token : "");
    sender->send(boot);
    if (rfDevices.restartPending()) {
      sender->send(
          "<div class=\"box\"><h3>Zapisano</h3><p>Bramka uruchamia się "
          "ponownie z nową listą kanałów. Odśwież stronę za około 20 s."
          "</p></div>");
    }

    sender->send("<div class=\"box\"><h3>Dodane urządzenia</h3>");
    sendAdded(sender);
    sender->send("</div>");

    sender->send("<div class=\"box\"><h3>Wykryte w pobliżu</h3>");
    sendDiscovered(sender);
    sender->send("</div>");
    sendSeen(sender);
    sendBlocked(sender);
  }

  bool handleResponse(const char *key, const char *value) override {
    if (strcmp(key, "rf_add") == 0) {
      strncpy(add, value, sizeof(add) - 1);
      add[sizeof(add) - 1] = '\0';
      return true;
    }
    if (strcmp(key, "rf_name") == 0) {
      strncpy(name, value, sizeof(name) - 1);
      name[sizeof(name) - 1] = '\0';
      return true;
    }
    if (strcmp(key, "rf_del") == 0) {
      strncpy(del, value, sizeof(del) - 1);
      del[sizeof(del) - 1] = '\0';
      return true;
    }
    if (strcmp(key, "rf_block") == 0) {
      strlcpy(block, value, sizeof(block));
      return true;
    }
    if (strcmp(key, "rf_unblock") == 0) {
      strlcpy(unblock, value, sizeof(unblock));
      return true;
    }
    if (strcmp(key, "rf_ren") == 0) {
      strlcpy(rename, value, sizeof(rename));
      return true;
    }
    if (strcmp(key, "rf_rep") == 0) {
      strlcpy(replace, value, sizeof(replace));
      return true;
    }
    if (strcmp(key, "rf_tx") == 0) {
      strlcpy(tx, value, sizeof(tx));
      return true;
    }
    if (strcmp(key, "rf_send") == 0) {
      strlcpy(txNow, value, sizeof(txNow));
      return true;
    }
    if (strcmp(key, "rf_vm") == 0) {
      strlcpy(virt, value, sizeof(virt));
      return true;
    }
    if (strcmp(key, "rf_old") == 0) {
      strlcpy(old, value, sizeof(old));
      return true;
    }
    return false;
  }

  void onProcessingEnd() override {
    if (add[0]) {
      rfDevices.requestAdd(add, name);
    }
    if (del[0]) {
      rfDevices.requestRemove(del);
    }
    if (block[0]) rfDevices.requestBlock(block, true);
    if (unblock[0]) rfDevices.requestBlock(unblock, false);
    if (rename[0] && name[0]) rfDevices.requestRename(rename, name);
    if (replace[0] && old[0]) rfDevices.requestReplace(old, replace);
    if (tx[0]) rfDevices.requestAddTx(tx);
    if (txNow[0]) rfDevices.requestSend(txNow);
    if (virt[0]) rfDevices.requestAddVirtual(virt, name);
    tx[0] = txNow[0] = virt[0] = '\0';
    add[0] = name[0] = del[0] = block[0] = unblock[0] = '\0';
    rename[0] = replace[0] = old[0] = '\0';
  }

 private:
  static void sendUrlPart(Supla::WebSender *sender, const char *s) {
    char t[4];
    for (; *s; s++) {
      bool plain = isalnum(static_cast<uint8_t>(*s)) || *s == '-' || *s == '_';
      snprintf(t, sizeof(t), plain ? "%c" : "%%%02X", static_cast<uint8_t>(*s));
      sender->send(t);
    }
  }

  void sendButton(Supla::WebSender *sender, const char *action,
                  const char *label, const char *key, int index) {
    char buf[192];  // znacznik ma ~120 znaków - 96 ucinało onclick
    snprintf(buf, sizeof(buf),
             "<button type=\"button\" data-i=\"%d\" onclick=\"rfAct(this,'%s')\" "
             "data-k=\"",
             index, action);
    sender->send(buf);
    sender->sendSafe(key);
    sender->send("\">");
    sender->send(label);
    sender->send("</button>");
  }

  // Drobny wiersz: ile ramek, siła sygnału i kiedy ostatnio
  void sendRadio(Supla::WebSender *sender, const DiscoveredDevice &d,
                 uint32_t now) {
    uint32_t ago = (now - d.lastSeenMs) / 1000;
    char row[224];
    uint8_t pct = rssiToPercent(d.rssi);
    // świeży odczyt (do 6 s) podświetlony, żeby było widać kliknięcie
    snprintf(row, sizeof(row),
             "<small>zasięg <b%s>%u %% - %s</b> (%d dBm), odebrano %lu, <span%s>%lu s temu</span>"
             "</small>",
             pct < 20 ? " class=\"weak\"" : "", pct, rangeName(pct), d.rssi,
             static_cast<unsigned long>(d.count),
             ago <= 6 ? " class=\"on\"" : "",
             static_cast<unsigned long>(ago));
    sender->send(row);
  }

  // Nagłówek zwijanej grupy; id zapamiętuje przeglądarka
  void openGroup(Supla::WebSender *sender, char list, const BandGroup &g,
                 int n) {
    char buf[160];
    snprintf(buf, sizeof(buf),
             "<details open data-g=\"rf%c%u\"><summary>%s: %d</summary>",
             list, g.band, g.title, n);
    sender->send(buf);
  }

  void sendAdded(Supla::WebSender *sender) {
    int n = rfDevices.deviceCount();
    if (n == 0) {
      sender->send(
          "<p>Brak. Dodaj urządzenie z listy poniżej - bramka utworzy dla "
          "niego kanały w Supli.</p>");
      return;
    }
    if (rfDevices.listRestored()) {
      sender->send(
          "<p>Lista zniknęła z pamięci i została odtworzona z kopii "
          "zapasowej. Numery kanałów są te same.</p>");
    }
    if (rfDevices.troubleCount() > 0) {
      char t[128];
      snprintf(t, sizeof(t),
               "<p><b>Do sprawdzenia: %d.</b> Szukaj kafelków z czerwoną "
               "ramką.</p>",
               rfDevices.troubleCount());
      sender->send(t);
    }
    for (const auto &g : GROUPS) {
      int inGroup = 0;
      for (int i = 0; i < n; i++) {
        if (groupBand(rfDevices.device(i).band) == g.band) inGroup++;
      }
      if (inGroup == 0) continue;
      openGroup(sender, 'a', g, inGroup);
      sender->send("<div class=\"rfg\">");
      for (int i = 0; i < n; i++) {
        if (groupBand(rfDevices.device(i).band) == g.band) {
          sendTile(sender, i);
        }
      }
      sender->send("</div>");
      sender->send("</details>");
    }
    char buf[176];
    snprintf(buf, sizeof(buf),
             "<p>Wolnych kanałów: %d. Po usunięciu tutaj skasuj też "
             "kanały w Supla Cloud. Usunięte w Supla Cloud znikają też "
             "stąd.</p>",
             rfDevices.freeChannels());
    sender->send(buf);
    sendVirtualForm(sender);
  }

  void sendVirtualForm(Supla::WebSender *sender) {
    int meters = 0;
    int virtuals = 0;
    for (int i = 0; i < rfDevices.deviceCount(); i++) {
      if (rfDevices.waterChannel(i) >= 0) meters++;
      if (isVirtual(rfDevices.device(i))) virtuals++;
    }
    if (meters == 0) return;
    sender->send(
        "<details data-g=\"rfvm\"><summary>Dodaj licznik wirtualny</summary>"
        "<p>Odejmuje jedne liczniki od drugich, na przykład dom = główny - "
        "ogród. Gdy któryś milczy, wynik stoi, a zaległe zużycie dolicza się "
        "po jego powrocie. Wymieniony licznik podmień przyciskiem Zamień, "
        "wtedy wynik idzie dalej od tej samej wartości.</p>");
    if (meters < 2) {
      sender->send(
          "<p><b>Najpierw dodaj drugi licznik wody.</b></p></details>");
      return;
    }
    if (virtuals >= RF_VIRT_MAX) {
      sender->send("<p><b>Więcej już się nie zmieści.</b></p></details>");
      return;
    }
    char buf[128];
    snprintf(buf, sizeof(buf),
             "<div class=\"rfd\"><div><input id=\"vmn\" maxlength=\"%d\" "
             "placeholder=\"nazwa, np. Dom\">",
             RF_NAME_MAX);
    sender->send(buf);
    int lists = meters < kVirtSources ? meters : kVirtSources;
    for (int k = 0; k < lists; k++) {
      snprintf(buf, sizeof(buf),
               "<br><select id=\"vm%d\"><option value=\"\">%s</option>", k,
               k == 0   ? "od którego odjąć..."
               : k == 1 ? "co odjąć..."
                        : "co jeszcze odjąć (można pominąć)");
      sender->send(buf);
      for (int i = 0; i < rfDevices.deviceCount(); i++) {
        int ch = rfDevices.waterChannel(i);
        if (ch < 0) continue;
        snprintf(buf, sizeof(buf), "<option value=\"%d\">", ch);
        sender->send(buf);
        const DeviceRec &d = rfDevices.device(i);
        sender->sendSafe(d.name[0] ? d.name : d.key);
        sender->send("</option>");
      }
      sender->send("</select>");
    }
    sender->send(
        "<br><input id=\"vms\" inputmode=\"decimal\" "
        "placeholder=\"stan początkowy w m³ (0)\"></div>");
    sendButton(sender, "rf_vm", "Utwórz", "rf_vm", 0);
    sender->send("</div></details>");
  }

  static void agoText(uint32_t s, char *buf, size_t size) {
    unsigned long v = s;
    if (v < 60) {
      snprintf(buf, size, "%lu s temu", v);
    } else if (v < 3600) {
      snprintf(buf, size, "%lu min temu", v / 60);
    } else {
      snprintf(buf, size, "%lu godz. temu", v / 3600);
    }
  }

  void sendBar(Supla::WebSender *sender, const char *cls, int pct) {
    char buf[80];
    snprintf(buf, sizeof(buf),
             "<div class=\"bar\"><i class=\"%s\" style=\"width:%d%%\"></i></div>",
             cls, pct < 4 ? 4 : pct);
    sender->send(buf);
  }

  void sendTile(Supla::WebSender *sender, int i, bool readOnly = false) {
    const DeviceRec &d = rfDevices.device(i);
    DeviceView v = rfDevices.view(i);
    char buf[192];
    char ago[32];
    const bool badKey = meterKeyFails(d.key);
    sender->send(v.silent || v.batteryLow || badKey
                     ? "<div class=\"rft warn\">"
                     : "<div class=\"rft\">");
    sender->send("<div class=\"nm\">");
    sender->sendSafe(d.name[0] ? d.name : d.key);
    sender->send("</div>");

    // Duży odczyt; przy pilocie ostatnia akcja
    char head[48];
    char rest[128];
    splitSummary(v.summary, head, sizeof(head), rest, sizeof(rest));
    uint32_t actAgo = 0;
    int act = rfDevices.lastAction(i, &actAgo);
    const bool sender433 = isTx(d);
    if (sender433) strlcpy(head, "nadajnik", sizeof(head));
    if (act) {
      strlcpy(head, act == Supla::ON_HOLD ? "przytrzymanie" : clickName(act),
              sizeof(head));
    }
    snprintf(buf, sizeof(buf), "<div class=\"val%s\">",
             sender433                  ? ""
             : !v.heard || !v.fresh     ? " old"
             : act && actAgo <= 6       ? " hot"
                                        : "");
    sender->send(buf);
    sender->sendSafe(v.heard || sender433 ? head : "–");
    sender->send("</div>");
    if (rest[0]) {
      sender->send("<small>");
      sender->sendSafe(rest);
      sender->send("</small>");
    }
    if (badKey) {
      sender->send("<small class=\"msg\">Klucz licznika nie pasuje. Nowy "
                   "wpisz w \"Wykryte w pobliżu\".</small>");
    }
    if (v.silent) {
      snprintf(buf, sizeof(buf),
               "<small class=\"msg\">Milczy ponad %d godz.</small>",
               silentHours());
      sender->send(buf);
    }

    if (v.heard) {
      agoText(v.agoS, ago, sizeof(ago));
      snprintf(buf, sizeof(buf), "<small>ostatnio: %s</small>", ago);
      if (v.frames || !isVirtual(d)) sender->send(buf);
      if (!isVirtual(d)) {
        uint8_t pct = rssiToPercent(v.rssi);
        snprintf(buf, sizeof(buf), "<small>zasięg: %u %%, %s</small>", pct,
                 rangeName(pct));
        sender->send(buf);
        sendBar(sender, rangeClass(pct), pct);
      }
    } else if (sender433) {
      sender->send("<small>nadaje kod pilota na 433 MHz</small>");
      if (!readOnly) sendButton(sender, "rf_send", "Nadaj teraz", d.key, i);
    } else {
      sender->send("<small>brak odczytu od uruchomienia</small>");
    }
    if (isVirtual(d)) {
      VirtKey k = parseVirtKey(d.key);
      sender->send("<small>");
      for (int s = 0; s < k.n; s++) {
        int src = rfDevices.findChannel(k.ch[s]);
        if (s) sender->send(" − ");
        sender->sendSafe(src >= 0 ? rfDevices.device(src).name : "?");
      }
      sender->send("</small>");
      rfDevices.virtualNote(i, buf, sizeof(buf));
      if (buf[0]) {
        sender->send("<small class=\"msg\">");
        sender->sendSafe(buf);
        sender->send("</small>");
      }
    }
    if (v.batteryOk >= 0) {
      if (v.batteryPct >= 0) {
        snprintf(buf, sizeof(buf), "<small%s>bateria: %d %%</small>",
                 v.batteryLow ? " class=\"msg\"" : "", v.batteryPct);
        sender->send(buf);
        sendBar(sender, batteryClass(v.batteryPct), v.batteryPct);
      } else {
        sender->send(v.batteryLow
                         ? "<small class=\"msg\">bateria: słaba</small>"
                         : "<small>bateria: dobra</small>");
      }
    }

    if (readOnly) {
      sender->send("</div>");
      return;
    }

    // Rzeczy potrzebne rzadko; stan zwinięcia pamięta przeglądarka
    sender->send("<details data-g=\"rft");
    sender->sendSafe(d.key);
    sender->send("\"><summary>Szczegóły i zmiana nazwy</summary><code>");
    sender->sendSafe(d.key);
    sender->send("</code><small>");
    for (int c = 0; c < d.nch; c++) {
      snprintf(buf, sizeof(buf), "%s%s (kanał %d)", c ? ", " : "",
               chKindName(static_cast<ChKind>(d.ch[c].kind)),
               d.ch[c].number);
      sender->send(buf);
    }
    snprintf(buf, sizeof(buf), "</small><small>%d dBm, odebrano %lu</small>",
             v.rssi, static_cast<unsigned long>(v.frames));
    sender->send(v.heard ? buf : "</small>");
    snprintf(buf, sizeof(buf), "<div class=\"ren\"><input id=\"rfm%d\" maxlength=\"%d\" value=\"",
             i, RF_NAME_MAX);
    sender->send(buf);
    sender->sendSafe(d.name);
    sender->send("\" data-v=\"");
    sender->sendSafe(d.name);
    sender->send("\">");
    sendButton(sender, "rf_ren", "Zmień nazwę", d.key, i);
    sender->send("</div><div class=\"act\">");
    if (!isTx(d) && !isVirtual(d)) {
      sender->send("<a href=\"/zasieg?k=");
      sendUrlPart(sender, d.key);
      sender->send("\">Ustaw antenę</a>");
    }
    char txKey[RF_KEY_MAX + 1];
    if (txKeyFor(d.key, txKey, sizeof(txKey))) {
      sendButton(sender, "rf_tx", "Zrób nadajnik", d.key, i);
    }
    sendButton(sender, "rf_del", "Usuń", d.key, i);
    sender->send("</div></details></div>");
  }

  void sendDiscovered(Supla::WebSender *sender) {
    uint32_t now = millis();
    for (const auto &g : GROUPS) {
      int inGroup = 0;
      for (int i = 0; i < rfDevices.discoveredCount(); i++) {
        if (isNew(i, g)) inGroup++;
      }
      MeterIssue issues[6];
      int bad = g.band == 868 ? meterIssues(issues, 6) : 0;
      inGroup += bad;
      openGroup(sender, 'n', g, inGroup);
      for (int k = 0; k < bad; k++) sendMeterIssue(sender, issues[k], k);
      uint32_t leftS = autoAddLeftS(g.band);
      if (leftS) {
        char a[128];
        snprintf(a, sizeof(a),
                 "<p><b>Auto dodawanie włączone</b>, wyłączy się za %lu min "
                 "%lu s.</p>",
                 static_cast<unsigned long>(leftS / 60),
                 static_cast<unsigned long>(leftS % 60));
        sender->send(a);
      }
      if (inGroup == 0) {
        sender->send("<p>");
        sender->send(g.hint);
        sender->send("</p>");
      }
      for (int i = 0; i < rfDevices.discoveredCount(); i++) {
        if (isNew(i, g)) sendDiscoveredRow(sender, i, now);
      }
      sender->send("</details>");
    }
    sender->send(
        "<p>Lista odświeża się sama. Obcych urządzeń (np. czujników opon "
        "przejeżdżających aut) nie dodawaj. Swoje rozpoznasz po odczycie albo "
        "naciskając pilota.</p><p>Czujnik po wymianie baterii bywa widoczny "
        "jako nowy. Wtedy wybierz stary z listy i kliknij Zamień: nazwa, "
        "kanały i historia w Supli zostaną.</p>");
  }

  // Słyszane w ostatnich RF_NEARBY_MIN minutach. Bez zegara nie ma listy
  // "Kiedyś widziane", więc wtedy nic stąd nie znika.
  static bool nearby(const DiscoveredDevice &d) {
    return d.count > 0 && (!seenClock() || millis() - d.lastSeenMs <=
                                               RF_NEARBY_MIN * 60000UL);
  }

  static bool shownAsSeen(const SeenRec &r) {
    const DiscoveredDevice *d = rfDevices.findDiscovered(r.key);
    return !(d && nearby(*d)) && rfDevices.findDevice(r.key) < 0 &&
           !blockList.contains(r.key);
  }

  static void dateText(uint32_t epoch, char *buf, size_t size) {
    time_t t = epoch;
    struct tm tm;
    buf[0] = '\0';
    if (localtime_r(&t, &tm)) strftime(buf, size, "%d.%m.%Y %H:%M", &tm);
  }

  void sendSeen(Supla::WebSender *sender) {
    int n = 0;
    for (int i = 0; i < seenList.size(); i++) n += shownAsSeen(seenList.at(i));
    if (n == 0) {
      sender->send(
          "<div class=\"box\"><h3>Kiedyś widziane</h3><p>Pusto. Trafiają tu "
          "niedodane urządzenia, których od pół godziny nie słychać.</p>"
          "</div>");
      return;
    }
    char buf[288];
    snprintf(buf, sizeof(buf),
             "<div class=\"box\"><h3>Kiedyś widziane</h3><details "
             "data-g=\"rfsee\"><summary>Niedodane urządzenia: %d</summary>",
             n);
    sender->send(buf);
    int i = -1;
    for (int left = seenList.size(); left > 0; left--) {
      i = seenList.next(i);
      if (i < 0) break;
      const SeenRec r = seenList.at(i);
      if (!shownAsSeen(r)) continue;
      char last[24], first[24];
      dateText(r.last, last, sizeof(last));
      dateText(r.first, first, sizeof(first));
      sender->send("<div class=\"rfd\"><div><b>");
      sender->send(last);
      sender->send("</b> ");
      sender->sendSafe(r.label);
      sender->send("<br><code>");
      sender->sendSafe(r.key);
      sender->send("</code><br>");
      sender->sendSafe(r.summary);
      uint8_t pct = rssiToPercent(r.rssi);
      snprintf(buf, sizeof(buf),
               "<small>pierwszy raz %s, odebrano %lu, zasięg %u %% - %s"
               "</small></div>",
               first, static_cast<unsigned long>(r.frames), pct,
               rangeName(pct));
      sender->send(buf);
      sendButton(sender, "rf_block", "Blokuj", r.key, i);
      sender->send("</div>");
    }
    snprintf(buf, sizeof(buf),
             "<p>Ostatnie %d urządzeń, od najnowszych. Gdy któreś znów nada, "
             "wróci do \"Wykryte w pobliżu\" i tam je dodasz. "
             "Ile ma ich być, ustawisz w \"Konfiguracji bramki\".</p>"
             "</details></div>",
             seenLimit());
    sender->send(buf);
  }

  // Domyślnie zwinięta, bo zagląda się tu rzadko
  void sendBlocked(Supla::WebSender *sender) {
    int n = blockList.size();
    if (n == 0) {
      sender->send(
          "<div class=\"box\"><h3>Czarna lista</h3><p>Pusta. Trafiają tu "
          "urządzenia usunięte i zablokowane przyciskiem Blokuj.</p></div>");
      return;
    }
    char buf[160];
    snprintf(buf, sizeof(buf),
             "<div class=\"box\"><h3>Czarna lista</h3><details "
             "data-g=\"rfblk\"><summary>Zablokowane: %d z %d</summary>",
             n, RF_BLOCK_MAX);
    sender->send(buf);
    for (int i = 0; i < n; i++) {
      const BlockRec &b = blockList.at(i);
      sender->send("<div class=\"rfd\"><div><b>");
      sender->sendSafe(b.name[0] ? b.name : b.key);
      sender->send("</b><br><code>");
      sender->sendSafe(b.key);
      sender->send("</code></div>");
      sendButton(sender, "rf_unblock", "Przywróć", b.key, i);
      sender->send("</div>");
    }
    sender->send(
        "<p>Tych urządzeń bramka nie pokazuje w \"Wykryte w pobliżu\" i nie "
        "dodaje sama. Po przywróceniu pojawią się tam przy następnym "
        "odczycie.</p></details></div>");
  }

  // Lista dodanych urządzeń, których miejsce może zająć to nowe
  bool sendReplaceList(Supla::WebSender *sender, const DiscoveredDevice &d,
                       int row) {
    char buf[96];
    bool any = false;
    for (int i = 0; i < rfDevices.deviceCount(); i++) {
      if (!rfDevices.canReplace(i, d)) continue;
      if (!any) {
        snprintf(buf, sizeof(buf),
                 "<select id=\"rfs%d\"><option value=\"\">zamień z...</option>",
                 row);
        sender->send(buf);
        any = true;
      }
      const DeviceRec &r = rfDevices.device(i);
      DeviceView v = rfDevices.view(i);
      sender->send("<option value=\"");
      sender->sendSafe(r.key);
      sender->send("\">");
      sender->sendSafe(r.name[0] ? r.name : r.key);
      if (!v.heard) {
        sender->send(" (nie słychać)");
      } else {
        char ago[32];
        agoText(v.agoS, ago, sizeof(ago));
        snprintf(buf, sizeof(buf), " (%s)", ago);
        sender->send(buf);
      }
      sender->send("</option>");
    }
    if (any) sender->send("</select>");
    return any;
  }

  // Słyszane, jeszcze niedodane i z tej grupy
  bool isNew(int i, const BandGroup &g) {
    const DiscoveredDevice *d = rfDevices.discovered(i);
    return d && nearby(*d) && groupBand(d->band) == g.band &&
           rfDevices.findDevice(d->key) < 0;
  }

  // Licznik, którego klucz nie pasuje, z polem na nowy klucz
  void sendMeterIssue(Supla::WebSender *sender, const MeterIssue &m, int row) {
    char buf[320];
    int i = rfDevices.findDevice(m.key);
    sender->send("<div class=\"rfd\"><div><code>");
    sender->send(m.key);
    sender->send("</code> ");
    sender->sendSafe(i >= 0 ? rfDevices.device(i).name : "Licznik wody Apator");
    uint8_t pct = rssiToPercent(m.rssi);
    snprintf(buf, sizeof(buf),
             "<br><b class=\"weak\">%s</b><small>zasięg %u %% - %s, %lu s temu"
             "</small><input id=\"wmk%d\" maxlength=\"60\" "
             "autocomplete=\"off\" spellcheck=\"false\" style=\"max-width:360px\" "
             "placeholder=\"klucz AES, 32 znaki\">",
             m.custom ? "Wpisany klucz już nie pasuje"
                      : "Klucz fabryczny nie pasuje",
             pct, rangeName(pct), static_cast<unsigned long>(m.agoS), row);
    sender->send(buf);
    sender->send("<small class=\"wm\">Klucz ma właściciel licznika, zwykle "
                 "wodociągi.</small></div><span class=\"rfb\">");
    snprintf(buf, sizeof(buf),
             "<button type=\"button\" data-e=\"wmk%d\" data-k=\"%s\" "
             "onclick=\"wmKey(this,0)\">Zapisz klucz</button>",
             row, m.key);
    sender->send(buf);
    if (m.custom) {
      snprintf(buf, sizeof(buf),
               "<button type=\"button\" data-e=\"wmk%d\" data-k=\"%s\" "
               "onclick=\"wmKey(this,1)\">Fabryczny</button>",
               row, m.key);
      sender->send(buf);
    }
    if (i < 0) sendButton(sender, "rf_block", "Blokuj", m.key, row);
    sender->send("</span></div>");
  }

  void sendDiscoveredRow(Supla::WebSender *sender, int i, uint32_t now) {
    const DiscoveredDevice *d = rfDevices.discovered(i);
    char buf[128];
    sender->send("<div class=\"rfd\"><div><code>");
    sender->sendSafe(d->key);
    sender->send("</code> ");
    sender->sendSafe(d->label);
    sender->send("<br>");
    sender->sendSafe(d->summary);
    sendRadio(sender, *d, now);
    snprintf(buf, sizeof(buf),
             "<input id=\"rfn%d\" maxlength=\"%d\" placeholder=\"nazwa\">"
             "",
             i, RF_NAME_MAX);
    sender->send(buf);
    bool swap = sendReplaceList(sender, *d, i);
    sender->send("</div><span class=\"rfb\">");
    sendButton(sender, "rf_add", "Dodaj", d->key, i);
    if (swap) sendButton(sender, "rf_rep", "Zamień", d->key, i);
    char txKey[RF_KEY_MAX + 1];
    if (txKeyFor(d->key, txKey, sizeof(txKey))) {
      sendButton(sender, "rf_tx", "Nadajnik", d->key, i);
    }
    sendButton(sender, "rf_block", "Blokuj", d->key, i);
    sender->send("</span>");
    sender->send("</div>");
  }

  char add[RF_KEY_MAX + 1] = {};
  char name[RF_NAME_MAX + 1] = {};
  char del[RF_KEY_MAX + 1] = {};
  char block[RF_KEY_MAX + 1] = {};
  char unblock[RF_KEY_MAX + 1] = {};
  char rename[RF_KEY_MAX + 1] = {};
  char replace[RF_KEY_MAX + 1] = {};
  char old[RF_KEY_MAX + 1] = {};
  char tx[RF_KEY_MAX + 1] = {};
  char txNow[RF_KEY_MAX + 1] = {};
  char virt[64] = {};
};

}  // namespace

uint8_t rssiToPercent(int rssi) {
  if (rssi >= -40) return 100;
  if (rssi <= -100) return 0;
  return static_cast<uint8_t>((rssi + 100) * 100 / 60);
}

const char *rangeName(uint8_t percent) {
  if (percent >= 60) return "bardzo dobry";
  if (percent >= 40) return "dobry";
  if (percent >= 20) return "średni";
  return "słaby";
}

const char *chKindName(ChKind k) {
  int gp = gpIndex(k);
  if (gp >= 0) return GP_FIELDS[gp].label;
  switch (k) {
    case ChKind::TempHumi: return "temperatura i wilgotność";
    case ChKind::Temp: return "temperatura";
    case ChKind::Humi: return "wilgotność";
    case ChKind::Pressure: return "ciśnienie";
    case ChKind::Wind: return "wiatr";
    case ChKind::Rain: return "opad";
    case ChKind::Water: return "licznik wody";
    case ChKind::Heat: return "licznik ciepła";
    case ChKind::Contact: return "czujnik stanu";
    case ChKind::Button: return "przycisk";
    case ChKind::Lux: return "światło";
    case ChKind::Uv: return "UV";
    case ChKind::Moisture: return "wilgotność gleby";
    case ChKind::Motion: return "ruch";
    case ChKind::Presence: return "obecność";
    case ChKind::Tx: return "nadajnik 433";
    default: return "?";
  }
}

void RfButtonSource::fire(int event) {
  runAction(event);
}

// ---------------------------------------------------------------------------
// Plik z listą urządzeń

bool RfDevices::allocLists() {
  if (recs && live) return true;
  auto get = [](size_t size) {
    void *p = heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_calloc(1, size, MALLOC_CAP_8BIT);
  };
  void *r = get(RF_DEV_MAX * sizeof(DeviceRec));
  void *l = get(RF_DEV_MAX * sizeof(Live));
  if (!r || !l) {
    heap_caps_free(r);
    heap_caps_free(l);
    SUPLA_LOG_ERROR("RF: no memory for device list");
    return false;
  }
  recs = static_cast<DeviceRec *>(r);
  live = static_cast<Live *>(l);
  for (int i = 0; i < RF_DEV_MAX; i++) {
    new (&recs[i]) DeviceRec();
    new (&live[i]) Live();
  }
  return true;
}

void RfDevices::load() {
  count = 0;
  nextNumber = 0;
  if (!allocLists()) return;
  // LittleFS montuje też Supla (ta sama partycja), tu potrzebny wcześniej
  if (!LittleFS.begin(false)) {
    SUPLA_LOG_WARNING("RF: LittleFS not mounted");
  }
  std::unique_ptr<uint8_t[]> file(new uint8_t[kImageMax]);
  std::unique_ptr<uint8_t[]> backup(new uint8_t[kImageMax]);
  size_t fileLen = readListFile(kFile, file.get(), kImageMax);
  size_t backupLen = readListBackup(kBackupKey, backup.get(), kImageMax);
  const uint16_t rs = sizeof(DeviceRec);
  bool fileOk = listComplete(file.get(), fileLen, rs, RF_DEV_MAX);
  bool backupOk = listComplete(backup.get(), backupLen, rs, RF_DEV_MAX);
  ListSource src =
      pickList(fileOk, backupOk,
               listRecords(file.get(), fileLen, rs, RF_DEV_MAX) >= 0);

  if (src == ListSource::None) {
    SUPLA_LOG_INFO("RF: no device list yet (file %u B, backup %u B)",
                   static_cast<unsigned>(fileLen),
                   static_cast<unsigned>(backupLen));
    return;
  }
  bool useBackup = src == ListSource::Backup;
  const uint8_t *img = useBackup ? backup.get() : file.get();
  size_t len = useBackup ? backupLen : fileLen;
  ListHeader h;
  memcpy(&h, img, sizeof(h));
  count = listRecords(img, len, rs, RF_DEV_MAX);
  nextNumber = h.nextNumber;
  for (int i = 0; i < count; i++) {
    DeviceRec &r = recs[i];
    memcpy(&r, img + sizeof(h) + i * rs, rs);
    r.key[RF_KEY_MAX] = '\0';
    r.name[RF_NAME_MAX] = '\0';
    if (r.nch > RF_DEV_MAX_CH) r.nch = RF_DEV_MAX_CH;
  }

  if (useBackup) {
    restored = true;
    SUPLA_LOG_WARNING("RF: list file lost (%u B), restored from backup",
                      static_cast<unsigned>(fileLen));
    writeListFile(kFile, img, len);
  } else if (src == ListSource::DamagedFile) {
    SUPLA_LOG_ERROR("RF: device list damaged, read %d devices", count);
  } else if (backupLen != len || memcmp(backup.get(), img, len) != 0) {
    if (writeListBackup(kBackupKey, img, len)) SUPLA_LOG_INFO("RF: list backup written");
  } else {
    SUPLA_LOG_INFO("RF: list backup OK");
  }
}

bool RfDevices::save() {
  if (frozen) return false;
  size_t len = sizeof(ListHeader) + count * sizeof(DeviceRec);
  std::unique_ptr<uint8_t[]> img(new uint8_t[len]);
  ListHeader h = {kListMagic, sizeof(DeviceRec), static_cast<uint8_t>(count),
                  nextNumber};
  memcpy(img.get(), &h, sizeof(h));
  memcpy(img.get() + sizeof(h), recs, count * sizeof(DeviceRec));
  // Najpierw plik: przy starcie to on ma pierwszeństwo przed kopią
  if (!writeListFile(kFile, img.get(), len)) return false;
  writeListBackup(kBackupKey, img.get(), len);
  return true;
}

// ---------------------------------------------------------------------------
// Kanały Supli

void RfDevices::createChannels() {
  load();
  blockList.load();
  seenList.load();
  virtualMeters.load();
  // Kanały w PSRAM, żeby nie zabierały zwykłej pamięci RAM
  const uint32_t ram = MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL;
  size_t before = heap_caps_get_free_size(ram);
  heap_caps_malloc_extmem_enable(0);
  if (!syncSkipped(RF_CH_ALARM)) {
    auto alarmSensor = new Supla::Sensor::VirtualBinary();
    auto ach = alarmSensor->getChannel();
    if (!ach->setChannelNumber(RF_CH_ALARM)) {
      SUPLA_LOG_ERROR("RF: cannot set channel number %d", RF_CH_ALARM);
    }
    ach->setDefaultFunction(SUPLA_CHANNELFNC_ALARMARMAMENTSENSOR);
    ach->setFlag(SUPLA_CHANNEL_FLAG_ALWAYS_ALLOW_CHANNEL_DELETION);
    alarmSensor->setInitialCaption("Alarm czujników");
    alarm = alarmSensor;
  }
  int channels = 0;
  for (int i = 0; i < count; i++) {
    createElements(i);
    channels += recs[i].nch;
  }
  heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL);
  size_t after = heap_caps_get_free_size(ram);
  size_t used = before > after ? before - after : 0;
  if (channels > 0 && used / channels > ramPerChannel) {
    ramPerChannel = used / channels;
  }
  SUPLA_LOG_INFO("RF: %d devices loaded, next channel %d", count, nextNumber);
  SUPLA_LOG_INFO("RF: %d channels took %u B of RAM", channels,
                 static_cast<unsigned>(used));
}

void RfDevices::createElements(int i) {
  const DeviceRec &d = recs[i];
  Live &l = live[i];
  for (int c = 0; c < d.nch; c++) {
    ChKind kind = static_cast<ChKind>(d.ch[c].kind);
    Supla::Element *el = nullptr;
    if (syncSkipped(d.ch[c].number)) continue;
    switch (kind) {
      case ChKind::TempHumi:
        el = new Supla::Sensor::VirtualThermHygroMeter();
        break;
      case ChKind::Temp:
        el = new Supla::Sensor::VirtualThermometer();
        break;
      case ChKind::Humi:
        el = new Supla::Sensor::VirtualHygroMeter();
        break;
      case ChKind::Pressure:
        el = new VPressure();
        break;
      case ChKind::Wind:
        el = new VWind();
        break;
      case ChKind::Rain:
        el = new VRain();
        break;
      case ChKind::Water:
      case ChKind::Heat: {
        auto ic = new Supla::Sensor::VirtualImpulseCounter();
        // licznik w litrach / Wh, 1000 na m³ / kWh
        ic->setDefaultImpulsesPerUnit(1000);
        ic->getChannel()->setDefaultFunction(
            kind == ChKind::Water ? SUPLA_CHANNELFNC_IC_WATER_METER
                                  : SUPLA_CHANNELFNC_IC_HEAT_METER);
        // Do pierwszego odczytu kanał jest offline, żeby Supla nie
        // dostała po restarcie stanu 0
        ic->getChannel()->setStateOffline();
        el = ic;
        break;
      }
      case ChKind::Presence:
        el = new Supla::Sensor::VirtualBinary();
        // Po restarcie nie wiadomo, czy lokalizator jest: kanał czeka offline
        // na pierwszy sygnał albo upływ RF_PRESENCE_MIN. Dzięki temu restart
        // nie udaje wyjścia z domu.
        el->getChannel()->setStateOffline();
        break;
      case ChKind::Tx:
        el = new TxButton(d.key);
        break;
      case ChKind::Contact:
      case ChKind::Motion:
        el = new Supla::Sensor::VirtualBinary();
        break;
      case ChKind::Button: {
        auto at = new Supla::Control::ActionTrigger();
        if (!l.button) {
          l.button = new RfButtonSource();
        }
        // Wciśnięcia 1x-5x i przytrzymanie - w Supla Cloud widać wszystkie
        l.button->addAction(Supla::SEND_AT_SHORT_PRESS_x1, at,
                            Supla::ON_CLICK_1);
        l.button->addAction(Supla::SEND_AT_SHORT_PRESS_x2, at,
                            Supla::ON_CLICK_2);
        l.button->addAction(Supla::SEND_AT_SHORT_PRESS_x3, at,
                            Supla::ON_CLICK_3);
        l.button->addAction(Supla::SEND_AT_SHORT_PRESS_x4, at,
                            Supla::ON_CLICK_4);
        l.button->addAction(Supla::SEND_AT_SHORT_PRESS_x5, at,
                            Supla::ON_CLICK_5);
        l.button->addAction(Supla::SEND_AT_HOLD, at, Supla::ON_HOLD);
        el = at;
        break;
      }
      case ChKind::Lux:
      case ChKind::Uv:
      case ChKind::Moisture: {
        auto gpm = new Supla::Sensor::GeneralPurposeMeasurement();
        if (kind == ChKind::Lux) {
          gpm->setDefaultUnitAfterValue("lx");
          gpm->setDefaultValuePrecision(0);
        } else if (kind == ChKind::Moisture) {
          gpm->setDefaultUnitAfterValue("%");
          gpm->setDefaultValuePrecision(0);
        } else {
          gpm->setDefaultValuePrecision(1);
        }
        gpm->setValue(NAN);
        el = gpm;
        break;
      }
      default: {
        int gp = gpIndex(kind);
        if (gp < 0) break;
        const GpField &f = GP_FIELDS[gp];
        if (f.isTemp) {
          el = new Supla::Sensor::VirtualThermometer();
          break;
        }
        auto gpm = new Supla::Sensor::GeneralPurposeMeasurement();
        if (f.unit[0]) gpm->setDefaultUnitAfterValue(f.unit);
        gpm->setDefaultValuePrecision(f.precision);
        gpm->setValue(NAN);
        el = gpm;
        break;
      }
    }
    if (!el) {
      continue;
    }
    l.el[c] = el;
    auto ch = el->getChannel();
    if (!ch->setChannelNumber(d.ch[c].number)) {
      SUPLA_LOG_ERROR("RF: cannot set channel number %d", d.ch[c].number);
    }
    ch->setSubDeviceId(radioGroupId(d.band));
    ch->setFlag(SUPLA_CHANNEL_FLAG_ALWAYS_ALLOW_CHANNEL_DELETION);
    char caption[RF_NAME_MAX + 40];
    const char *base = d.name[0] ? d.name : d.key;
    if (d.nch > 1) {
      snprintf(caption, sizeof(caption), "%s - %s", base, chKindName(kind));
    } else {
      snprintf(caption, sizeof(caption), "%s", base);
    }
    el->setInitialCaption(caption);
  }
}

void RfDevices::apply(int i, const RfEvent &ev) {
  const DeviceRec &d = recs[i];
  Live &l = live[i];
  uint32_t now = millis();

  for (int c = 0; c < d.nch; c++) {
    Supla::Element *el = l.el[c];
    if (!el) continue;
    switch (static_cast<ChKind>(d.ch[c].kind)) {
      case ChKind::TempHumi: {
        auto s = static_cast<Supla::Sensor::VirtualThermHygroMeter *>(el);
        if (ev.caps & CAP_TEMP) s->setTemp(ev.temperature);
        if (ev.caps & CAP_HUMI) s->setHumi(ev.humidity);
        break;
      }
      case ChKind::Temp:
        if (ev.caps & CAP_TEMP) {
          static_cast<Supla::Sensor::VirtualThermometer *>(el)->setValue(
              ev.temperature);
        }
        break;
      case ChKind::Humi:
        if (ev.caps & CAP_HUMI) {
          static_cast<Supla::Sensor::VirtualHygroMeter *>(el)->setValue(
              ev.humidity);
        }
        break;
      case ChKind::Pressure:
        if (ev.caps & CAP_PRESSURE) static_cast<VPressure *>(el)->set(ev.pressure);
        break;
      case ChKind::Wind:
        if (ev.caps & CAP_WIND) static_cast<VWind *>(el)->set(ev.wind);
        break;
      case ChKind::Rain:
        if (ev.caps & CAP_RAIN) static_cast<VRain *>(el)->set(ev.rain);
        break;
      case ChKind::Water:
        if (ev.caps & CAP_WATER) {
          int64_t litres = llround(ev.water * 1000.0);
          static_cast<Supla::Sensor::VirtualImpulseCounter *>(el)->setCounter(
              static_cast<uint64_t>(litres));
          el->getChannel()->setStateOnline();
          virtualFeed(d.ch[c].number, litres);
        }
        break;
      case ChKind::Heat:
        if (ev.caps & CAP_HEAT) {
          static_cast<Supla::Sensor::VirtualImpulseCounter *>(el)->setCounter(
              static_cast<uint64_t>(llround(ev.heat * 1000.0)));
          el->getChannel()->setStateOnline();
        }
        break;
      case ChKind::Contact:
        if (ev.caps & CAP_CONTACT) {
          auto b = static_cast<Supla::Sensor::VirtualBinary *>(el);
          if (ev.contact) {
            b->set();
          } else {
            b->clear();
          }
        }
        break;
      case ChKind::Lux:
      case ChKind::Uv:
      case ChKind::Moisture: {
        auto kind = static_cast<ChKind>(d.ch[c].kind);
        auto g = static_cast<Supla::Sensor::GeneralPurposeMeasurement *>(el);
        if (kind == ChKind::Lux && (ev.caps & CAP_LUX)) g->setValue(ev.lux);
        if (kind == ChKind::Uv && (ev.caps & CAP_UV)) g->setValue(ev.uv);
        if (kind == ChKind::Moisture && (ev.caps & CAP_MOISTURE)) {
          g->setValue(ev.moisture);
        }
        break;
      }
      case ChKind::Presence:
        static_cast<Supla::Sensor::VirtualBinary *>(el)->set();
        el->getChannel()->setStateOnline();
        l.presenceKnown = l.present = true;
        break;
      case ChKind::Motion:
        if (ev.caps & CAP_MOTION) {
          auto b = static_cast<Supla::Sensor::VirtualBinary *>(el);
          if (ev.motion) {
            b->set();
          } else {
            b->clear();
          }
        }
        break;
      default: {
        int gp = gpIndex(static_cast<ChKind>(d.ch[c].kind));
        if (gp < 0 || !(ev.gpMask >> gp & 1)) break;
        if (GP_FIELDS[gp].isTemp) {
          static_cast<Supla::Sensor::VirtualThermometer *>(el)->setValue(
              ev.gp[gp]);
        } else {
          static_cast<Supla::Sensor::GeneralPurposeMeasurement *>(el)
              ->setValue(ev.gp[gp]);
        }
        break;
      }
    }
    auto ch = el->getChannel();
    ch->setBridgeSignalStrength(rssiToPercent(ev.rssi));
    if (ev.batteryOk >= 0) {
      ch->setBatteryPowered(true);
      ch->setBatteryLevel(ev.batteryPct >= 0 ? ev.batteryPct
                          : ev.batteryOk   ? 100
                                           : 5);
    }
  }
  l.lastUpdateMs = now;
  l.hasData = true;
  l.heard = true;
  l.frames++;
  l.rssi = ev.rssi;
  if (ev.batteryOk >= 0) {
    l.batteryOk = ev.batteryOk;
    l.batteryPct = ev.batteryPct;
  }
  summarize(ev, l.summary, sizeof(l.summary), false);

  if ((ev.caps & CAP_BUTTON) && l.button && ev.press >= 0) {
    // Bluetooth: czujnik sam podaje liczbę kliknięć
    static const int kClicks[] = {0, Supla::ON_CLICK_1, Supla::ON_CLICK_2,
                                  Supla::ON_CLICK_3, Supla::ON_CLICK_4,
                                  Supla::ON_CLICK_5};
    int event = ev.press == 9 ? static_cast<int>(Supla::ON_HOLD)
                : ev.press <= 5 ? kClicks[ev.press]
                                : 0;
    if (event) {
      SUPLA_LOG_INFO("RF: BLE button '%s' press=%d", d.key, ev.press);
      if (event == Supla::ON_HOLD) {
        logEvent(LogLevel::Detail, "%s: przytrzymanie", d.name);
      } else {
        logEvent(LogLevel::Detail, "%s: wciśnięcie %dx", d.name, ev.press);
      }
      l.button->fire(event);
      l.lastEvent = event;
      l.lastEventMs = now;
    }
    return;
  }

  if ((ev.caps & CAP_BUTTON) && l.button) {
    // przerwa = czas od końca poprzedniego nadania do początku tego
    long pause = l.lastFrameMs
                     ? static_cast<long>(now - l.lastFrameMs) -
                           static_cast<long>(ev.durationMs)
                     : 100000L;
    if (pause < RF_BTN_MERGE_MS) {
      l.pressDurMs += ev.durationMs;  // ciąg dalszy tego samego naciśnięcia
    } else {
      l.pressDurMs = ev.durationMs;
      l.holdSent = false;
      if (l.clicks < 5) l.clicks++;
    }
    l.lastFrameMs = now;
    SUPLA_LOG_INFO("RF: btn '%s' dur=%lu pause=%ld press#%d", d.key,
                   static_cast<unsigned long>(ev.durationMs), pause,
                   l.clicks);
    if (!l.holdSent && l.pressDurMs >= RF_BTN_HOLD_MS) {
      l.holdSent = true;
      l.clicks = 0;
      SUPLA_LOG_INFO("RF: button '%s' hold", d.key);
      logEvent(LogLevel::Detail, "%s: przytrzymanie", d.name);
      l.button->fire(Supla::ON_HOLD);
      l.lastEvent = Supla::ON_HOLD;
      l.lastEventMs = now;
    }
  }
}

void RfDevices::setUnavailable(int i) {
  if (isVirtual(recs[i])) return;  // zostaje ostatni wynik
  const DeviceRec &d = recs[i];
  for (int c = 0; c < d.nch; c++) {
    Supla::Element *el = live[i].el[c];
    if (!el) continue;
    switch (static_cast<ChKind>(d.ch[c].kind)) {
      case ChKind::TempHumi: {
        auto s = static_cast<Supla::Sensor::VirtualThermHygroMeter *>(el);
        s->setTemp(TEMPERATURE_NOT_AVAILABLE);
        s->setHumi(HUMIDITY_NOT_AVAILABLE);
        break;
      }
      case ChKind::Temp:
        static_cast<Supla::Sensor::VirtualThermometer *>(el)->setValue(
            TEMPERATURE_NOT_AVAILABLE);
        break;
      case ChKind::Humi:
        static_cast<Supla::Sensor::VirtualHygroMeter *>(el)->setValue(
            HUMIDITY_NOT_AVAILABLE);
        break;
      case ChKind::Pressure:
        static_cast<VPressure *>(el)->clear();
        break;
      case ChKind::Wind:
        static_cast<VWind *>(el)->clear();
        break;
      case ChKind::Rain:
        static_cast<VRain *>(el)->clear();
        break;
      case ChKind::Lux:
      case ChKind::Uv:
      case ChKind::Moisture:
        static_cast<Supla::Sensor::GeneralPurposeMeasurement *>(el)->setValue(
            NAN);
        break;
      case ChKind::Water:
      case ChKind::Heat:
        el->getChannel()->setStateOffline();
        break;
      default: {
        int gp = gpIndex(static_cast<ChKind>(d.ch[c].kind));
        if (gp < 0) break;  // stany i przyciski zostają
        if (GP_FIELDS[gp].isTemp) {
          static_cast<Supla::Sensor::VirtualThermometer *>(el)->setValue(
              TEMPERATURE_NOT_AVAILABLE);
        } else {
          static_cast<Supla::Sensor::GeneralPurposeMeasurement *>(el)
              ->setValue(NAN);
        }
        break;
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Dodawanie i usuwanie

int RfDevices::planChannels(uint16_t caps, uint64_t gpMask,
                            ChKind *out) const {
  int n = 0;
  auto add = [&](ChKind k) {
    if (n < RF_DEV_MAX_CH) out[n++] = k;
  };
  if ((caps & CAP_TEMP) && (caps & CAP_HUMI)) {
    add(ChKind::TempHumi);
  } else if (caps & CAP_TEMP) {
    add(ChKind::Temp);
  } else if (caps & CAP_HUMI) {
    add(ChKind::Humi);
  }
  if (caps & CAP_WATER) add(ChKind::Water);
  if (caps & CAP_HEAT) add(ChKind::Heat);
  if (caps & CAP_PRESSURE) add(ChKind::Pressure);
  if (caps & CAP_WIND) add(ChKind::Wind);
  if (caps & CAP_RAIN) add(ChKind::Rain);
  if (caps & CAP_CONTACT) add(ChKind::Contact);
  if (caps & CAP_BUTTON) add(ChKind::Button);
  if (caps & CAP_LUX) add(ChKind::Lux);
  if (caps & CAP_UV) add(ChKind::Uv);
  if (caps & CAP_MOISTURE) add(ChKind::Moisture);
  if (caps & CAP_MOTION) add(ChKind::Motion);
  if (caps & CAP_PRESENCE) add(ChKind::Presence);
  for (int i = 0; i < GP_COUNT; i++) {
    if (gpMask >> i & 1) {
      add(static_cast<ChKind>(static_cast<int>(ChKind::Gp) + i));
    }
  }
  return n;
}

int RfDevices::allocNumber() {
  auto used = [&](int num) {
    for (int i = 0; i < count; i++) {
      for (int c = 0; c < recs[i].nch; c++) {
        if (recs[i].ch[c].number == num) return true;
      }
    }
    return false;
  };
  // Najpierw zawsze nowe numery: Supla Cloud może jeszcze pamiętać
  // kanał usuniętego urządzenia pod starym numerem
  while (nextNumber < RF_CH_MAX) {
    int num = nextNumber++;
    if (!used(num)) return num;
  }
  for (int num = 0; num < RF_CH_MAX; num++) {
    if (!used(num)) return num;
  }
  return -1;
}

int RfDevices::freeChannels() const {
  int usedCount = 0;
  for (int i = 0; i < count; i++) usedCount += recs[i].nch;
  return RF_CH_MAX - usedCount;
}

int RfDevices::roomChannels() const {
  if (!recs || count >= RF_DEV_MAX) return 0;
  return channelRoom(freeChannels(),
                     heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT |
                                                     MALLOC_CAP_INTERNAL),
                     RF_RAM_RESERVE, ramPerChannel);
}

bool RfDevices::doAdd(const char *key, const char *name) {
  if (findDevice(key) >= 0) {
    SUPLA_LOG_WARNING("RF: '%s' already added", key);
    return false;
  }
  const DiscoveredDevice *seen = nullptr;
  for (const auto &d : found) {
    if (d.count > 0 && strcmp(d.key, key) == 0) {
      seen = &d;
      break;
    }
  }
  if (!seen) {
    SUPLA_LOG_WARNING("RF: '%s' not heard recently", key);
    return false;
  }
  ChKind kinds[RF_DEV_MAX_CH];
  int n = planChannels(seen->caps, seen->gpMask, kinds);
  if (n == 0) {
    SUPLA_LOG_WARNING("RF: '%s' has no usable values", key);
    return false;
  }
  int room = roomChannels();
  if (n > room) {
    SUPLA_LOG_ERROR("RF: no room for '%s' (needs %d channels, room for %d)",
                    key, n, room);
    return false;
  }
  DeviceRec r;
  strncpy(r.key, key, RF_KEY_MAX);
  if (name[0]) {
    strncpy(r.name, name, RF_NAME_MAX);
  } else {
    autoName(key, seen->label, r.name, sizeof(r.name));
  }
  r.band = seen->band;
  uint8_t savedNext = nextNumber;
  for (int c = 0; c < n; c++) {
    int num = allocNumber();
    if (num < 0) {
      nextNumber = savedNext;
      return false;
    }
    r.ch[c].kind = static_cast<uint8_t>(kinds[c]);
    r.ch[c].number = static_cast<uint8_t>(num);
    r.nch = c + 1;
  }
  recs[count++] = r;
  if (!save()) {
    count--;
    nextNumber = savedNext;
    return false;
  }
  SUPLA_LOG_INFO("RF: added '%s' (%s), %d channels", r.key, r.name, r.nch);
  logEvent(LogLevel::Normal, "Dodano urządzenie: %s (%s)", r.name, r.key);
  return true;
}

bool RfDevices::doRemove(const char *key) {
  int i = findDevice(key);
  if (i < 0) {
    return false;
  }
  DeviceRec gone = recs[i];
  // Ustawienia kanałów (funkcja, korekty, akcje) kasujemy, żeby nie
  // przeszły na inny kanał
  for (int c = 0; c < recs[i].nch; c++) {
    if (live[i].el[c]) {
      live[i].el[c]->purgeConfig();
    }
  }
  if (auto cfg = Supla::Storage::ConfigInstance()) {
    cfg->commit();
  }
  for (int j = i; j < count - 1; j++) {
    recs[j] = recs[j + 1];
  }
  count--;
  // Elementy Supli zostają w pamięci do restartu, który zaraz nastąpi
  if (!save()) {
    return false;
  }
  for (int c = 0; c < gone.nch; c++) syncForget(gone.ch[c].number);
  SUPLA_LOG_INFO("RF: removed '%s'", key);
  // Żeby auto dodawanie nie przywróciło go po chwili
  virtualMeters.remove(gone.key);
  if (!isTx(gone) && !isVirtual(gone)) blockList.add(gone.key, gone.name);
  logEvent(LogLevel::Normal, "Usunięto urządzenie: %s", gone.name);
  return true;
}

// Kanały usunięte w Supla Cloud. Urządzenie bez kanałów znika z listy, a gdy
// jakieś zostały, traci tylko te usunięte.
bool RfDevices::removeDeleted(const ChanSet &deleted) {
  bool changed = false;
  for (int i = count - 1; i >= 0; i--) {
    DeviceRec &r = recs[i];
    int left = 0;
    for (int c = 0; c < r.nch; c++) left += !deleted.has(r.ch[c].number);
    if (left == r.nch) continue;
    if (left == 0) {
      logEvent(LogLevel::Normal, "Usunięto w Supla Cloud: %s", r.name);
      char key[RF_KEY_MAX + 1];
      strlcpy(key, r.key, sizeof(key));
      changed |= doRemove(key);
      continue;
    }
    logEvent(LogLevel::Normal, "%s: usunięto w Supla Cloud %d z %d kanałów",
             r.name, r.nch - left, r.nch);
    int to = 0;
    for (int c = 0; c < r.nch; c++) {
      if (deleted.has(r.ch[c].number)) {
        if (live[i].el[c]) live[i].el[c]->purgeConfig();
        continue;
      }
      r.ch[to] = r.ch[c];
      live[i].el[to++] = live[i].el[c];
    }
    for (int c = to; c < r.nch; c++) {
      r.ch[c] = ChannelRec();
      live[i].el[c] = nullptr;
    }
    r.nch = to;
    changed |= save();
  }
  return changed;
}

void RfDevices::syncWithCloud(uint32_t now) {
  if (restartAtMs) return;
  ChanSet deleted;
  if (!syncTick(&deleted)) return;
  if (!deleted.empty()) removeDeleted(deleted);
  scheduleRestart(now);
}

// Nazwa w Supli zostaje: bramka nadaje ją tylko przy tworzeniu kanału
void RfDevices::doRename(const char *key, const char *name) {
  int i = findDevice(key);
  if (i < 0) return;
  DeviceRec before = recs[i];
  memset(recs[i].name, 0, sizeof(recs[i].name));
  strlcpy(recs[i].name, name, sizeof(recs[i].name));
  if (!save()) {
    recs[i] = before;
    return;
  }
  SUPLA_LOG_INFO("RF: '%s' renamed to '%s'", key, name);
  logEvent(LogLevel::Normal, "Nowa nazwa: %s", name);
}

bool RfDevices::canReplace(int i, const DiscoveredDevice &d) const {
  if (i < 0 || i >= count || d.count == 0 || findDevice(d.key) >= 0) {
    return false;
  }
  const DeviceRec &r = recs[i];
  if (isVirtual(r) || groupBand(r.band) != groupBand(d.band)) return false;
  if (d.band != 2400 && sameModel(r.key, d.key)) return true;
  ChKind now[RF_DEV_MAX_CH];
  ChKind old[RF_DEV_MAX_CH];
  int n = planChannels(d.caps, d.gpMask, now);
  for (int c = 0; c < r.nch; c++) old[c] = static_cast<ChKind>(r.ch[c].kind);
  return coversKinds(now, n, old, r.nch);
}

// Kanały zostają te same, więc restart nie jest potrzebny
void RfDevices::doReplace(const char *oldKey, const char *newKey) {
  int i = findDevice(oldKey);
  const DiscoveredDevice *d = findDiscovered(newKey);
  if (i < 0 || !d || !canReplace(i, *d)) {
    SUPLA_LOG_WARNING("RF: cannot replace '%s' with '%s'", oldKey, newKey);
    return;
  }
  DeviceRec before = recs[i];
  memset(recs[i].key, 0, sizeof(recs[i].key));
  strlcpy(recs[i].key, newKey, sizeof(recs[i].key));
  recs[i].band = d->band;
  if (!save()) {
    recs[i] = before;
    return;
  }
  for (int c = 0; c < recs[i].nch; c++) {
    virtualMeters.markSwapped(recs[i].ch[c].number);
  }
  Live &l = live[i];
  l.clicks = 0;
  l.lastFrameMs = 0;
  l.lastEvent = 0;
  l.holdSent = false;
  l.heard = false;
  l.frames = 0;
  l.batteryOk = l.batteryPct = -1;
  l.summary[0] = '\0';
  l.lastUpdateMs = millis();  // cisza liczy się od zamiany
  SUPLA_LOG_INFO("RF: '%s' replaced by '%s'", oldKey, newKey);
  logEvent(LogLevel::Normal, "Zamieniono %s na %s", oldKey, newKey);
}

size_t RfDevices::copyMaxSize() {
  return kCopyHeader + kImageMax + sizeof(ListHeader) +
         RF_BLOCK_MAX * sizeof(BlockRec);
}

size_t RfDevices::makeCopy(uint8_t *buf, size_t max) const {
  if (max < copyMaxSize()) return 0;
  uint8_t *p = buf + kCopyHeader;
  size_t devLen = readListFile(kFile, p, kImageMax);
  size_t blockLen = readListFile(kBlockFile, p + devLen,
                                 copyMaxSize() - kCopyHeader - devLen);
  sealCopy(buf, devLen, blockLen);
  return kCopyHeader + devLen + blockLen;
}

bool RfDevices::requestRestore(uint8_t *buf, size_t len) {
  uint32_t devLen = 0;
  uint32_t blockLen = 0;
  if (restorePending || frozen || !openCopy(buf, len, &devLen, &blockLen) ||
      devLen == 0) {
    return false;
  }
  const uint8_t *dev = buf + kCopyHeader;
  if (!listComplete(dev, devLen, sizeof(DeviceRec), RF_DEV_MAX) ||
      (blockLen && !listComplete(dev + devLen, blockLen, sizeof(BlockRec),
                                 RF_BLOCK_MAX))) {
    return false;
  }
  int n = listRecords(dev, devLen, sizeof(DeviceRec), RF_DEV_MAX);
  std::unique_ptr<DeviceRec[]> r(new (std::nothrow) DeviceRec[n + 1]);
  if (!r) return false;
  memcpy(r.get(), dev + sizeof(ListHeader), n * sizeof(DeviceRec));
  if (!recordsOk(r.get(), n, RF_DEV_MAX_CH, RF_CH_MAX)) return false;
  restoreBuf = buf;
  restoreLen = len;
  restartAtMs = 1;
  restorePending = true;
  return true;
}

bool RfDevices::doRestore() {
  uint32_t devLen = getU32(restoreBuf + 8);
  uint32_t blockLen = getU32(restoreBuf + 12);
  const uint8_t *dev = restoreBuf + kCopyHeader;
  bool ok = writeListFile(kFile, dev, devLen);
  if (ok) {
    writeListBackup(kBackupKey, dev, devLen);
    if (blockLen) {
      writeListFile(kBlockFile, dev + devLen, blockLen);
      writeListBackup(kBlockBackup, dev + devLen, blockLen);
    }
    frozen = true;
    syncForget(-1);
    SUPLA_LOG_INFO("RF: lists restored from user file");
  } else {
    save();  // plik mógł zostać ucięty, wraca bieżąca lista
  }
  heap_caps_free(restoreBuf);
  restoreBuf = nullptr;
  return ok;
}

bool RfDevices::silent(int i, uint32_t now) const {
  if (isVirtual(recs[i])) return false;  // alarm daje prawdziwy licznik
  bool periodic = false;
  for (int c = 0; c < recs[i].nch; c++) {
    periodic = periodic || isPeriodicKind(recs[i].ch[c].kind);
  }
  // bez odczytu lastUpdateMs = 0, czyli czas od uruchomienia
  return isSilent(periodic, now - live[i].lastUpdateMs,
                  silentHours() * 3600000UL);
}

// Jeden kanał w Supli: któryś czujnik milczy albo ma słabą baterię
void RfDevices::healthTick(uint32_t now) {
  if (now - healthCheckMs < 5000) return;
  healthCheckMs = now;
  int n = 0;
  int bad = 0;
  for (int i = 0; i < count; i++) {
    if (silent(i, now) ||
        isBatteryLow(live[i].batteryOk, live[i].batteryPct)) {
      if (n++ == 0) bad = i;
    }
  }
  if ((n > 0) != (troubles > 0)) {
    SUPLA_LOG_INFO("RF: sensor alarm %s", n > 0 ? "on" : "off");
    if (n > 0) {
      logEvent(LogLevel::Important, "Alarm czujników: %s, %s", recs[bad].name,
               silent(bad, now) ? "milczy" : "słaba bateria");
    } else {
      logEvent(LogLevel::Normal, "Alarm czujników ustąpił");
    }
    auto a = static_cast<Supla::Sensor::VirtualBinary *>(alarm);
    if (a && n > 0) a->set();
    if (a && n == 0) a->clear();
  }
  troubles = n;
}

DeviceView RfDevices::view(int i) const {
  const Live &l = live[i];
  uint32_t now = millis();
  return {l.summary,
          l.heard,
          l.hasData || l.lastEvent != 0,
          silent(i, now),
          isBatteryLow(l.batteryOk, l.batteryPct),
          l.batteryOk,
          l.batteryPct,
          l.rssi,
          l.frames,
          (now - l.lastUpdateMs) / 1000};
}

// Przy włączonym przełączniku w Supli dodaje to, co słychać dość mocno
void RfDevices::autoAddTick(uint32_t now) {
  if (restartAtMs || now - autoCheckMs < 500) return;
  autoCheckMs = now;
  const DiscoveredDevice *ready[RF_DISCOVERED_MAX];
  int n = 0;
  for (const auto &d : found) {
    uint32_t since = 0;
    if (d.count == 0 || findDevice(d.key) >= 0 ||
        !autoAddActive(d.band, &since) ||
        static_cast<int32_t>(d.lastSeenMs - since) < 0 ||
        !autoAddReady(d.band, d.rssi, d.count)) {
      continue;
    }
    ChKind kinds[RF_DEV_MAX_CH];
    int ch = planChannels(d.caps, d.gpMask, kinds);
    if (ch == 0 || ch > roomChannels() || count + n >= RF_DEV_MAX) continue;
    ready[n++] = &d;
  }
  if (n == 0) {
    autoSinceMs = 0;
    return;
  }
  // Chwila zwłoki: kilka urządzeń naraz to wtedy jeden restart
  if (!autoSinceMs) autoSinceMs = now | 1;
  if (now - autoSinceMs < RF_AUTO_WAIT_MS) return;
  autoSinceMs = 0;
  bool changed = false;
  for (int i = 0; i < n; i++) {
    char name[RF_NAME_MAX + 1];
    autoName(ready[i]->key, ready[i]->label, name, sizeof(name));
    changed |= doAdd(ready[i]->key, name);
  }
  if (changed) scheduleRestart(now);
}

// Nowa lista kanałów wymaga ponownej rejestracji w Supli
void RfDevices::scheduleRestart(uint32_t now) {
  seenList.flush();
  virtualMeters.flush();
  SuplaDevice.scheduleSoftRestart(kRestartDelayMs);
  restartAtMs = now | 1;
}

bool RfDevices::startPairing(Supla::Protocol::SuplaSrpc *srpc,
                             TCalCfg_SubdevicePairingResult *result) {
  result->MaximumDurationSec = PAIR_WINDOW_S;
  if (restartAtMs) {
    result->PairingResult = SUPLA_CALCFG_PAIRINGRESULT_NOT_STARTED_BUSY;
    return false;
  }
  pairSrpc = srpc;
  if (pairing) {
    result->ElapsedTimeSec = (millis() - pairStartMs) / 1000;
    result->PairingResult = SUPLA_CALCFG_PAIRINGRESULT_ONGOING;
    return false;
  }
  pairing = true;
  pairStartMs = millis();
  result->PairingResult = SUPLA_CALCFG_PAIRINGRESULT_PROCEDURE_STARTED;
  logEvent(LogLevel::Normal, "Supla: szukam nowego urządzenia");
  return true;
}

void RfDevices::endPairing(uint8_t outcome, const char *name) {
  pairing = false;
  TCalCfg_SubdevicePairingResult r = {};
  r.ElapsedTimeSec = (millis() - pairStartMs) / 1000;
  r.MaximumDurationSec = PAIR_WINDOW_S;
  r.PairingResult = outcome;
  if (name[0]) {
    strlcpy(r.Name, name, sizeof(r.Name));
    r.NameSize = strlen(r.Name) + 1;
  }
  if (!pairSrpc) return;
  pairSrpc->sendPendingCalCfgResult(-1, SUPLA_CALCFG_RESULT_TRUE,
                                    SUPLA_CALCFG_CMD_START_SUBDEVICE_PAIRING,
                                    sizeof(r), &r);
  pairSrpc->clearPendingCalCfgResult(-1,
                                     SUPLA_CALCFG_CMD_START_SUBDEVICE_PAIRING);
}

// Jedno kliknięcie "Dodaj" w Supla Cloud = jedno urządzenie
void RfDevices::pairTick(uint32_t now) {
  if (!pairing || restartAtMs) return;
  uint32_t elapsed = now - pairStartMs;
  const DiscoveredDevice *best = nullptr;
  int bestScore = 0;
  bool noRoom = false;
  for (const auto &d : found) {
    if (d.count == 0 || findDevice(d.key) >= 0 ||
        static_cast<int32_t>(d.lastSeenMs - pairStartMs) < 0 ||
        !autoAddReady(d.band, d.rssi, d.count)) {
      continue;
    }
    bool deliberate = (d.caps & CAP_BUTTON) ||
                      static_cast<int32_t>(d.firstSeenMs - pairStartMs) >= 0;
    if (!pairReady(elapsed, deliberate)) continue;
    ChKind kinds[RF_DEV_MAX_CH];
    int n = planChannels(d.caps, d.gpMask, kinds);
    if (n == 0) continue;
    if (n > roomChannels()) {
      noRoom = true;
      continue;
    }
    int score = pairScore(deliberate, d.rssi);
    if (!best || score > bestScore) {
      best = &d;
      bestScore = score;
    }
  }
  if (best && doAdd(best->key, "")) {
    endPairing(SUPLA_CALCFG_PAIRINGRESULT_SUCCESS, recs[count - 1].name);
    scheduleRestart(now);
  } else if (elapsed >= PAIR_WINDOW_S * 1000UL) {
    endPairing(noRoom ? SUPLA_CALCFG_PAIRINGRESULT_RESOURCES_LIMIT_EXCEEDED
                      : SUPLA_CALCFG_PAIRINGRESULT_NO_NEW_DEVICE_FOUND,
               "");
    logEvent(LogLevel::Normal, "Supla: nie znaleziono nowego urządzenia");
  }
}

// Nadajnik nie potrzebuje odczytów, tylko kodu i czasów z pilota
bool RfDevices::doAddTx(const char *pilotKey) {
  DeviceRec r;
  if (!txKeyFor(pilotKey, r.key, sizeof(r.key)) || roomChannels() < 1) {
    logEvent(LogLevel::Normal, "Nie udało się utworzyć nadajnika");
    return false;
  }
  // Czasy przy każdym naciśnięciu wychodzą trochę inne, liczy się kod
  for (int i = 0; i < count; i++) {
    if (isTx(recs[i]) && strncmp(recs[i].key, r.key, 9) == 0) return false;
  }
  int pilot = findDevice(pilotKey);
  snprintf(r.name, sizeof(r.name), "Nadajnik %.20s",
           pilot >= 0 && recs[pilot].name[0] ? recs[pilot].name
                                             : pilotKey + 6);
  uint8_t savedNext = nextNumber;
  int num = allocNumber();
  if (num < 0) return false;
  r.band = 433;
  r.nch = 1;
  r.ch[0].kind = static_cast<uint8_t>(ChKind::Tx);
  r.ch[0].number = static_cast<uint8_t>(num);
  recs[count++] = r;
  if (!save()) {
    count--;
    nextNumber = savedNext;
    return false;
  }
  logEvent(LogLevel::Normal, "Utworzono %s", r.name);
  return true;
}

void RfDevices::requestAdd(const char *key, const char *name) {
  if (addPending) return;
  strncpy(addKey, key, RF_KEY_MAX);
  addKey[RF_KEY_MAX] = '\0';
  strncpy(addName, name ? name : "", RF_NAME_MAX);
  addName[RF_NAME_MAX] = '\0';
  addPending = true;
  restartAtMs = 1;  // strona od razu pokaże komunikat
}

void RfDevices::requestAddTx(const char *pilotKey) {
  if (addTxPending) return;
  strlcpy(addTxKey, pilotKey, sizeof(addTxKey));
  addTxPending = true;
  restartAtMs = 1;
}

int RfDevices::waterChannel(int i) const {
  if (i < 0 || i >= count || isVirtual(recs[i])) return -1;
  for (int c = 0; c < recs[i].nch; c++) {
    if (static_cast<ChKind>(recs[i].ch[c].kind) == ChKind::Water) {
      return recs[i].ch[c].number;
    }
  }
  return -1;
}

int RfDevices::findChannel(int number) const {
  for (int i = 0; i < count; i++) {
    if (waterChannel(i) == number) return i;
  }
  return -1;
}

// spec przychodzi z formularza, więc sprawdzane jest wszystko
bool RfDevices::doAddVirtual(const char *spec, const char *name) {
  DeviceRec r;
  const char *bar = strchr(spec, '|');
  size_t len = bar ? bar - spec : 0;
  int virtuals = 0;
  for (int i = 0; i < count; i++) virtuals += isVirtual(recs[i]);
  bool ok = len > 0 && len < sizeof(r.key) && virtuals < RF_VIRT_MAX &&
            roomChannels() >= 1;
  int64_t start = 0;
  if (ok) {
    memcpy(r.key, spec, len);
    VirtKey k = parseVirtKey(r.key);
    ok = k.n >= 2 && findDevice(r.key) < 0;
    for (int i = 0; i < k.n; i++) ok = ok && findChannel(k.ch[i]) >= 0;
    start = strtoll(bar + 1, nullptr, 10);
    ok = ok && start >= 0 && start < 1000000000LL;
  }
  uint8_t savedNext = nextNumber;
  int num = ok ? allocNumber() : -1;
  if (num < 0) {
    logEvent(LogLevel::Normal, "Nie udało się utworzyć licznika wirtualnego");
    return false;
  }
  strlcpy(r.name, name[0] ? name : "Licznik wirtualny", sizeof(r.name));
  r.band = 868;
  r.nch = 1;
  r.ch[0].kind = static_cast<uint8_t>(ChKind::Water);
  r.ch[0].number = static_cast<uint8_t>(num);
  recs[count++] = r;
  if (!save()) {
    count--;
    nextNumber = savedNext;
    return false;
  }
  virtualMeters.remove(r.key);
  virtualMeters.create(r.key, start);
  logEvent(LogLevel::Normal, "Utworzono licznik wirtualny: %s", r.name);
  return true;
}

void RfDevices::requestAddVirtual(const char *spec, const char *name) {
  if (addVirtPending) return;
  strlcpy(addVirtSpec, spec, sizeof(addVirtSpec));
  strlcpy(addVirtName, name, sizeof(addVirtName));
  addVirtPending = true;
  restartAtMs = 1;
}

// Dopiero w pętli, bo Supla odtwarza stan kanałów w SuplaDevice.begin()
void RfDevices::virtualStart() {
  for (int i = 0; i < count; i++) {
    if (!isVirtual(recs[i]) || !live[i].el[0]) continue;
    auto ic = static_cast<Supla::Sensor::VirtualImpulseCounter *>(live[i].el[0]);
    int v = virtualMeters.attach(recs[i].key, ic->getCounter());
    if (v < 0) continue;
    // Supla mogła zapisać wynik później niż my: licznik się nie cofa
    VirtMeter &m = virtualMeters.at(v);
    int64_t kept = ic->getCounter();
    if (m.s.ready && kept > m.s.result && kept - m.s.result < 100000) {
      m.s.result = kept;
    }
  }
}

void RfDevices::virtualTick(uint32_t now) {
  if (!virtStarted) {
    virtStarted = true;
    virtualStart();
  }
  // Po starcie najpierw szansa na świeży wynik, potem ostatni znany
  if (!virtShown && now > 10 * 60000UL) {
    virtShown = true;
    for (int i = 0; i < count; i++) {
      int v = isVirtual(recs[i]) ? virtualMeters.find(recs[i].key) : -1;
      if (v < 0 || live[i].heard || !virtualMeters.at(v).s.ready) continue;
      virtualShow(i, virtualMeters.at(v).s.result);
    }
  }
  virtualMeters.tick(now);
}

void RfDevices::virtualShow(int i, int64_t litres) {
  Live &l = live[i];
  if (!l.el[0]) return;
  static_cast<Supla::Sensor::VirtualImpulseCounter *>(l.el[0])->setCounter(
      static_cast<uint64_t>(litres));
  l.el[0]->getChannel()->setStateOnline();
  l.heard = true;
  snprintf(l.summary, sizeof(l.summary), "%.3f m³", litres / 1000.0);
}

void RfDevices::virtualFeed(int number, int64_t litres) {
  if (!virtStarted) return;
  uint32_t now = millis();
  for (int i = 0; i < count; i++) {
    int v = isVirtual(recs[i]) ? virtualMeters.find(recs[i].key) : -1;
    if (v < 0) continue;
    VirtMeter &m = virtualMeters.at(v);
    int src = m.find(number);
    if (src < 0) continue;
    virtualMeters.touched();
    if (!m.reading(src, litres, now)) continue;
    virtualShow(i, m.s.result);
    live[i].frames++;
    live[i].hasData = true;
    live[i].lastUpdateMs = now;
  }
}

void RfDevices::virtualNote(int i, char *buf, size_t size) const {
  buf[0] = '\0';
  VirtKey k = parseVirtKey(recs[i].key);
  uint32_t now = millis();
  for (int s = 0; s < k.n; s++) {
    int src = findChannel(k.ch[s]);
    if (src < 0) {
      strlcpy(buf, "Wynik stoi: jeden z liczników usunięto", size);
      return;
    }
    const Live &l = live[src];
    if (l.heard && now - l.lastUpdateMs <= 15 * 60000UL) continue;
    snprintf(buf, size, "Wynik stoi: czeka na %s", recs[src].name);
    return;
  }
  int v = virtualMeters.find(recs[i].key);
  if (v >= 0 && virtualMeters.at(v).wrong()) {
    strlcpy(buf, "Odejmowany licznik nalicza więcej niż główny, sprawdź wybór",
            size);
  }
}

void RfDevices::requestSend(const char *txKey) {
  if (sendPending) return;
  strlcpy(sendKey, txKey, sizeof(sendKey));
  sendPending = true;
}

void RfDevices::requestRemove(const char *key) {
  if (removePending) return;
  strncpy(removeKey, key, RF_KEY_MAX);
  removeKey[RF_KEY_MAX] = '\0';
  removePending = true;
  restartAtMs = 1;
}

void RfDevices::requestBlock(const char *key, bool on) {
  if (blockPending) return;
  strlcpy(blockKey, key, sizeof(blockKey));
  blockOn = on;
  blockPending = true;
}

void RfDevices::requestRename(const char *key, const char *name) {
  if (renamePending) return;
  strlcpy(renameKey, key, sizeof(renameKey));
  strlcpy(renameName, name, sizeof(renameName));
  renamePending = true;
}

void RfDevices::requestReplace(const char *oldKey, const char *newKey) {
  if (replacePending) return;
  strlcpy(replaceOld, oldKey, sizeof(replaceOld));
  strlcpy(replaceNew, newKey, sizeof(replaceNew));
  replacePending = true;
}

void RfDevices::processRequests() {
  bool changed = false;
  if (renamePending) {
    doRename(renameKey, renameName);
    renamePending = false;
  }
  if (replacePending) {
    doReplace(replaceOld, replaceNew);
    replacePending = false;
  }
  if (restorePending) {
    changed |= doRestore();
    restorePending = false;
  }
  if (blockPending) {
    logEvent(LogLevel::Normal, blockOn ? "Zablokowano: %s" : "Odblokowano: %s",
             blockKey);
    if (!blockOn) {
      blockList.remove(blockKey);
    } else if (findDevice(blockKey) < 0) {
      const DiscoveredDevice *d = findDiscovered(blockKey);
      if (d) {
        char name[RF_NAME_MAX + 1];
        autoName(d->key, d->label, name, sizeof(name));
        blockList.add(blockKey, name);
        *const_cast<DiscoveredDevice *>(d) = DiscoveredDevice();
      } else {
        int s = seenList.find(blockKey);
        if (s >= 0) {
          blockList.add(blockKey, seenList.at(s).label);
        } else if (meterKeyFails(blockKey)) {
          blockList.add(blockKey, "Licznik wody");
        }
      }
      seenList.remove(blockKey);
    }
    blockPending = false;
  }
  if (addPending) {
    changed |= doAdd(addKey, addName);
    addPending = false;
  }
  if (addTxPending) {
    changed |= doAddTx(addTxKey);
    addTxPending = false;
  }
  if (addVirtPending) {
    changed |= doAddVirtual(addVirtSpec, addVirtName);
    addVirtPending = false;
  }
  if (sendPending) {
    if (findDevice(sendKey) >= 0) txSend(sendKey);
    sendPending = false;
  }
  if (removePending) {
    changed |= doRemove(removeKey);
    removePending = false;
  }
  if (changed) {
    scheduleRestart(millis());
  } else if (restartAtMs == 1) {
    restartAtMs = 0;
  }
}

// ---------------------------------------------------------------------------

static RfDevicesHtml *webSection = nullptr;

void RfDevices::createWebElements() {
  webSection = new RfDevicesHtml();
}

Supla::HtmlElement *RfDevices::webElement() const { return webSection; }

void RfDevices::sendWebBox(Supla::WebSender *sender) {
  if (webSection) {
    webSection->sendBox(sender);
  }
}

void RfDevices::sendPreview(Supla::WebSender *sender) {
  if (webSection) webSection->sendPreview(sender);
}

int RfDevices::findDevice(const char *key) const {
  for (int i = 0; i < count; i++) {
    if (strcmp(recs[i].key, key) == 0) return i;
  }
  return -1;
}

void RfDevices::loop() {
  if (addPending || removePending || blockPending || renamePending ||
      replacePending || restorePending || addTxPending || sendPending ||
      addVirtPending) {
    processRequests();
  }
  uint32_t now = millis();
  virtualTick(now);
  autoAddTick(now);
  pairTick(now);
  healthTick(now);
  meterKeysTick();
  syncWithCloud(now);
  seenTick(now);
  for (int i = 0; i < count; i++) {
    Live &l = live[i];
    if (l.button && l.lastFrameMs) {
      buttonTick(i, now);
    }
    presenceTick(i, now);
    if (l.hasData &&
        now - l.lastUpdateMs > RF_TH_TIMEOUT_MIN * 60UL * 1000UL) {
      l.hasData = false;
      setUnavailable(i);
      SUPLA_LOG_WARNING("RF: '%s' timeout", recs[i].key);
      logEvent(LogLevel::Normal,
               isVirtual(recs[i]) ? "%s: wynik stoi od %d min"
                                  : "%s: brak odczytu od %d min",
               recs[i].name, RF_TH_TIMEOUT_MIN);
    }
  }
}

// Zapisuje niedodane urządzenia z datami. Czas liczony wstecz od teraz,
// więc działa też dla ramek sprzed ustawienia zegara.
void RfDevices::seenTick(uint32_t now) {
  if (now - seenCheckMs < 10000) return;
  seenCheckMs = now;
  uint32_t clock = seenClock();
  if (!clock) return;
  int limit = seenLimit();
  seenList.trim(limit);
  for (auto &d : found) {
    if (d.count == 0) continue;
    if (findDevice(d.key) >= 0) {
      seenList.remove(d.key);
      continue;
    }
    if (d.count == d.noted) continue;
    SeenRec r;
    strlcpy(r.key, d.key, sizeof(r.key));
    strlcpy(r.label, d.label, sizeof(r.label));
    strlcpy(r.summary, d.summary, sizeof(r.summary));
    r.first = clock - (now - d.firstSeenMs) / 1000;
    r.last = clock - (now - d.lastSeenMs) / 1000;
    r.band = d.band;
    r.rssi = d.rssi;
    seenList.note(r, d.count - d.noted, limit);
    d.noted = d.count;
  }
  seenList.tick(now);
}

// Lokalizator, którego dawno nie słychać = "nie ma"
void RfDevices::presenceTick(int i, uint32_t now) {
  Live &l = live[i];
  if (l.presenceKnown && !l.present) return;
  // przed pierwszym sygnałem lastUpdateMs = 0, czyli czas od startu
  if (now - l.lastUpdateMs <= RF_PRESENCE_MIN * 60UL * 1000UL) return;
  l.presenceKnown = true;
  l.present = false;
  for (int c = 0; c < recs[i].nch; c++) {
    if (static_cast<ChKind>(recs[i].ch[c].kind) != ChKind::Presence ||
        !l.el[c]) {
      continue;
    }
    static_cast<Supla::Sensor::VirtualBinary *>(l.el[c])->clear();
    l.el[c]->getChannel()->setStateOnline();
    SUPLA_LOG_INFO("RF: '%s' absent", recs[i].key);
    logEvent(LogLevel::Detail, "%s: nie ma w zasięgu", recs[i].name);
  }
}

// Po ciszy wysyła zebraną serię naciśnięć jako 1x..5x
void RfDevices::buttonTick(int i, uint32_t now) {
  Live &l = live[i];
  if (now - l.lastFrameMs <= RF_BTN_MULTI_MS) {
    return;
  }
  if (l.clicks > 0 && !l.holdSent) {
    SUPLA_LOG_INFO("RF: button '%s' pressed %dx", recs[i].key, l.clicks);
    logEvent(LogLevel::Detail, "%s: wciśnięcie %dx", recs[i].name, l.clicks);
    l.button->fire(Supla::ON_CLICK_1 + l.clicks - 1);
    l.lastEvent = Supla::ON_CLICK_1 + l.clicks - 1;
    l.lastEventMs = now;
  }
  l.clicks = 0;
  l.holdSent = false;
  l.lastFrameMs = 0;
}

void RfDevices::handle(const RfEvent &ev) {
  int i = findDevice(ev.key);
  if (i < 0 && blockList.contains(ev.key)) return;
  remember(ev);
  if (i < 0) {
    // Dopiero trzecia ramka, żeby przejeżdżające auta nie zapełniały dziennika
    const DiscoveredDevice *d = findDiscovered(ev.key);
    if (d && d->count == 3) {
      logEvent(LogLevel::Detail, "Słychać niedodane: %s, zasięg %u %%", d->key,
               rssiToPercent(d->rssi));
    }
    return;
  }
  Live &l = live[i];
  bool heard = l.heard;
  bool hadData = l.hasData;
  apply(i, ev);
  if (l.button || !l.hasData) return;  // naciśnięcia zapisuje buttonTick
  ReadingLog what = readingLog(heard, hadData, millis() - l.loggedMs);
  if (what == ReadingLog::None) return;
  l.loggedMs = millis();
  logEvent(what == ReadingLog::Back ? LogLevel::Normal : LogLevel::Detail,
           what == ReadingLog::Back ? "%s: znów słychać, %s, zasięg %u %%"
                                    : "%s: %s, zasięg %u %%",
           recs[i].name, l.summary, rssiToPercent(l.rssi));
}

void RfDevices::remember(const RfEvent &ev) {
  DiscoveredDevice *slot = nullptr;
  for (auto &d : found) {
    if (d.count > 0 && strcmp(d.key, ev.key) == 0) {
      slot = &d;
      break;
    }
  }
  if (!slot) {
    // wolne miejsce albo najdawniej słyszane urządzenie
    slot = &found[0];
    for (auto &d : found) {
      if (d.count == 0) {
        slot = &d;
        break;
      }
      if (d.lastSeenMs < slot->lastSeenMs) {
        slot = &d;
      }
    }
    *slot = DiscoveredDevice();
    strncpy(slot->key, ev.key, sizeof(slot->key) - 1);
  }
  if (slot->count == 0) slot->firstSeenMs = millis();
  slot->count++;
  slot->lastSeenMs = millis();
  slot->rssi = ev.rssi;
  slot->band = ev.band;
  slot->caps |= ev.caps;
  slot->gpMask |= ev.gpMask;
  if (ev.label[0]) strlcpy(slot->label, ev.label, sizeof(slot->label));
  summarize(ev, slot->summary, sizeof(slot->summary));
}

const DiscoveredDevice *RfDevices::discovered(int i) const {
  if (i < 0 || i >= RF_DISCOVERED_MAX) {
    return nullptr;
  }
  return &found[i];
}

const DiscoveredDevice *RfDevices::findDiscovered(const char *key) const {
  for (const auto &d : found) {
    if (d.count > 0 && strcmp(d.key, key) == 0) {
      return &d;
    }
  }
  return nullptr;
}

int RfDevices::lastAction(int i, uint32_t *agoS) const {
  if (i < 0 || i >= count || live[i].lastEvent == 0) return 0;
  if (agoS) *agoS = (millis() - live[i].lastEventMs) / 1000;
  return live[i].lastEvent;
}

const char *RfDevices::lastSummary(const char *key) const {
  const DiscoveredDevice *d = findDiscovered(key);
  return d ? d->summary : "brak od uruchomienia";
}

uint32_t RfDevices::lastSeenAgoS(int i) const {
  if (i < 0 || i >= count || !live[i].hasData) return 0;
  return (millis() - live[i].lastUpdateMs) / 1000;
}

}  // namespace Gw
