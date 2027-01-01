// SPDX-License-Identifier: GPL-3.0-or-later
#include "raw_log.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <time.h>

#include "event_log.h"
#include "link_log.h"
#include "ota.h"
#include "raw_store.h"

namespace Gw {
namespace {

enum Band { B433, B868, BBLE, kBands };
struct BandSize {
  int groups;
  int entry;  // bajtów na odbiór
};
constexpr BandSize kSize[kBands] = {
    {16, kRawPulses * 4},  // impuls i przerwa po 2 bajty
    {16, 256},             // najdłuższa ramka wM-Bus
    {32, 64},              // rozgłoszenie i odpowiedź, razem do 62 bajtów
};
constexpr size_t kCopyBytes = sizeof(RawGroup) + kRawKeep * kSize[B433].entry;
constexpr size_t storeBytes(int b) {
  return RawStore::bytes(kSize[b].groups, kSize[b].entry);
}
constexpr size_t kTotal = storeBytes(B433) + storeBytes(B868) +
                          storeBytes(BBLE) + kCopyBytes +
                          kRawPulses * 3 * sizeof(uint16_t);
static_assert(kTotal <= 640 * 1024, "za dużo pamięci na surowe dane");
// Tyle PSRAM ma zostać na pobieranie aktualizacji (ok. 3 MB) i resztę bramki
constexpr size_t kLeaveFree = 4 * 1024 * 1024;

RawStore store[kBands];
RawGroup *copyGroup = nullptr;  // kopia dla strony WWW, za nią dane
uint8_t *copyData = nullptr;
uint16_t *pulses = nullptr;     // robocze dekodera 433
SemaphoreHandle_t lock = nullptr;
WebServer *web = nullptr;
volatile uint32_t noise = 0;

uint32_t upS() { return esp_timer_get_time() / 1000000; }

class Locked {
 public:
  explicit Locked(uint32_t waitMs)
      : ok(lock && xSemaphoreTake(lock, pdMS_TO_TICKS(waitMs)) == pdTRUE) {}
  ~Locked() {
    if (ok) xSemaphoreGive(lock);
  }
  const bool ok;
};

// Nazwa z eteru może zawierać cokolwiek, a trafia do JSON i pliku
void plainCopy(char *out, size_t size, const char *in) {
  size_t i = 0;
  for (; in[i] && i < size - 1; i++) {
    char c = in[i];
    out[i] = c < ' ' || c > '~' || c == '"' || c == '\\' ? '?' : c;
  }
  out[i] = '\0';
}

const char *meterType(uint8_t t) {
  switch (t) {
    case 0x02: return "prąd";
    case 0x03: return "gaz";
    case 0x04:
    case 0x0C: return "ciepło";
    case 0x06: return "ciepła woda";
    case 0x07: return "woda";
    case 0x08: return "podzielnik ciepła";
    case 0x0A:
    case 0x0B: return "chłód";
    case 0x0D: return "ciepło i chłód";
    case 0x16: return "zimna woda";
    case 0x1A: return "czujnik dymu";
    default: return "inny";
  }
}

// ---- Strona

const char kPage[] = R"html(<!DOCTYPE html><html lang="pl"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Nierozpoznane urządzenia</title><style>
body{font:15px/1.5 Helvetica,Arial,sans-serif;background:#00d151;color:#222;margin:0;padding:20px 10px 70px}
.b{background:#fff;border-radius:10px;padding:12px 16px;max-width:960px;box-sizing:border-box;margin:0 auto 12px}
h3{font-weight:300;font-size:23px;margin:0 0 6px}p{margin:6px 0}small{color:#666;display:block}
button,a{font:inherit;box-sizing:border-box;display:block;width:100%;border:0;border-radius:10px;padding:11px 12px;margin:8px 0;background:#000;color:#fff;text-align:center;text-decoration:none;cursor:pointer}
button.r{background:#c62828}
details{border-top:1px solid #e6e8eb;padding:8px 0}summary{cursor:pointer;overflow-wrap:anywhere}
.e{border-left:3px solid #e6e8eb;padding:2px 0 2px 10px;margin:10px 0}
pre{font:13px/1.5 Consolas,monospace;white-space:pre-wrap;overflow-wrap:anywhere;margin:2px 0;max-height:260px;overflow:auto}
mark{background:#ffd54f;color:#000}
nav{position:fixed;left:0;right:0;bottom:0;z-index:5;background:#00d151;padding:8px 10px}nav a{max-width:960px;margin:0 auto}
</style></head><body><div class="b"><h3>Nierozpoznane urządzenia</h3>
<p id="m">Wczytuję...</p><small>Rozwiń urządzenie, żeby porównać jego ostatnie odbiory. Żółte są znaki inne niż w starszym odbiorze poniżej. Dane znikają po restarcie bramki, więc ważne pobierz do pliku.</small></div>
<div class="b"><h3>433 MHz</h3><small>Sygnał nie podaje numeru urządzenia. Grupa to taki sam układ impulsów, więc dwa jednakowe czujniki mogą być razem.</small><div id="g0"></div><a href="/nierozpoznane/433.ook">Pobierz 433 dla rtl_433</a></div>
<div class="b"><h3>868 MHz</h3><div id="g1"></div></div>
<div class="b"><h3>Bluetooth</h3><small>Bez telefonów i innych urządzeń, które zmieniają adres.</small><div id="g2"></div></div>
<div class="b"><a href="/nierozpoznane/868-ble.txt">Pobierz 868 i Bluetooth jako tekst</a><small>W plikach mogą być numery liczników i urządzeń sąsiadów. Przejrzyj je, zanim komuś wyślesz.</small>
<a href="/skaner">Skaner innych częstotliwości</a>
<button id="o">Odśwież</button><button id="c" class="r">Wyczyść zapisane dane</button></div><nav><a href="/">Wróć do panelu</a></nav><script>
function E(i){return document.getElementById(i);}
function el(t,x,c){var e=document.createElement(t);if(x!==undefined)e.textContent=x;if(c)e.className=c;return e;}
function when(a){var d=new Date(Date.now()-a*1000),z=function(n){return(n<10?'0':'')+n;};return z(d.getDate())+'.'+z(d.getMonth()+1)+' '+z(d.getHours())+':'+z(d.getMinutes())+':'+z(d.getSeconds());}
function ago(a){return a<60?a+' s temu':a<3600?Math.round(a/60)+' min temu':a<172800?Math.round(a/3600)+' godz. temu':Math.round(a/86400)+' dni temu';}
// Bity próbnie: długi impuls = 1, a gdy impulsy są równe, długa przerwa = 1
function bits(d,g){var P=g.p,G=g.g,t,k,cut=G[G.length-1]*1.5,rows=[],r='';
if(P.length>1){k=0;t=(P[0]+P[P.length-1])/2;}else if(G.length>1){k=1;t=(G[0]+G[G.length-1])/2;}else return[];
for(var i=0;i<d.length;i+=2){var end=d[i+1]>cut||i+2>=d.length;if(!end||k===0)r+=d[i+k]>t?'1':'0';if(end){if(r)rows.push(r);r='';}}return rows;}
// Bluetooth: kolejne pola rozgłoszenia osobno (długość, typ, dane)
function fields(h){var o=[],i=0;while(i<h.length){var n=parseInt(h.substr(i,2),16);if(!n||i+2+n*2>h.length){o.push(h.slice(i));break;}o.push(h.substr(i,2+n*2));i+=2+n*2;}return o.join(' ');}
function diff(box,a,b){var i=0;while(i<a.length){var s=b!==undefined&&a[i]!==b[i],j=i;while(j<a.length&&(b!==undefined&&a[j]!==b[j])===s)j++;
box.appendChild(s?el('mark',a.slice(i,j)):document.createTextNode(a.slice(i,j)));i=j;}}
function show(box,g,l){box.textContent='';var T=l.map(function(e){return g.b===0?bits(e.p,g).join('\n'):g.b===2?fields(e.x):e.x.replace(/(..)/g,'$1 ');});
l.forEach(function(e,i){var d=el('div',undefined,'e');d.appendChild(el('small',when(e.a)+(e.n>1?' do '+when(e.z)+', '+e.n+' razy to samo':'')+', '+e.r+' dBm'+(g.b===0?', '+e.p.length/2+' impulsów, '+e.d+' ms':', '+e.x.length/2+' bajtów')));
if(T[i]){var p=el('pre');diff(p,T[i],T[i+1]);d.appendChild(p);}
if(g.b===0){var q=el('details');q.appendChild(el('summary','impulsy i przerwy w µs'));var s='';for(var k=0;k<e.p.length;k+=2)s+='+'+e.p[k]+' -'+e.p[k+1]+'  ';q.appendChild(el('pre',s));d.appendChild(q);}
box.appendChild(d);});if(g.b===0){var w=el('a','Pobierz ten sygnał dla rtl_433');w.href='/nierozpoznane/433.ook?u='+g.u;box.appendChild(w);}if(!l.length)box.textContent='Brak danych.';}
function load(){return fetch('/nierozpoznane/dane',{cache:'no-store'}).then(function(r){if(!r.ok)throw 0;return r.json();}).then(function(j){
E('m').textContent=j.kb?'Urządzeń: '+j.g.length+'. Bramka pamięta po '+j.keep+' ostatnich różnych odbiorów. Zajęta pamięć jest stała: '+j.kb+' KB, wolne zostaje '+j.free+' KB. Pominięte zakłócenia 433: '+j.noise+'.':'Za mało wolnej pamięci PSRAM, surowe dane nie są zapisywane.';
for(var b=0;b<3;b++){var x=E('g'+b),l=j.g.filter(function(g){return g.b===b;}).sort(function(p,q){return p.l-q.l;});x.textContent='';
if(!l.length)x.appendChild(el('p','Nic jeszcze nie słychać.'));
l.forEach(function(g){var d=el('details'),s=el('summary'),i=el('div');s.appendChild(el('b',b===0?'Sygnał '+g.u:g.k));
s.appendChild(el('small',(b===0?'impulsy '+g.p.join(' / ')+' µs, przerwy '+g.g.join(' / ')+' µs, '+g.w+' w powtórzeniu':g.n)));
s.appendChild(el('small','odbiorów: '+g.h+', ostatni '+ago(g.l)+', '+g.r+' dBm'));d.appendChild(s);d.appendChild(i);
d.ontoggle=function(v){if(v.target!==d||!d.open)return;i.textContent='Wczytuję...';fetch('/nierozpoznane/wpisy?u='+g.u,{cache:'no-store'}).then(function(r){if(!r.ok)throw 0;return r.json();}).then(function(q){show(i,g,q.e);}).catch(function(){i.textContent='Tych danych już nie ma albo bramka nie odpowiada. Kliknij Odśwież.';});};
x.appendChild(d);});}}).catch(function(){E('m').textContent='Bramka nie odpowiada.';});}
E('o').onclick=function(){load();scrollTo(0,0);};
E('c').onclick=function(){if(confirm('Usunąć wszystkie zapisane surowe dane?'))fetch('/nierozpoznane/wyczysc',{method:'POST',headers:{'X-GW-OTA':'1'}}).then(function(r){if(!r.ok)throw 0;load();scrollTo(0,0);}).catch(function(){alert('Nie udało się wyczyścić.');});};
load();
</script></body></html>)html";

// Składa odpowiedź po kawałku, żeby nie zajmować zwykłej pamięci
class Reply {
 public:
  explicit Reply(const char *type, const char *file = nullptr) {
    webSendStart();
    web->sendHeader("Cache-Control", "no-store");
    if (file) {
      char h[64];
      snprintf(h, sizeof(h), "attachment; filename=\"%s\"", file);
      web->sendHeader("Content-Disposition", h);
    }
    web->setContentLength(CONTENT_LENGTH_UNKNOWN);
    web->send(200, type, "");
  }
  ~Reply() {
    flush();
    if (ok) web->sendContent("");
  }
  void add(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
    if (sizeof(buf) - used < 200) flush();
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf + used, sizeof(buf) - used, fmt, args);
    va_end(args);
    if (n > 0) used = min(used + n, sizeof(buf) - 1);
  }
  void hex(const uint8_t *d, int len) {
    for (int i = 0; i < len; i++) add("%02X", d[i]);
  }
  void flush() {
    if (ok && used) ok = webSend(web, buf, used);
    used = 0;
  }
  bool ok = true;

 private:
  char buf[1024];
  size_t used = 0;
};

// Kopia grupy, żeby wysyłanie strony nie wstrzymywało odbioru
bool snapshot(int band, int i) {
  Locked l(200);
  const RawStore &s = store[band];
  if (!l.ok || i < 0 || i >= s.max || !s.groups[i].uid) return false;
  *copyGroup = s.groups[i];
  memcpy(copyData, s.at(i, 0), static_cast<size_t>(kRawKeep) * s.entryBytes);
  return true;
}

// Wpisy kopii od najnowszego; zwraca ich liczbę
int ordered(int *out) {
  int n = 0;
  for (int k = 0; k < kRawKeep; k++) {
    if (copyGroup->e[k].repeats) out[n++] = k;
  }
  std::sort(out, out + n, [](int a, int b) {
    return copyGroup->e[a].last > copyGroup->e[b].last;
  });
  return n;
}

const uint16_t *copyPulses(int k) {
  return reinterpret_cast<const uint16_t *>(copyData + k * kSize[B433].entry);
}

void sendList() {
  Reply r("application/json; charset=utf-8");
  r.add("{\"keep\":%d,\"kb\":%u,\"free\":%u,\"noise\":%lu,\"g\":[", kRawKeep,
        lock ? static_cast<unsigned>(kTotal / 1024) : 0,
        static_cast<unsigned>(ESP.getFreePsram() / 1024),
        static_cast<unsigned long>(noise));
  bool any = false;
  for (int b = 0; b < kBands; b++) {
    for (int i = 0; i < store[b].max && r.ok; i++) {
      if (!snapshot(b, i)) continue;
      const RawGroup &g = *copyGroup;
      int order[kRawKeep];
      int n = ordered(order);
      r.add("%s{\"b\":%d,\"u\":%lu,\"h\":%lu,\"l\":%lu,\"r\":%d,",
            any ? "," : "", b, static_cast<unsigned long>(g.uid),
            static_cast<unsigned long>(g.hits),
            static_cast<unsigned long>(upS() - g.last),
            n ? g.e[order[0]].rssi : 0);
      any = true;
      if (b == B433) {
        r.add("\"w\":%u,\"p\":[", g.shape.row);
        for (int k = 0; k < g.shape.np; k++) {
          r.add(k ? ",%u" : "%u", g.shape.p[k]);
        }
        r.add("],\"g\":[");
        for (int k = 0; k < g.shape.ng; k++) {
          r.add(k ? ",%u" : "%u", g.shape.g[k]);
        }
        r.add("]}");
      } else {
        r.add("\"k\":\"%s\",\"n\":\"%s\"}", g.key, g.note);
      }
    }
  }
  r.add("]}");
}

void sendEntries() {
  uint32_t uid = strtoul(web->arg("u").c_str(), nullptr, 10);
  int band = -1;
  for (int b = 0; b < kBands && band < 0; b++) {
    int i;
    {
      Locked l(200);
      i = l.ok ? store[b].findUid(uid) : -1;
    }
    // Po zwolnieniu blokady miejsce mogło dostać inne urządzenie
    if (i >= 0 && snapshot(b, i) && copyGroup->uid == uid) band = b;
  }
  if (band < 0) {
    web->send(404, "text/plain; charset=utf-8", "Nie ma takich danych.");
    return;
  }
  Reply r("application/json; charset=utf-8");
  int order[kRawKeep];
  int n = ordered(order);
  uint32_t now = upS();
  r.add("{\"e\":[");
  for (int o = 0; o < n && r.ok; o++) {
    int k = order[o];
    const RawEntry &e = copyGroup->e[k];
    r.add("%s{\"a\":%lu,\"z\":%lu,\"n\":%lu,\"r\":%d,\"d\":%lu,",
          o ? "," : "", static_cast<unsigned long>(now - e.first),
          static_cast<unsigned long>(now - e.last),
          static_cast<unsigned long>(e.repeats), e.rssi,
          static_cast<unsigned long>(e.durMs));
    if (band == B433) {
      const uint16_t *p = copyPulses(k);
      r.add("\"p\":[");
      for (int i = 0; i < e.len / 2; i++) r.add(i ? ",%u" : "%u", p[i]);
      r.add("]}");
    } else {
      r.add("\"x\":\"");
      r.hex(copyData + k * kSize[band].entry, e.len);
      r.add("\"}");
    }
  }
  r.add("]}");
}

void stamp(char *out, size_t size, uint32_t atS) {
  uint32_t ago = upS() - atS;
  time_t t = time(nullptr);
  struct tm tm;
  if (t > 1700000000) {
    t -= ago;
    if (localtime_r(&t, &tm)) {
      strftime(out, size, "%Y-%m-%d %H:%M:%S", &tm);
      return;
    }
  }
  snprintf(out, size, "%lu s od startu", static_cast<unsigned long>(atS));
}

// Format plików .ook: rtl_433 -r 433.ook. Z "u" tylko jeden sygnał.
void sendOok() {
  uint32_t uid = strtoul(web->arg("u").c_str(), nullptr, 10);
  Reply r("text/plain; charset=utf-8", "433.ook");
  r.add(";pulse data\n;version 1\n;timescale 1us\n");
  for (int i = 0; i < store[B433].max && r.ok; i++) {
    if (!snapshot(B433, i) || (uid && copyGroup->uid != uid)) continue;
    int order[kRawKeep];
    int n = ordered(order);
    for (int o = 0; o < n && r.ok; o++) {
      const RawEntry &e = copyGroup->e[order[o]];
      const uint16_t *p = copyPulses(order[o]);
      char when[32];
      stamp(when, sizeof(when), e.last);
      r.add(";sygnal %lu, %s, %d dBm, powtorzen %lu\n",
            static_cast<unsigned long>(copyGroup->uid), when, e.rssi,
            static_cast<unsigned long>(e.repeats));
      r.add(";ook %d pulses\n;freq1 433920000\n", e.len / 4);
      for (int k = 0; k < e.len / 4; k++) {
        r.add("%u %u\n", p[2 * k], p[2 * k + 1]);
      }
      r.add(";end\n");
    }
  }
}

void sendText() {
  Reply r("text/plain; charset=utf-8", "868-ble.txt");
  r.add("# data\todbiorów\tdBm\tdane szesnastkowo\n");
  for (int b = B868; b <= BBLE; b++) {
    for (int i = 0; i < store[b].max && r.ok; i++) {
      if (!snapshot(b, i)) continue;
      r.add("\n# %s %s, %s\n", b == B868 ? "868 MHz" : "Bluetooth",
            copyGroup->key, copyGroup->note);
      int order[kRawKeep];
      int n = ordered(order);
      for (int o = 0; o < n && r.ok; o++) {
        const RawEntry &e = copyGroup->e[order[o]];
        char when[32];
        stamp(when, sizeof(when), e.last);
        r.add("%s\t%lu\t%d\t", when, static_cast<unsigned long>(e.repeats),
              e.rssi);
        r.hex(copyData + order[o] * kSize[b].entry, e.len);
        r.add("\n");
      }
    }
  }
}

void handleClear() {
  if (!otaFromOurPage()) {
    web->send(403, "text/plain; charset=utf-8", "Niedozwolone żądanie.");
    return;
  }
  Locked l(1000);
  if (l.ok) {
    for (RawStore &s : store) s.clear();
    noise = 0;
  }
  web->send(l.ok ? 200 : 503, "text/plain; charset=utf-8", l.ok ? "OK" : "");
}

}  // namespace

void rawLogBegin() {
  uint8_t *mem = nullptr;
  if (ESP.getFreePsram() >= kTotal + kLeaveFree) {
    mem = static_cast<uint8_t *>(
        heap_caps_calloc(1, kTotal, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  SemaphoreHandle_t m = mem ? xSemaphoreCreateMutex() : nullptr;
  if (!m) {
    heap_caps_free(mem);
    logEvent(LogLevel::Normal, "Za mało PSRAM na surowe dane nierozpoznanych");
    return;
  }
  for (int b = 0; b < kBands; b++) {
    store[b].attach(mem, kSize[b].groups, kSize[b].entry);
    store[b].nextUid = 1 + b;  // numery różne we wszystkich pasmach
    store[b].uidStep = kBands;
    mem += storeBytes(b);
  }
  copyGroup = reinterpret_cast<RawGroup *>(mem);
  copyData = mem + sizeof(RawGroup);
  pulses = reinterpret_cast<uint16_t *>(mem + kCopyBytes);
  lock = m;
}

void rawNote433(const int *pulse, const int *gap, int n, int rssi,
                uint32_t durMs) {
  if (!lock || n < kRawMinPulses) return;
  n = min(n, kRawPulses);
  for (int i = 0; i < n; i++) {
    pulses[2 * i] = rawClip(pulse[i]);
    pulses[2 * i + 1] = rawClip(gap[i]);
  }
  PulseShape shape;
  if (!rawShape(pulses, n, pulses + 2 * kRawPulses, &shape)) {
    noise = noise + 1;
    return;
  }
  Locked l(100);
  if (!l.ok) return;
  RawStore &s = store[B433];
  uint32_t now = upS();
  int i = s.findShape(shape);
  if (i < 0) {
    i = s.create("", now);
    if (i < 0) return;
    s.groups[i].shape = shape;
  }
  s.add(i, reinterpret_cast<const uint8_t *>(pulses), n * 4, now, rssi, durMs,
        0, rawSamePulses);
}

void rawNote868(const uint8_t *f, int len, int rssi) {
  if (!lock || len < 11) return;
  uint16_t man = f[2] | f[3] << 8;
  char key[24];
  snprintf(key, sizeof(key), "%c%c%c %02X%02X%02X%02X",
           'A' - 1 + (man >> 10 & 31), 'A' - 1 + (man >> 5 & 31),
           'A' - 1 + (man & 31), f[7], f[6], f[5], f[4]);
  // Kody spoza liter dałyby znaki, które psują JSON
  for (int i = 0; i < 3; i++) {
    if (key[i] < 'A' || key[i] > 'Z') key[i] = '?';
  }
  // Odbiornik nie może długo czekać, bo zgubi następną ramkę
  Locked l(20);
  if (!l.ok) return;
  RawStore &s = store[B868];
  uint32_t now = upS();
  int i = s.find(key);
  if (i < 0) i = s.create(key, now);
  if (i < 0) return;
  snprintf(s.groups[i].note, sizeof(s.groups[i].note),
           "typ %02X (%s), wersja %02X, CI %02X", f[9], meterType(f[9]), f[8],
           f[10]);
  s.add(i, f, len, now, rssi, 0, 0, rawSameBytes);
}

void rawNoteBle(const char *rawKey, const char *name, const char *why,
                const uint8_t *payload, int len, int rssi) {
  if (!lock || len <= 0) return;
  char key[24], clean[32], about[40];
  plainCopy(key, sizeof(key), rawKey);
  plainCopy(clean, sizeof(clean), name);
  plainCopy(about, sizeof(about), why);
  Locked l(100);
  if (!l.ok) return;
  RawStore &s = store[BBLE];
  uint32_t now = upS();
  int i = s.find(key);
  if (i < 0) i = s.create(key, now);
  if (i < 0) return;
  RawGroup &g = s.groups[i];
  if (!g.note[0] || clean[0] || about[0]) {
    snprintf(g.note, sizeof(g.note), "%s%s%s", clean[0] ? clean : "bez nazwy",
             about[0] ? ", " : "", about);
  }
  s.add(i, payload, len, now, rssi, 0, 5, rawSameBytes);
}

void rawForgetBle(const char *mac) {
  Locked l(100);
  if (l.ok) store[BBLE].remove(store[BBLE].find(mac));
}

int rawDeviceCount() {
  Locked l(20);
  int n = 0;
  for (int b = 0; l.ok && b < kBands; b++) n += store[b].used();
  return n;
}

void rawPageBegin(WebServer *server) {
  web = server;
  web->on("/nierozpoznane", HTTP_GET, []() {
    web->sendHeader("Cache-Control", "no-store");
    web->send_P(200, "text/html; charset=utf-8", kPage, sizeof(kPage) - 1);
  });
  web->on("/nierozpoznane/dane", HTTP_GET, sendList);
  web->on("/nierozpoznane/wpisy", HTTP_GET, sendEntries);
  web->on("/nierozpoznane/433.ook", HTTP_GET, sendOok);
  web->on("/nierozpoznane/868-ble.txt", HTTP_GET, sendText);
  web->on("/nierozpoznane/wyczysc", HTTP_POST, handleClear);
}

}  // namespace Gw
