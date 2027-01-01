// SPDX-License-Identifier: GPL-3.0-or-later
#include "scanner.h"

#include <Arduino.h>
// Najpierw rtl_433_ESP.h: odsłania rejestry radia (RADIOLIB_LOW_LEVEL)
#include <rtl_433_ESP.h>
#include <RadioLib.h>
#include <SPI.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>

#include "event_log.h"
#include "link_log.h"
#include "ota.h"
#include "rf_receiver.h"
#include "scan_math.h"
#include "tx433.h"
#include "wmbus_receiver.h"

// Obiekty z rtl_433_ESP.cpp; blokada SPI działa tylko w obrębie jednego
extern SPIClass newSPI;
extern CC1101 radio;

namespace Gw {
namespace {

struct Signal {
  uint32_t khz;
  uint32_t hits;   // osobne nadania
  uint32_t lastMs;
  uint16_t onOff;  // ile razy moc skakała (OOK) albo była stała (FSK)
  uint16_t steady;
  uint16_t noisy;  // ile razy okazał się szerokim zakłóceniem
  uint32_t noisyMs;
  int8_t maxDbm;
};
// Częściej zakłócenie niż osobny nadajnik: nie pokazywać
bool isNoise(const Signal &s) { return s.noisy >= s.hits; }
constexpr int kSignals = 24;
constexpr uint32_t kSameKhz = 120;  // tyle różnicy to nadal ten sam nadajnik
constexpr uint32_t kListenMs = 10 * 60000UL;

enum class Mode : uint8_t { Idle, Scan, Listen };
struct Result {
  ScanRange range;
  int bins;
  int count;
  uint32_t sweeps;
  uint32_t noisySweeps;  // przejścia z szerokim zakłóceniem
  uint32_t noisyMs;
  int noisyDbm;
  Signal sig[kSignals];
  int16_t floor16[kScanBinsMax];
  int8_t maxDbm[kScanBinsMax];
};

WebServer *web = nullptr;
Result *res = nullptr;  // PSRAM, zostaje do następnego skanu
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
volatile Mode mode = Mode::Idle;
volatile bool stop = false;
volatile bool uses433 = false;
uint32_t startMs = 0;
uint32_t lengthMs = 0;
uint32_t listenKhz = 0;
const char *volatile problem = "";

// ---- CC1101 bezpośrednio przez SPI, ten sam kod dla obu modułów

const SPISettings kSpi(4000000, MSBFIRST, SPI_MODE0);
constexpr uint8_t kSaved = 0x2F;  // rejestry 0x00-0x2E

class Chip {
 public:
  explicit Chip(int pin) : cs(pin) {}

  uint8_t read(uint8_t addr) {  // 0x80 = odczyt, 0xC0 = rejestr stanu
    begin();
    newSPI.transfer(addr);
    uint8_t v = newSPI.transfer(0);
    end();
    return v;
  }
  void write(uint8_t addr, uint8_t v) {
    begin();
    newSPI.transfer(addr);
    newSPI.transfer(v);
    end();
  }
  void strobe(uint8_t cmd) {
    begin();
    newSPI.transfer(cmd);
    end();
  }
  void save() {
    begin();
    newSPI.transfer(0xC0);
    for (auto &r : regs) r = newSPI.transfer(0);
    end();
  }
  void restore() {
    strobe(0x36);
    begin();
    newSPI.transfer(0x40);
    for (uint8_t r : regs) newSPI.transfer(r);
    end();
    strobe(0x3A);
    strobe(0x34);
  }

  // Odbiór samej mocy: bez synchronizacji i bez kolejki danych.
  // GDO0 stale w stanie niskim, żeby nie wywoływał przerwań
  bool setup() {
    static const uint8_t kCfg[][2] = {
        {0x00, 0x2E}, {0x02, 0x2F}, {0x07, 0x00}, {0x08, 0x32}, {0x0B, 0x06},
        {0x0C, 0x00}, {0x11, 0x93}, {0x12, 0x30}, {0x13, 0x02}, {0x14, 0xF8},
        {0x15, 0x44}, {0x17, 0x30}, {0x18, 0x18}, {0x19, 0x16}, {0x1B, 0x03},
        {0x1C, 0x40}, {0x1D, 0x90}, {0x21, 0xB6}, {0x22, 0x10}, {0x23, 0xE9},
        {0x24, 0x0A}, {0x25, 0x00}, {0x26, 0x1F}, {0x2C, 0x81}, {0x2D, 0x35},
        {0x2E, 0x0B}};
    strobe(0x36);
    for (const auto &c : kCfg) write(c[0], c[1]);
    return read(0x80 | 0x11) == 0x93 && read(0x80 | 0x08) == 0x32;
  }
  void wide() { bandwidth(0x4C, 300); }    // 406 kHz
  void narrow() { bandwidth(0xCC, 600); }  // 102 kHz

