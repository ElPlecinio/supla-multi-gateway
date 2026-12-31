// SPDX-License-Identifier: GPL-3.0-or-later
#include "event_log.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

#include "link_log.h"

namespace Gw {
namespace {

struct Entry {
  uint32_t epoch;  // 0 = zegar nie był jeszcze ustawiony
  uint32_t upS;
  LogLevel level;
  bool earlier;  // sprzed ostatniego restartu
  char text[150];
};

constexpr uint32_t kMagic = 0x474C4F33;
constexpr int kKept = 30;

struct Kept {
  uint32_t magic;
  uint32_t next;
  Entry e[kKept];
};
RTC_NOINIT_ATTR Kept kept;

Entry *ring = nullptr;
size_t capacity = 0;
size_t used = 0;
size_t head = 0;  // tu trafi następny wpis
uint32_t skipped = 0;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
WebServer *web = nullptr;

uint32_t clockNow() {
  time_t t = time(nullptr);
  return t > 1700000000 ? static_cast<uint32_t>(t) : 0;
}

void put(const Entry &e) {  // pod blokadą
  if (!capacity) return;
  ring[head] = e;
  head = (head + 1) % capacity;
  if (used < capacity) used++;
}

const char kPage[] =
    "<!DOCTYPE html><html lang=\"pl\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Dziennik bramki</title><style>"
    "body{font:15px/1.5 Helvetica,Arial,sans-serif;background:#00d151;"
    "margin:0;padding:20px 10px 70px}"
    ".b{background:#fff;border-radius:10px;padding:10px 16px;"
    "max-width:960px;box-sizing:border-box;margin:0 auto}h3{font-weight:300;font-size:23px;"
    "margin:4px 0}table{width:100%;border-collapse:collapse;font-size:14px}"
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
  if (from >= capacity) from = 0;
  web->sendHeader("Cache-Control", "no-store");
  web->setContentLength(CONTENT_LENGTH_UNKNOWN);
  web->send(200, text ? "text/plain; charset=utf-8"
                      : "text/html; charset=utf-8", "");
  if (!text && !webSend(web, kPage, sizeof(kPage) - 1)) return;
  String out;
  out.reserve(1400);
  uint32_t nowEpoch = clockNow();
  uint32_t nowUp = millis() / 1000;
  size_t total = 0;
  for (size_t i = from; text || i < from + kPerPage; i++) {
    Entry e;
    bool any = false;
    portENTER_CRITICAL(&mux);
    total = used;
    if (i < used) {
      e = ring[(head + capacity - 1 - i) % capacity];
      any = true;
    }
    portEXIT_CRITICAL(&mux);
    if (!any) break;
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
      out += '\t';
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
    char tail[200];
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
             "<p>Wpisów: %u z %u. Pominięte z braku pamięci: %lu.",
             static_cast<unsigned>(total), static_cast<unsigned>(capacity),
             static_cast<unsigned long>(skipped));
    out += tail;
    out += "</p></div><nav><a href=\"/\">Wróć do panelu</a></nav>"
           "</body></html>";
  }
  if (webSend(web, out.c_str(), out.length())) web->sendContent("");
}

}  // namespace

void logBegin() {
  size_t n = logCapacity(ESP.getFreePsram(), sizeof(Entry));
  ring = static_cast<Entry *>(
      heap_caps_calloc(n ? n : 1, sizeof(Entry), MALLOC_CAP_SPIRAM));
  capacity = ring ? (n ? n : 1) : 0;
  if (kept.magic != kMagic || kept.next >= kKept) {
    memset(&kept, 0, sizeof(kept));
    kept.magic = kMagic;
    return;
  }
  for (int i = 0; i < kKept; i++) {
    Entry &e = kept.e[(kept.next + i) % kKept];
    e.text[sizeof(e.text) - 1] = '\0';
    if (!e.text[0] || e.level > LogLevel::Important) continue;
    e.earlier = true;
    put(e);
  }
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
  put(e);
  if (level != LogLevel::Detail && kept.magic == kMagic) {
    kept.e[kept.next] = e;
    kept.next = (kept.next + 1) % kKept;
  }
  portEXIT_CRITICAL(&mux);
}

void logPageBegin(WebServer *server) {
  web = server;
  web->on("/dziennik", HTTP_GET, []() { sendLog(false); });
  web->on("/dziennik.txt", HTTP_GET, []() { sendLog(true); });
}

}  // namespace Gw
