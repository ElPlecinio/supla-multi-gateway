// SPDX-License-Identifier: GPL-3.0-or-later
#include "event_log.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include <stdarg.h>
#include <esp_core_dump.h>
#include <string.h>
#include <time.h>

#include "link_log.h"
#include "log_ring.h"
#include "ota.h"

namespace Gw {
namespace {

struct Entry {
  uint32_t epoch;  // 0 = zegar nie był jeszcze ustawiony
  uint32_t upS;
  uint32_t seq;  // kolejność wspólna dla obu zbiorów
  LogLevel level;
  bool earlier;  // sprzed ostatniego restartu
  char text[150];
};

constexpr uint32_t kMagic = 0x474C4F34;
constexpr int kKept = 30;

struct Kept {
  uint32_t magic;
  uint32_t next;
  Entry e[kKept];
};
RTC_NOINIT_ATTR Kept kept;

LogRing<Entry> errors;  // Important: znikają tylko przez nowsze błędy
LogRing<Entry> others;
uint32_t nextSeq = 1;
uint32_t saved = 0;  // ile błędów (errors.count) jest już w pliku

// Błędy leżą też w plikach, więc przetrwają restart i brak prądu. Pełny plik
// staje się starszym, a dotychczasowy starszy znika.
constexpr const char *kFile = "/bledy.bin";
constexpr const char *kOldFile = "/bledy_old.bin";
constexpr size_t kFileMax = 300;  // wpisów w jednym pliku
uint32_t skipped = 0;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
WebServer *web = nullptr;

uint32_t clockNow() {
  time_t t = time(nullptr);
  return t > 1700000000 ? static_cast<uint32_t>(t) : 0;
}

void put(const Entry &e) {  // pod blokadą
  (e.level == LogLevel::Important ? errors : others).put(e);
}

void loadFile(const char *path) {
  File f = LittleFS.open(path, "r");
  if (!f) return;
  Entry e;
  while (f.read(reinterpret_cast<uint8_t *>(&e), sizeof(e)) == sizeof(e)) {
    if (e.level != LogLevel::Important) continue;
    e.text[sizeof(e.text) - 1] = '\0';
    // Fałszywe wpisy z 0.7.17-dev6 i starszych, zasłaniały prawdziwe błędy
    if (strncmp(e.text, "Program stał 0 s", 17) == 0) continue;
    e.earlier = true;
    errors.put(e);
  }
  f.close();
}

// Nadaje kolejność wpisom sprzed restartu: według czasu, a bez czasu tuż za
// poprzednim ze swojego zbioru
void orderEarlier() {
  uint32_t a = errors.oldest(), b = others.oldest();
  uint32_t ta = 0, tb = 0;
  while (a < errors.count || b < others.count) {
    if (a < errors.count && errors.at(a).epoch) ta = errors.at(a).epoch;
    if (b < others.count && others.at(b).epoch) tb = others.at(b).epoch;
    bool first = b >= others.count || (a < errors.count && ta <= tb);
    if (first) {
      errors.data[a++ % errors.cap].seq = nextSeq++;
    } else {
      others.data[b++ % others.cap].seq = nextSeq++;
    }
  }
}

// Dopisuje nowe błędy do pliku
bool saveErrors() {
  size_t size = 0;
  if (File f = LittleFS.open(kFile, "r")) {
    size = f.size();
    f.close();
  }
  if (size % sizeof(Entry) || size >= kFileMax * sizeof(Entry)) {
    LittleFS.remove(kOldFile);
    LittleFS.rename(kFile, kOldFile);
  }
  File f = LittleFS.open(kFile, "a");
  if (!f) return false;
  bool ok = true;
  uint32_t nowEpoch = clockNow();
  uint32_t nowUp = millis() / 1000;
  while (ok && saved < errors.count) {
    portENTER_CRITICAL(&mux);
    if (saved < errors.oldest()) saved = errors.oldest();
    Entry e = errors.at(saved);
    portEXIT_CRITICAL(&mux);
    if (!e.epoch && nowEpoch) e.epoch = nowEpoch - (nowUp - e.upS);
    ok = f.write(reinterpret_cast<const uint8_t *>(&e), sizeof(e)) == sizeof(e);
    if (ok) saved++;
  }
  f.close();
  return ok;
}

void clearLog() {
  if (!otaFromOurPage()) {
    web->send(403, "text/plain; charset=utf-8", "Niedozwolone żądanie.");
    return;
  }
  portENTER_CRITICAL(&mux);
  errors.count = 0;
  others.count = 0;
  saved = 0;
  memset(&kept, 0, sizeof(kept));
  kept.magic = kMagic;
  portEXIT_CRITICAL(&mux);
  skipped = 0;
  LittleFS.remove(kFile);
  LittleFS.remove(kOldFile);
  bool ok = !LittleFS.exists(kFile) && !LittleFS.exists(kOldFile);
  logEvent(LogLevel::Normal, "Dziennik wyczyszczony");
  web->send(ok ? 200 : 500, "text/plain; charset=utf-8",
            ok ? "OK" : "Nie udało się usunąć pliku z błędami.");
}

const char kPage[] =
    "<!DOCTYPE html><html lang=\"pl\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Dziennik bramki</title><style>"
    "body{font:15px/1.5 Helvetica,Arial,sans-serif;background:#00d151;"
    "margin:0;padding:20px 10px 70px}"
    ".b{background:#fff;border-radius:10px;padding:10px 16px;"
    "max-width:960px;box-sizing:border-box;margin:0 auto}h3{font-weight:300;font-size:23px;"
    "margin:4px 0}button{font:inherit;color:#fff;background:#c62828;border:0;"
    "border-radius:10px;padding:11px 12px;width:100%;margin-top:10px}"
    "table{width:100%;border-collapse:collapse;font-size:14px}"
    "td{border-top:1px solid #e6e8eb;padding:5px 6px 5px 0;"
    "vertical-align:top;overflow-wrap:anywhere}td:first-child{"
    "white-space:nowrap;color:#666}.l2{color:#c62828;font-weight:bold}"
    ".l0{color:#666}.hide .l0{display:none}"
    "a{display:block;color:#fff;background:#000;border-radius:10px;"
    "padding:11px 12px;text-align:center;text-decoration:none}"
    "nav{position:fixed;left:0;right:0;bottom:0;z-index:5;padding:8px 10px;"
    "background:#00d151}nav a{max-width:960px;margin:0 auto;"
    "box-sizing:border-box}"
    "</style></head><body><div class=\"b\" id=\"b\"><h3>Dziennik bramki</h3>"
    "<label><input type=\"checkbox\" checked "
    "onchange=\"b.className=this.checked?'b':'b hide'\"> pokaż drobne "
    "zdarzenia</label><table>";

void sendEscaped(String *out, const char *s) {
  for (; *s; s++) {
    switch (*s) {
      case '<': *out += "&lt;"; break;
      case '>': *out += "&gt;"; break;
      case '&': *out += "&amp;"; break;
      default: *out += *s;
    }
  }
}

constexpr size_t kPerPage = 200;

// Strona po 200 wpisów (?od=200 to następne) albo całość jako tekst
void sendLog(bool text) {
  webSendStart();
  size_t from = text ? 0 : strtoul(web->arg("od").c_str(), nullptr, 10);
  if (from >= errors.used() + others.used()) from = 0;
  web->sendHeader("Cache-Control", "no-store");
  web->setContentLength(CONTENT_LENGTH_UNKNOWN);
  web->send(200, text ? "text/plain; charset=utf-8"
                      : "text/html; charset=utf-8", "");
  if (!text && !webSend(web, kPage, sizeof(kPage) - 1)) return;
  String out;
  out.reserve(1400);
  uint32_t nowEpoch = clockNow();
  uint32_t nowUp = millis() / 1000;
  const size_t total = errors.used() + others.used();
  LogCursor<Entry> cursor(errors, others);
  for (size_t i = 0; text || i < from + kPerPage; i++) {
    Entry e;
    bool any = false;
    portENTER_CRITICAL(&mux);
    if (const Entry *p = cursor.next(errors, others)) {
      if (i >= from) e = *p;
      any = true;
    }
    portEXIT_CRITICAL(&mux);
    if (!any) break;
    if (i < from) continue;
    uint32_t t = e.epoch;
    if (!t && !e.earlier && nowEpoch && nowUp >= e.upS) {
      t = nowEpoch - (nowUp - e.upS);
    }
    char when[32];
    time_t tt = t;
    struct tm tm;
    if (t && localtime_r(&tt, &tm)) {
      strftime(when, sizeof(when), "%d.%m %H:%M:%S", &tm);
    } else {
      snprintf(when, sizeof(when), "%lu s od startu",
               static_cast<unsigned long>(e.upS));
    }
    if (text) {
      out += when;
      out += e.level == LogLevel::Important ? "\tBŁĄD\t" : "\t\t";
      out += e.text;
      out += '\n';
    } else {
      out += "<tr class=\"l";
      out += static_cast<int>(e.level);
      out += "\"><td>";
      out += when;
      out += "</td><td>";
      sendEscaped(&out, e.text);
      out += "</td></tr>";
    }
    if (out.length() > 1000) {
      if (!webSend(web, out.c_str(), out.length())) return;
      out = "";
    }
  }
  if (!text) {
    char tail[260];
    out += "</table><p>";
    if (from) {
      snprintf(tail, sizeof(tail), "<a href=\"/dziennik?od=%u\">Nowsze</a><br>",
               static_cast<unsigned>(from > kPerPage ? from - kPerPage : 0));
      out += tail;
    }
    if (total > from + kPerPage) {
      snprintf(tail, sizeof(tail), "<a href=\"/dziennik?od=%u\">Starsze</a><br>",
               static_cast<unsigned>(from + kPerPage));
      out += tail;
    }
    snprintf(tail, sizeof(tail),
             "<a href=\"/dziennik.txt\">Cały dziennik jako tekst</a></p>"
             "<p>Błędy: %u z %u, pozostałe: %u z %u. Pominięte z braku "
             "pamięci: %lu.",
             static_cast<unsigned>(errors.used()),
             static_cast<unsigned>(errors.cap),
             static_cast<unsigned>(others.used()),
             static_cast<unsigned>(others.cap),
             static_cast<unsigned long>(skipped));
    out += tail;
    out += "</p><button onclick=\"if(confirm('Wyczyścić cały dziennik, także "
           "błędy?'))fetch('/dziennik/wyczysc',{method:'POST',headers:"
           "{'X-GW-OTA':'1'}}).then(function(r){if(r.ok)location.href="
           "'/dziennik';else alert(r.status==401?'Potrzebne hasło bramki.':"
           "'Nie udało się wyczyścić.');}).catch(function(){"
           "alert('Brak połączenia z bramką.');})\">Wyczyść dziennik</button>";
    out += "</div><nav><a href=\"/\">Wróć do panelu</a></nav>"
           "</body></html>";
  }
  if (webSend(web, out.c_str(), out.length())) web->sendContent("");
}

}  // namespace

void logBegin() {
  size_t n = logCapacity(ESP.getFreePsram(), sizeof(Entry));
  if (n < 10) n = 10;
  auto mem = static_cast<Entry *>(
      heap_caps_calloc(n, sizeof(Entry), MALLOC_CAP_SPIRAM));
  if (!mem) return;
  errors.data = mem;
  errors.cap = n * 3 / 10;
  others.data = mem + errors.cap;
  others.cap = n - errors.cap;
  if (LittleFS.begin(false)) {
    loadFile(kOldFile);
    loadFile(kFile);
  }
  saved = errors.count;
  if (kept.magic != kMagic || kept.next >= kKept) {
    memset(&kept, 0, sizeof(kept));
    kept.magic = kMagic;
  }
  for (int i = 0; i < kKept; i++) {
    Entry &e = kept.e[(kept.next + i) % kKept];
    e.text[sizeof(e.text) - 1] = '\0';
    if (!e.text[0] || e.level != LogLevel::Normal) continue;
    e.earlier = true;
    put(e);
  }
  orderEarlier();
}

void logEvent(LogLevel level, const char *fmt, ...) {
  if (level < logMinLevel(heap_caps_get_free_size(MALLOC_CAP_8BIT |
                                                  MALLOC_CAP_INTERNAL))) {
    skipped++;
    return;
  }
  Entry e = {};
  e.epoch = clockNow();
  e.upS = millis() / 1000;
  e.level = level;
  va_list args;
  va_start(args, fmt);
  vsnprintf(e.text, sizeof(e.text), fmt, args);
  va_end(args);
  e.text[utf8Trim(e.text, strlen(e.text))] = '\0';
  portENTER_CRITICAL(&mux);
  e.seq = nextSeq++;
  put(e);
  if (level == LogLevel::Normal && kept.magic == kMagic) {
    kept.e[kept.next] = e;
    kept.next = (kept.next + 1) % kKept;
  }
  portEXIT_CRITICAL(&mux);
}

// Zapis awarii leży we flash do następnej awarii. Adresy rozwiązuje się
// plikiem .elf tej wersji, którą wskazuje suma programu.
void logCrashDump() {
  if (esp_core_dump_image_check() != ESP_OK) return;
  auto *s = static_cast<esp_core_dump_summary_t *>(
      heap_caps_calloc(1, sizeof(esp_core_dump_summary_t), MALLOC_CAP_8BIT));
  if (!s) return;
  if (esp_core_dump_get_summary(s) == ESP_OK) {
    char why[60] = "";
    esp_core_dump_get_panic_reason(why, sizeof(why));
    logEvent(LogLevel::Important,
             "Zapis awarii: zadanie %.15s, kod %lu, adres %lx, program %.8s %s",
             s->exc_task, static_cast<unsigned long>(s->ex_info.exc_cause),
             static_cast<unsigned long>(s->ex_info.exc_vaddr),
             reinterpret_cast<const char *>(s->app_elf_sha256), why);
    char t[140];
    int n = snprintf(t, sizeof(t), "%lx",
                     static_cast<unsigned long>(s->exc_pc));
    for (uint32_t i = 0; i < s->exc_bt_info.depth && i < 13; i++) {
      n += snprintf(t + n, sizeof(t) - n, " %lx",
                    static_cast<unsigned long>(s->exc_bt_info.bt[i]));
    }
    logEvent(LogLevel::Important, "Ślad awarii: %s", t);
  } else {
    logEvent(LogLevel::Important, "Zapis awarii jest nieczytelny");
  }
  heap_caps_free(s);
  esp_core_dump_image_erase();
}

void logSaveLoop() {
  static uint32_t pause = 2000;
  static uint32_t last = 0;
  uint32_t now = millis();
  if (saved == errors.count || now - last < pause) return;
  // Tuż po starcie czeka na zegar, żeby błąd miał w pliku prawdziwą godzinę
  if (!clockNow() && now < 120000) return;
  last = now;
  pause = saveErrors() ? 2000 : 60000;  // nieudany zapis ponawia za minutę
}

void logPageBegin(WebServer *server) {
  web = server;
  web->on("/dziennik", HTTP_GET, []() { sendLog(false); });
  web->on("/dziennik/wyczysc", HTTP_POST, clearLog);
  web->on("/dziennik.txt", HTTP_GET, []() { sendLog(true); });
}

}  // namespace Gw