  int measure(uint32_t khz) {
    tune(khz);
    return power();
  }
  void tune(uint32_t khz) {
    uint32_t w = freqWord(khz + offsetKhz);
    strobe(0x36);
    write(0x0D, w >> 16);
    write(0x0E, w >> 8);
    write(0x0F, w);
    strobe(0x34);
    uint32_t t = micros();  // strojenie trwa ok. 0,8 ms
    while ((read(0xF5) & 0x1F) != 13 && micros() - t < 2000) {
      delayMicroseconds(50);
    }
    delayMicroseconds(settleUs);
  }
  int power() { return rssiDbm(read(0xF4)); }

  int offsetKhz = 0;

 private:
  void begin() {
    newSPI.beginTransaction(kSpi);
    digitalWrite(cs, LOW);
    uint32_t t = micros();
    while (digitalRead(RF_MODULE_MISO) && micros() - t < 1000) {
    }
  }
  void end() {
    digitalWrite(cs, HIGH);
    newSPI.endTransaction();
  }
  void bandwidth(uint8_t mdmcfg4, int us) {
    strobe(0x36);
    write(0x10, mdmcfg4);
    settleUs = us;
  }

  const int cs;
  int settleUs = 300;
  uint8_t regs[kSaved] = {};
};

// ---- Skan

void addSignal(uint32_t khz, int dbm, SignalKind kind) {
  uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  Signal *s = nullptr;
  for (int i = 0; i < res->count && !s; i++) {
    uint32_t a = res->sig[i].khz;
    if ((a > khz ? a - khz : khz - a) <= kSameKhz) s = &res->sig[i];
  }
  if (!s) {
    if (res->count < kSignals) {
      s = &res->sig[res->count++];
    } else {  // pełna lista: zakłócenie albo najsłabszy ustępuje miejsca
      s = &res->sig[0];
      for (Signal &g : res->sig) {
        if (isNoise(g) != isNoise(*s) ? isNoise(g) : g.maxDbm < s->maxDbm) {
          s = &g;
        }
      }
      if (!isNoise(*s) && s->maxDbm >= dbm) s = nullptr;
    }
  }
  if (s && (!s->hits || (s->khz > khz ? s->khz - khz : khz - s->khz) >
                            kSameKhz)) {
    *s = Signal();
    s->khz = khz;
    s->maxDbm = -128;
  }
  if (s) {
    if (!s->hits || now - s->lastMs > 500) s->hits++;
    s->lastMs = now;
    if (dbm > s->maxDbm) {  // najmocniejszy pomiar ma najlepszą częstotliwość
      s->maxDbm = dbm;
      s->khz = khz;
    }
    if (kind == SignalKind::OnOff) s->onOff++;
    if (kind == SignalKind::Steady) s->steady++;
  }
  portEXIT_CRITICAL(&mux);
}

void addNoise(uint32_t khz, int dbm) {
  uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  if (!res->noisyMs || dbm > res->noisyDbm) res->noisyDbm = dbm;
  res->noisyMs = now;
  for (int i = 0; i < res->count; i++) {
    Signal &s = res->sig[i];
    if ((s.khz > khz ? s.khz - khz : khz - s.khz) > kSameKhz) continue;
    if (!s.noisy || now - s.noisyMs > 500) s.noisy++;
    s.noisyMs = now;
  }
  portEXIT_CRITICAL(&mux);
}

int noisyPercent() {  // każdy ślad zakłóceń to co najmniej 1 %
  uint32_t all = res->sweeps;
  return all ? min<uint32_t>(100, (res->noisySweeps * 100 + all - 1) / all) : 0;
}

int realSignals() {
  int n = 0;
  for (int i = 0; i < res->count; i++) n += !isNoise(res->sig[i]);
  return n;
}

// Dokładna częstotliwość i rodzaj sygnału, który właśnie nadaje
// Zwraca true, gdy moc jest rozlana szeroko
bool lookCloser(Chip &chip, uint32_t khz, int *best, uint32_t *bestKhz) {
  int16_t near[kLookPoints];
  chip.narrow();
  *best = -128;
  for (int i = 0; i < kLookPoints; i++) {
    uint32_t f = khz + (i - kLookPoints / 2) * kLookStepKhz;
    near[i] = -200;
    if (!chipCanTune(f)) continue;
    int dbm = chip.measure(f);
    for (int k = 0; k < 3; k++) {  // OOK: nie trafić akurat w przerwę
      delayMicroseconds(250);
      dbm = max(dbm, chip.power());
    }
    if (dbm > *best) {
      *best = dbm;
      *bestKhz = f;
    }
    near[i] = dbm;
  }
  return isSpread(near, kLookPoints);
}

// Czy teraz głośno jest też na odległych częstotliwościach. Każdą słucha
// 11 ms, bo zakłócenia z sieci 230 V powtarzają się co 10 ms
bool loudElsewhere(Chip &chip, int bin, int signalDbm) {
  int loud = 0;
  chip.wide();
  for (int k = 0; k < kProbes && loud < 2; k++) {
    int p = probeBin(bin, res->bins, k);
    int dbm = chip.measure(res->range.loKhz + p * kScanStepKhz);
    for (uint32_t t = micros(); micros() - t < 11000;) {
      dbm = max(dbm, chip.power());
      delayMicroseconds(100);
    }
    if (isProbeLoud(res->floor16[p], dbm, signalDbm)) loud++;
  }
  return loud >= 2;
}

SignalKind sampleKind(Chip &chip, uint32_t khz, int peak) {
  int8_t s[60];
  chip.tune(khz);
  for (auto &v : s) {
    v = chip.power();
    delayMicroseconds(200);
  }
  return signalKind(s, 60, peak);
}

void sweep(Chip &chip) {
  static int strongDbm = -128;
  static uint32_t strongMs = 0;
  const ScanRange r = res->range;
  chip.wide();
  bool noisy = false;
  uint32_t noisyMs = 0;
  int noisyDbm = -128;
  int skip = -1;  // sąsiednie kroki tego samego silnego sygnału
  for (int i = 0; i < res->bins && !stop; i++) {
    uint32_t khz = r.loKhz + i * kScanStepKhz;
    int dbm = chip.measure(khz);
    bool learning = res->sweeps < 4;
    if (!res->sweeps) res->floor16[i] = dbm * 16;
    bool hit = !learning && isHit(res->floor16[i], dbm);
    const int floor16 = res->floor16[i];
    res->floor16[i] = nextFloor(res->floor16[i], dbm);
    if (dbm > res->maxDbm[i]) res->maxDbm[i] = dbm;
    // To samo zakłócenie na kolejnych krokach: nie badać każdego osobno
    if (noisy && millis() - noisyMs < 100 && dbm < noisyDbm + 10) hit = false;
    if (hit && i > skip && !isEcho(dbm, strongDbm, millis() - strongMs)) {
      int best;
      uint32_t at = khz;
      bool spread = lookCloser(chip, khz, &best, &at);
      vTaskDelay(1);
      if (isConfirmed(floor16, dbm, best)) {
        SignalKind kind =
            spread ? SignalKind::Unknown : sampleKind(chip, at, best);
        if (spread || loudElsewhere(chip, i, best)) {
          addNoise(at, best);
          noisy = true;
          noisyMs = millis();
          noisyDbm = best;
        } else {
          addSignal(at, best, kind);
          if (best >= strongDbm || millis() - strongMs > 300) {
            strongDbm = best;
            strongMs = millis();
          }
        }
      }
      chip.wide();
      vTaskDelay(1);
      skip = i + 2;
    }
    if (i % 8 == 7) vTaskDelay(1);
  }
  if (noisy) res->noisySweeps++;
  res->sweeps++;
  vTaskDelay(1);
}

bool timeLeft() { return !stop && millis() - startMs < lengthMs; }

void scanWith(Chip &chip) {
  chip.save();
  if (chip.setup()) {
    while (timeLeft()) sweep(chip);
  } else {
    problem = "Moduł radiowy nie odpowiada.";
  }
  chip.restore();
}

void tune433(float mhz) {
  rtl_433_ESP::spiTake(portMAX_DELAY);
  radio.setFrequency(mhz);
  radio.SPIsendCommand(RADIOLIB_CC1101_CMD_RX);
  rtl_433_ESP::spiGive();
}

void task(void *) {
  if (mode == Mode::Listen) {
    tune433(listenKhz / 1000.0f);
    while (timeLeft()) vTaskDelay(pdMS_TO_TICKS(100));
    tune433(RF_MODULE_FREQUENCY);
    logEvent(LogLevel::Normal, "Nasłuch zakończony, znów 433,92 MHz");
  } else if (uses433) {
    Chip chip(RF_MODULE_CS);
    rtl_433_ESP::disableReceiver();
    // Zadanie biblioteki może jeszcze kończyć odczyt. Blokady nie wolno
    // trzymać przez cały skan: gdyby to zadanie na nią czekało, skaner
    // przejąłby jego wyższy priorytet i zatrzymał loop(). Przed nadawaniem
    // chroni scanRelease433().
    vTaskDelay(pdMS_TO_TICKS(20));
    rtl_433_ESP::spiTake(portMAX_DELAY);
    rtl_433_ESP::spiGive();
    scanWith(chip);
    rtl_433_ESP::enableReceiver();
  } else {
    Chip chip(WMBUS_CS);
    // Poprawka kwarcu, której odbiornik nauczył się na liczniku
    chip.offsetKhz = wmbusReceiver.offsetKhz();
    if (wmbusReceiver.pause(true)) {
      scanWith(chip);
    } else {
      problem = "Odbiornik 868 MHz jest zajęty, spróbuj ponownie.";
    }
    wmbusReceiver.pause(false);
  }
  if (mode == Mode::Scan) {
    logEvent(LogLevel::Normal,
             "Skaner: koniec, znalezione sygnały: %d, szerokie zakłócenia: "
             "%d %% przejść",
             realSignals(), noisyPercent());
  }
  uses433 = false;
  mode = Mode::Idle;
  vTaskDelete(nullptr);
}

const char *start(Mode what, uint32_t ms, bool on433) {
  if (mode != Mode::Idle) return "Skaner już pracuje.";
  if (on433 ? !rfReceiver.isRunning() : !wmbusReceiver.isRunning()) {
    return "Tego modułu radiowego nie ma albo nie odpowiada.";
  }
  if (on433 && txBusy()) return "Bramka właśnie nadaje, spróbuj za chwilę.";
  stop = false;
  problem = "";
  startMs = millis();
  lengthMs = ms;
  uses433 = on433;
  mode = what;
  if (xTaskCreatePinnedToCore(task, "gw_scan", 5120, nullptr, 1, nullptr, 1) !=
      pdPASS) {
    uses433 = false;
    mode = Mode::Idle;
    return "Za mało pamięci.";
  }
  return nullptr;
}

const char *startScan(int range, int minutes) {
  if (range < 0 || range >= SCAN_RANGE_COUNT || minutes < 1 || minutes > 15) {
    return "Zły zakres albo czas.";
  }
  if (mode != Mode::Idle) return "Skaner już pracuje.";
  if (!res) {
    res = static_cast<Result *>(heap_caps_calloc(
        1, sizeof(Result), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!res) return "Za mało pamięci.";
  }
  memset(res, 0, sizeof(*res));
  memset(res->maxDbm, -128, sizeof(res->maxDbm));
  res->range = SCAN_RANGES[range];
  res->bins = scanBins(res->range);
  const char *e = start(Mode::Scan, minutes * 60000UL,
                        res->range.radio == ScanRadio::R433);
  if (!e) {
    logEvent(LogLevel::Normal, "Skaner: start, %lu-%lu MHz na %d min",
             static_cast<unsigned long>(res->range.loKhz / 1000),
             static_cast<unsigned long>(res->range.hiKhz / 1000), minutes);
  }
  return e;
}

const char *startListen(uint32_t khz) {
  if (khz < 387000 || khz > 464000) return "Nasłuch działa od 387 do 464 MHz.";
  listenKhz = khz;
  const char *e = start(Mode::Listen, kListenMs, true);
  if (!e) {
    logEvent(LogLevel::Normal, "Nasłuch na %.2f MHz przez 10 min",
             khz / 1000.0);
  }
  return e;
}

// ---- Strona

const char kPage[] = R"html(<!DOCTYPE html><html lang="pl"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Skaner częstotliwości</title><style>
body{font:15px/1.5 Helvetica,Arial,sans-serif;background:#00d151;color:#222;margin:0;padding:20px 10px 70px}
.b{background:#fff;border-radius:10px;padding:12px 16px;max-width:960px;box-sizing:border-box;margin:0 auto 12px}
h3{font-weight:300;font-size:23px;margin:0 0 6px}p{margin:6px 0}small{color:#666;display:block}
button,a,select{font:inherit;box-sizing:border-box;display:block;width:100%;border:0;border-radius:10px;padding:11px 12px;margin:8px 0;background:#000;color:#fff;text-align:center;text-decoration:none;cursor:pointer}
select{background:#fff;color:#222;border:1px solid #ccc;text-align:left}button:disabled{opacity:.4}button.r{background:#c62828}
label{display:block;margin-top:8px}canvas{width:100%;height:160px;display:block}[hidden]{display:none!important}
.s{border-top:1px solid #e6e8eb;padding:8px 0}.s button{width:auto;padding:7px 14px;margin:6px 0 0}
nav{position:fixed;left:0;right:0;bottom:0;z-index:5;background:#00d151;padding:8px 10px}nav a{max-width:960px;margin:0 auto}
</style></head><body><div class="b"><h3>Skaner częstotliwości</h3>
<p id="m">Wczytuję...</p>
<label>Zakres<select id="r"><option value="0">430–440 MHz: piloty i czujniki</option><option value="1">387–464 MHz: szeroko</option><option value="2">300–348 MHz: okolice 315 MHz, słaby odbiór</option><option value="3">863–870 MHz: liczniki, czujniki, alarmy</option><option value="4">779–928 MHz: szeroko</option></select></label>
<label>Czas<select id="t"><option value="1">1 minuta</option><option value="5" selected>5 minut</option><option value="15">15 minut</option></select></label>
<button id="go">Zacznij skan</button><button id="st" class="r" hidden>Zatrzymaj</button>
<small>W czasie skanu wybrany moduł nie odbiera swoich urządzeń: 433 pilotów i czujników, 868 licznika wody. Naciśnięcia pilota przepadną. Drugi moduł i Bluetooth działają. Gdy Supla każe nadać na 433 MHz, skan się przerwie.</small></div>
<div class="b" id="w" hidden><h3 id="h"></h3><canvas id="c"></canvas><small>Jasne: tło. Ciemne: najmocniejszy odbiór od początku skanu.</small><div id="l"></div></div>
<div class="b"><h3>Jak to czytać</h3><p>Skaner pokazuje, że coś nadaje, na jakiej częstotliwości i jak mocno. Nie mówi, co to jest. Czujnik nadający raz na minutę łatwo przeoczyć, zwłaszcza w szerokim zakresie, więc skanuj dłużej.</p>
<p>„Nasłuchuj” przestawia odbiornik 433 na wybraną częstotliwość na 10 minut. Rozpoznane urządzenia pojawią się w panelu, a inne na stronie nierozpoznanych. Działa tylko dla sygnałów typu OOK.</p>
<small>Sygnały ciągłe często wytwarza sama elektronika bramki. Szerokie zakresy wychodzą poza pasmo anten, więc odbiór jest tam słabszy.</small></div>
<nav><a href="/nierozpoznane">Nierozpoznane urządzenia</a></nav><script>
function E(i){return document.getElementById(i);}
function el(t,x){var e=document.createElement(t);if(x!==undefined)e.textContent=x;return e;}
function mhz(k){return(k/1000).toFixed(2).replace('.',',')+' MHz';}
function ago(s){return s<60?s+' s temu':Math.round(s/60)+' min temu';}
function hint(k){var h=[[433920,150,'zwykłe pasmo pilotów i czujników, bramka odbiera je na co dzień'],[433420,120,'tak nadają piloty Somfy RTS'],[868950,200,'liczniki wM-Bus, bramka odbiera je na co dzień'],[868300,250,'częste dla czujników, stacji pogody i alarmów'],[869525,150,'LoRa i urządzenia dużej mocy'],[315000,400,'urządzenia na rynek USA'],[446000,110,'krótkofalówki PMR']];
for(var i=0;i<h.length;i++)if(Math.abs(k-h[i][0])<=h[i][1])return h[i][2];return'';}
var timer=0;
function draw(j){var c=E('c'),d=window.devicePixelRatio||1,W=c.clientWidth,H=160;c.width=W*d;c.height=H*d;var x=c.getContext('2d');x.scale(d,d);var n=j.f.length,y=function(v){return Math.max(0,Math.min(H-18,(-20-v)/100*(H-18)));};
for(var i=0;i<n;i++){var a=i*W/n,w=Math.max(1,W/n-(W/n>3?1:0));if(j.x[i]>-128){x.fillStyle='#1b5e20';x.fillRect(a,y(j.x[i]),w,H-18-y(j.x[i]));}x.fillStyle='#a5d6a7';x.fillRect(a,y(j.f[i]),w,H-18-y(j.f[i]));}
x.fillStyle='#666';x.font='12px Arial';x.textBaseline='bottom';x.textAlign='left';x.fillText(j.lo/1000+' MHz',0,H);x.textAlign='center';x.fillText((j.lo+j.hi)/2000+' MHz',W/2,H);x.textAlign='right';x.fillText(j.hi/1000+' MHz',W,H);}
// Nadaje bez przerwy: tło dużo wyższe niż w reszcie zakresu
function steady(j){var s=j.f.slice().sort(function(a,b){return a-b;}),m=s[s.length>>1],o=[];j.f.forEach(function(v,i){if(v>=m+10&&v>=(j.f[i-1]||-200)&&v>(j.f[i+1]||-200))o.push({k:j.lo+i*j.st,r:v});});return o;}
function show(j){E('w').hidden=!j.f.length;if(!j.f.length)return;E('h').textContent='Wynik: '+j.lo/1000+'–'+j.hi/1000+' MHz';draw(j);var l=E('l');l.textContent='';
if(j.bp){var q=el('div');q.className='s';q.appendChild(el('b','Szerokie zakłócenia'));q.appendChild(el('small','w '+j.bp+' % przejść przez zakres, najmocniej '+j.br+' dBm, ostatnie '+ago(j.ba)));q.appendChild(el('small','Głośno na wielu częstotliwościach naraz. Zwykle to zasilacz albo inna elektronika w pobliżu, a nie pilot czy czujnik. Procent pozwala porównać skany tego samego zakresu, np. z innym zasilaczem.'));l.appendChild(q);}
j.s.sort(function(a,b){return b.r-a.r;}).forEach(function(s){var d=el('div');d.className='s';d.appendChild(el('b',mhz(s.k)));
d.appendChild(el('small',s.r+' dBm, nadań: '+s.n+', ostatnie '+ago(s.a)+', '+(s.o>s.c?'raczej OOK (moc skacze)':s.c>s.o?'raczej FSK (stała moc)':'rodzaj nieustalony')));
var h=hint(s.k);if(h)d.appendChild(el('small',h));
if(s.k>=387000&&s.k<=464000&&Math.abs(s.k-433920)>150){var b=el('button','Nasłuchuj');b.disabled=j.m>0;b.onclick=function(){post({a:'nasluch',k:s.k});};d.appendChild(b);}l.appendChild(d);});
steady(j).forEach(function(s){var d=el('div');d.className='s';d.appendChild(el('b','ok. '+mhz(s.k)));d.appendChild(el('small',s.r+' dBm, nadaje bez przerwy; może to być zakłócenie z elektroniki'));l.appendChild(d);});
if(!l.children.length)l.appendChild(el('p',j.m===1?'Na razie cisza.':'Nic nie znaleziono.'));}
function load(){clearTimeout(timer);return fetch('/skaner/dane',{cache:'no-store'}).then(function(r){if(!r.ok)throw 0;return r.json();}).then(function(j){
var z=Math.floor(j.t/60)+':'+('0'+j.t%60).slice(-2);E('m').textContent=j.m===1?'Skanuję, zostało '+z+'. Przejść przez zakres: '+j.w+'.':j.m===2?'Nasłuch na '+mhz(j.k)+', zostało '+z+'.':j.e||'Gotowy.';
E('go').disabled=E('r').disabled=E('t').disabled=j.m>0;E('st').hidden=!j.m;show(j);if(j.m)timer=setTimeout(load,2000);}).catch(function(){E('m').textContent='Bramka nie odpowiada.';timer=setTimeout(load,4000);});}
function post(d){fetch('/skaner',{method:'POST',headers:{'X-GW-OTA':'1'},body:new URLSearchParams(d)}).then(function(r){return r.text().then(function(t){if(!r.ok){alert(t);}setTimeout(load,d.a==='stop'?700:200);});}).catch(function(){alert('Bramka nie odpowiada.');});}
E('go').onclick=function(){post({a:'start',r:E('r').value,t:E('t').value});};E('st').onclick=function(){post({a:'stop'});};
load();
</script></body></html>)html";

void sendData() {
  const Mode m = mode;
  uint32_t now = millis();
  uint32_t gone = now - startMs;
  uint32_t left = m != Mode::Idle && gone < lengthMs ? (lengthMs - gone) / 1000
                                                     : 0;
  String s;
  s.reserve(6144);
  char t[240];
  snprintf(t, sizeof(t),
           "{\"m\":%d,\"t\":%lu,\"k\":%lu,\"e\":\"%s\",\"w\":%lu,\"lo\":%lu,"
           "\"hi\":%lu,\"st\":%lu,\"bp\":%d,\"br\":%d,\"ba\":%lu,\"s\":[",
           static_cast<int>(m), static_cast<unsigned long>(left),
           static_cast<unsigned long>(listenKhz), problem,
           static_cast<unsigned long>(res ? res->sweeps : 0),
           static_cast<unsigned long>(res ? res->range.loKhz : 0),
           static_cast<unsigned long>(res ? res->range.hiKhz : 0),
           static_cast<unsigned long>(kScanStepKhz), res ? noisyPercent() : 0,
           res ? res->noisyDbm : 0,
           static_cast<unsigned long>(res ? (now - res->noisyMs) / 1000 : 0));
  s += t;
  bool first = true;
  for (int i = 0; res && i < kSignals; i++) {
    portENTER_CRITICAL(&mux);
    bool used = i < res->count;
    Signal g = res->sig[i];
    portEXIT_CRITICAL(&mux);
    if (!used) break;
    if (isNoise(g)) continue;
    snprintf(t, sizeof(t),
             "%s{\"k\":%lu,\"r\":%d,\"n\":%lu,\"a\":%lu,\"o\":%u,\"c\":%u}",
             first ? "" : ",", static_cast<unsigned long>(g.khz), g.maxDbm,
             static_cast<unsigned long>(g.hits),
             static_cast<unsigned long>((now - g.lastMs) / 1000), g.onOff,
             g.steady);
    s += t;
    first = false;
  }
  // Pierwsze przejście jeszcze nie ma kompletu danych
  int n = res && res->sweeps ? res->bins : 0;
  s += "],\"f\":[";
  for (int i = 0; i < n; i++) {
    if (i) s += ',';
    s += res->floor16[i] / 16;
  }
  s += "],\"x\":[";
  for (int i = 0; i < n; i++) {
    if (i) s += ',';
    s += static_cast<int>(res->maxDbm[i]);
  }
  s += "]}";
  web->sendHeader("Cache-Control", "no-store");
  web->setContentLength(s.length());
  web->send(200, "application/json; charset=utf-8", "");
  webSendStart();
  webSend(web, s.c_str(), s.length());
}

void handlePost() {
  if (!otaFromOurPage()) {
    web->send(403, "text/plain; charset=utf-8", "Niedozwolone żądanie.");
    return;
  }
  String a = web->arg("a");
  const char *e = nullptr;
  if (a == "start") {
    e = startScan(web->arg("r").toInt(), web->arg("t").toInt());
  } else if (a == "nasluch") {
    e = startListen(web->arg("k").toInt());
  } else {
    stop = true;
  }
  web->send(e ? 409 : 200, "text/plain; charset=utf-8", e ? e : "OK");
}

}  // namespace

bool scanUses433() { return mode != Mode::Idle && uses433; }

bool scanRelease433() {
  if (!scanUses433()) return false;
  stop = true;
  return true;
}

void scanPageBegin(WebServer *server) {
  web = server;
  web->on("/skaner", HTTP_GET, []() {
    web->sendHeader("Cache-Control", "no-store");
    web->send_P(200, "text/html; charset=utf-8", kPage, sizeof(kPage) - 1);
  });
  web->on("/skaner", HTTP_POST, handlePost);
  web->on("/skaner/dane", HTTP_GET, sendData);
}

}  // namespace Gw
