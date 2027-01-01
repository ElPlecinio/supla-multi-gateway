// SPDX-License-Identifier: GPL-3.0-or-later
#include "link_log.h"

#include <Arduino.h>
#include <SuplaDevice.h>
#include <WiFi.h>
#include <esp_cpu_utils.h>
#include <esp_debug_helpers.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp_private/freertos_debug.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/xtensa_context.h>
#include <lwip/sockets.h>
#include <ping/ping_sock.h>
#include <string.h>

#include "ble_receiver.h"
#include "event_log.h"
#include "link_text.h"
#include "rf_devices.h"
#include "rf_receiver.h"
#include "wmbus_receiver.h"

namespace Gw {
namespace {

constexpr uint32_t kRam = MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL;

// ---- Supla: zgłoszenia z poprawionej biblioteki (scripts/patch_supla.py)

struct LowLevel {  // co zgłosiło gniazdo przed zerwaniem
  bool closed;
  bool writeTimeout;
  int sock;
  int tls;
  int fail;
  int failTls;
};
LowLevel low = {};
char cause[110] = "";
bool causeNew = false;
bool dropped = false;  // zerwane, bez ponownej rejestracji

void describeLow(char *out, size_t size) {
  if (low.sock) {
    snprintf(out, size, "%s (errno %d)", socketErrorText(low.sock), low.sock);
  } else if (low.closed || low.tls == -0x7880 || low.tls == -0x7280) {
    snprintf(out, size, "serwer zamknął połączenie");
  } else if (low.writeTimeout) {
    snprintf(out, size, "dane nie dają się wysłać");
  } else if (low.tls) {
    snprintf(out, size, "błąd TLS 0x%X", static_cast<unsigned>(-low.tls));
  } else {
    snprintf(out, size, "bez kodu błędu");
  }
}

void setCause(int kind, int code) {
  char why[70];
  switch (kind) {
    case 1:
      snprintf(cause, sizeof(cause), "serwer milczy od %d s", code);
      break;
    case 3:
      describeLow(why, sizeof(why));
      snprintf(cause, sizeof(cause), "błąd wymiany danych, %s", why);
      break;
    case 4:
      snprintf(cause, sizeof(cause), "brak odpowiedzi na rejestrację (10 s)");
      break;
    case 6: {
      int n = snprintf(cause, sizeof(cause), "%s (kod 0x%X",
                       connectErrorText(low.fail),
                       static_cast<unsigned>(low.fail));
      if (low.failTls) {
        n += snprintf(cause + n, sizeof(cause) - n, ", TLS 0x%X",
                      static_cast<unsigned>(low.failTls));
      }
      if (low.sock) {
        n += snprintf(cause + n, sizeof(cause) - n, ", errno %d", low.sock);
      }
      snprintf(cause + n, sizeof(cause) - n, ")");
      break;
    }
    case 9:
      snprintf(cause, sizeof(cause), "serwer odrzucił rejestrację (kod %d)",
               code);
      break;
    default:
      describeLow(cause, sizeof(cause));
  }
  low = {};
  causeNew = true;
}

// ---- WiFi: zdarzenia przychodzą z innego zadania

volatile uint32_t wifiDrops = 0;
volatile int wifiReason = 0;
volatile int wifiRssi = 0;

void describeWifi(char *out, size_t size) {
  int r = wifiReason;
  const char *t = wifiReasonText(r);
  if (!t) t = WiFi.disconnectReasonName(static_cast<wifi_err_reason_t>(r));
  snprintf(out, size, "%s (kod %d), sygnał %d dBm", t, r,
           static_cast<int>(wifiRssi));
}

// ---- Sprawdzenie łączności: ping do routera, potem do internetu

enum class Probe : uint8_t { Idle, Router, Internet };
Probe probe = Probe::Idle;
esp_ping_handle_t pingHandle = nullptr;
volatile bool pingDone = false;
uint32_t probeAt = 0;
int routerOk = 0;
constexpr int kPings = 3;

bool pingStart(uint32_t ip) {
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  cfg.count = kPings;
  cfg.interval_ms = 500;
  cfg.timeout_ms = 1500;
  cfg.target_addr.type = IPADDR_TYPE_V4;
  cfg.target_addr.u_addr.ip4.addr = ip;
  esp_ping_callbacks_t cb = {};
  cb.on_ping_end = [](esp_ping_handle_t, void *) { pingDone = true; };
  pingDone = false;
  if (esp_ping_new_session(&cfg, &cb, &pingHandle) != ESP_OK) {
    pingHandle = nullptr;
    return false;
  }
  if (esp_ping_start(pingHandle) == ESP_OK) return true;
  esp_ping_delete_session(pingHandle);
  pingHandle = nullptr;
  return false;
}

int pingResult() {
  uint32_t got = 0;
  esp_ping_get_profile(pingHandle, ESP_PING_PROF_REPLY, &got, sizeof(got));
  esp_ping_delete_session(pingHandle);
  pingHandle = nullptr;
  return got;
}

void probeStart() {
  probeAt = millis();
  if (probe != Probe::Idle || heap_caps_get_free_size(kRam) < 20 * 1024) {
    return;
  }
  if (pingStart(static_cast<uint32_t>(WiFi.gatewayIP()))) {
    probe = Probe::Router;
  }
}

void probeLoop() {
  if (probe == Probe::Idle || !pingDone) return;
  int ok = pingResult();
  if (probe == Probe::Router) {
    routerOk = ok;
    probe = pingStart(static_cast<uint32_t>(IPAddress(1, 1, 1, 1)))
                ? Probe::Internet
                : Probe::Idle;
    return;
  }
  probe = Probe::Idle;
  const bool back = SuplaDevice.getCurrentStatus() ==
                        STATUS_REGISTERED_AND_READY && !dropped;
  const char *verdict = back ? "Supla jest już połączona"
                        : ok ? "internet działa, problem z serwerem Supli"
                        : routerOk
                            ? "router działa, brak internetu"
                            : "brak łączności już do routera (WiFi)";
  logEvent(LogLevel::Important, "Test sieci: router %d/%d, internet %d/%d: %s",
           routerOk, kPings, ok, kPings, verdict);
}

// ---- Zatrzymania programu

volatile uint32_t turnAt = 0;
uint32_t markAt = 0;
const char *part = "start";
const char *slowPart = "";
uint32_t slowMs = 0;
char uri[32] = "";
const char *volatile expected = nullptr;  // długi obieg, który nie jest błędem

// Ślad zastoju: gdy obieg trwa długo, zegar systemowy czyta stos zadania
// pętli. Do dziennika wpisuje go pętla, gdy ruszy. Adresy rozwiązuje plik .elf
constexpr uint32_t kTraceMs[] = {5000, 20000};
constexpr int kTraces = 2;
constexpr int kTraceDepth = 12;
struct Trace {
  uint32_t pc[kTraceDepth];
  int depth;
  char state;       // B = czeka, R = gotowe, ale bez procesora
  char running[12];  // kto wtedy zajmował rdzeń pętli
};
Trace traces[kTraces];
volatile int traceCount = 0;
TaskHandle_t loopHandle = nullptr;
BaseType_t loopCore = 1;

void traceTick(void *) {
  const int n = traceCount;
  const uint32_t at = turnAt;
  if (!at || expected || n >= kTraces ||
      static_cast<int32_t>(millis() - at) < static_cast<int32_t>(kTraceMs[n])) {
    return;
  }
  // Stos pracującego zadania nie ma zapisanego stanu: następna próba za 0,5 s
  const eTaskState st = eTaskGetState(loopHandle);
  if (st != eBlocked && st != eReady) return;
  TaskSnapshot_t snap;
  if (vTaskGetSnapshot(loopHandle, &snap) != pdTRUE) return;
  auto *exc = reinterpret_cast<const XtExcFrame *>(snap.pxTopOfStack);
  if (!esp_ptr_in_dram(exc)) return;
  esp_backtrace_frame_t f = {};
  if (exc->exit) {
    f.pc = exc->pc;
    f.sp = exc->a1;
    f.next_pc = exc->a0;
  } else {
    auto *sol = reinterpret_cast<const XtSolFrame *>(exc);
    f.pc = sol->pc;
    f.sp = sol->a1;
    f.next_pc = sol->a0;
  }
  if (!esp_stack_ptr_is_sane(f.sp)) return;
  Trace &t = traces[n];
  t.state = st == eBlocked ? 'B' : 'R';
  TaskHandle_t cur = xTaskGetCurrentTaskHandleForCore(loopCore);
  strlcpy(t.running, cur ? pcTaskGetName(cur) : "", sizeof(t.running));
  t.depth = 0;
  do {
    t.pc[t.depth++] = esp_cpu_process_stack_pc(f.pc);
  } while (t.depth < kTraceDepth && f.next_pc &&
           esp_backtrace_get_next_frame(&f));
  if (turnAt == at) traceCount = n + 1;  // pętla nadal stoi
}

void logTraces() {
  for (int i = 0; i < traceCount; i++) {
    const Trace &t = traces[i];
    char s[130];
    int n = 0;
    for (int k = 0; k < t.depth; k++) {
      n += snprintf(s + n, sizeof(s) - n, " %lx",
                    static_cast<unsigned long>(t.pc[k]));
    }
    logEvent(LogLevel::Important, "Zastój %d %c %s:%s", i + 1, t.state,
             t.running, s);
  }
}

void closePart(uint32_t now) {
  if (now - markAt >= slowMs) {
    slowMs = now - markAt;
    slowPart = part;
  }
  markAt = now;
}

// ---- Strony WWW

constexpr uint32_t kSendMaxMs = 20000;  // cała strona
constexpr uint32_t kSendIdleMs = 5000;  // bez postępu
uint32_t sendAt = 0;

void hourly(uint32_t now, bool wifiUp) {
  static uint32_t last = 0;
  static uint32_t n433 = 0, n868 = 0, nBle = 0;
  if (now - last < 60 * 60000UL) return;
  last = now;
  int dbm = WiFi.RSSI();
  logEvent(LogLevel::Detail,
           "Stan: działa %lu godz., WiFi %d %% (%d dBm), wolny RAM %u KB, "
           "najmniej %u KB",
           static_cast<unsigned long>(now / 3600000UL),
           wifiUp ? rssiToPercent(dbm) : 0, wifiUp ? dbm : 0,
           static_cast<unsigned>(heap_caps_get_free_size(kRam) / 1024),
           static_cast<unsigned>(heap_caps_get_minimum_free_size(kRam) / 1024));
  uint32_t a = rfReceiver.receivedCount();
  uint32_t b = wmbusReceiver.frameCount();
  uint32_t c = bleReceiver.readingCount();
  logEvent(LogLevel::Detail,
           "Radia, ramki z godziny: 433 MHz %lu, 868 MHz %lu, Bluetooth %lu",
           static_cast<unsigned long>(a - n433),
           static_cast<unsigned long>(b - n868),
           static_cast<unsigned long>(c - nBle));
  n433 = a;
  n868 = b;
  nBle = c;
}

}  // namespace

void linkNote(int kind, int code) {
  switch (kind) {
    case 7:  // zarejestrowana
      dropped = false;
      low = {};
      break;
    case 8:
      logEvent(LogLevel::Important, "Ponowne uruchomienie WiFi po nieudanych "
                                 "próbach połączenia");
      break;
    case 10:  // rozłączenie po stronie bramki, przyczyna podana wcześniej
      dropped = true;
      break;
    case 11: low.closed = true; break;
    case 12: low.sock = code; break;
    case 13: low.tls = code; break;
    case 14: low.writeTimeout = true; break;
    case 16: low.fail = code; break;
    case 17: low.failTls = code; break;
    default:
      if (kind != 6 && kind != 9) dropped = true;
      setCause(kind, code);
  }
}

void linkLogBegin() {
  loopHandle = xTaskGetCurrentTaskHandle();  // setup() działa w zadaniu pętli
  loopCore = xPortGetCoreID();
  esp_timer_create_args_t args = {};
  args.callback = traceTick;
  args.name = "gw_trace";
  args.skip_unhandled_events = true;
  esp_timer_handle_t timer;
  if (esp_timer_create(&args, &timer) == ESP_OK) {
    esp_timer_start_periodic(timer, 500000);
  }
  WiFi.onEvent(
      [](WiFiEvent_t, WiFiEventInfo_t info) {
        wifiReason = info.wifi_sta_disconnected.reason;
        wifiRssi = info.wifi_sta_disconnected.rssi;
        wifiDrops = wifiDrops + 1;
      },
      WiFiEvent_t::ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
}

void linkLogLoop() {
  static uint32_t last = 0;
  static bool wifi = false;
  static uint32_t wifiLost = 0;
  static uint32_t wifiSince = 0;  // 0 = nie ma WiFi
  static uint32_t dropsSeen = 0;
  static int reasonLogged = 0;
  static bool supla = false;
  static uint32_t suplaLost = 0;  // 0 = pierwsze połączenie po starcie
  static unsigned tries = 0;
  static char logged[sizeof(cause)] = "";
  if (millis() - last < 1000) return;
  last = millis();
  const bool restart = SuplaDevice.getCurrentStatus() == STATUS_SOFTWARE_RESET;
  char why[90];

  bool w = WiFi.status() == WL_CONNECTED;
  uint32_t drops = wifiDrops;
  if (drops != dropsSeen && !restart) {
    describeWifi(why, sizeof(why));
    if (wifi) {
      logEvent(LogLevel::Important, "Utracono połączenie z WiFi: %s", why);
      wifi = false;
      wifiLost = last | 1;
      reasonLogged = wifiReason;
    } else if (reasonLogged != wifiReason) {
      reasonLogged = wifiReason;
      logEvent(LogLevel::Important, "WiFi, nieudana próba: %s", why);
    }
  }
  dropsSeen = drops;
  if (w != wifi) {
    wifi = w;
    wifiSince = w ? last | 1 : 0;
    if (w) {
      uint8_t *ap = WiFi.BSSID();
      char tail[32] = "";
      if (wifiLost) {
        snprintf(tail, sizeof(tail), ", po przerwie %lu s",
                 static_cast<unsigned long>((last - wifiLost) / 1000));
      }
      logEvent(LogLevel::Normal,
               "Połączono z WiFi, kanał %d, sygnał %d dBm, AP ..%02X:%02X%s",
               static_cast<int>(WiFi.channel()), static_cast<int>(WiFi.RSSI()),
               ap ? ap[4] : 0, ap ? ap[5] : 0, tail);
      reasonLogged = 0;
    } else if (!restart) {
      wifiLost = last | 1;
      logEvent(LogLevel::Important,
               "Utracono połączenie z WiFi: brak adresu IP");
    }
  }

  bool s = SuplaDevice.getCurrentStatus() == STATUS_REGISTERED_AND_READY &&
           !dropped;
  if (s != supla) {
    supla = s;
    if (s) {
      if (suplaLost) {
        logEvent(LogLevel::Normal,
                 "Połączono z Suplą po przerwie %lu s, nieudane próby: %u",
                 static_cast<unsigned long>((last - suplaLost) / 1000), tries);
      } else {
        logEvent(LogLevel::Normal, "Połączono z Suplą");
      }
      causeNew = false;
      logged[0] = '\0';
    } else if (restart) {
      logEvent(LogLevel::Normal, "Planowy restart bramki");
    } else {
      suplaLost = last | 1;
      tries = 0;
      if (lostByWifi(w, wifiLost, last)) {
        logEvent(LogLevel::Important,
                 "Utracono połączenie z Suplą z powodu przerwy w WiFi");
      } else {
        logEvent(LogLevel::Important,
                 "Utracono połączenie z Suplą: %s, WiFi %d dBm",
                 causeNew ? cause : "rozłączenie po stronie bramki",
                 static_cast<int>(WiFi.RSSI()));
        if (wifiSettled(wifiSince, last)) probeStart();
      }
      causeNew = false;
    }
  } else if (!s && causeNew) {
    causeNew = false;
    tries++;
    if (w && strcmp(cause, logged) != 0) {  // bez WiFi nie ma czego opisywać
      strlcpy(logged, cause, sizeof(logged));
      logEvent(LogLevel::Important, "Supla, nieudana próba: %s", cause);
    }
  }
  // Dłuższa przerwa: test sieci co 5 minut, ale nie zaraz po powrocie WiFi
  if (!s && suplaLost && w && wifiSettled(wifiSince, last) &&
      (!probeAt || last - probeAt >= 5 * 60000UL)) {
    probeStart();
  }
  probeLoop();
  hourly(last, w);
}

void loopTurn() {
  uint32_t now = millis();
  closePart(now);
  if (expected) {
    logEvent(LogLevel::Detail, "%s trwało %lu s", expected,
             static_cast<unsigned long>((now - turnAt + 500) / 1000));
    expected = nullptr;
  } else if (isStall(now, turnAt)) {
    logTraces();
    logEvent(LogLevel::Important, "Program stał %lu s, najdłużej: %s%s%s",
             static_cast<unsigned long>((now - turnAt + 500) / 1000), slowPart,
             uri[0] ? ", strona " : "", uri);
  }
  turnAt = now | 1;
  traceCount = 0;
  slowMs = 0;
  uri[0] = '\0';
}

void loopMark(const char *name) {
  closePart(millis());
  part = name;
}

void loopExpectLong(const char *what) { expected = what; }

void webRequest(const char *path) { strlcpy(uri, path, sizeof(uri)); }

void webSendStart() { sendAt = millis(); }

bool webSend(WebServer *server, const char *data, size_t len) {
  static uint32_t loggedAt = 0;
  while (len) {
    int fd = server->client().fd();
    if (fd < 0 || !server->client().connected()) return false;
    // Gniazdo gotowe = zmieści się 1 KB, więc zapis nie czeka
    uint32_t from = millis();
    for (;;) {
      fd_set set;
      FD_ZERO(&set);
      FD_SET(fd, &set);
      timeval tv = {0, 100000};
      int r = select(fd + 1, nullptr, &set, nullptr, &tv);
      if (r < 0) return false;
      uint32_t now = millis();
      if (now - from >= kSendIdleMs || now - sendAt >= kSendMaxMs) {
        server->client().stop();
        if (!loggedAt || now - loggedAt >= 10 * 60000UL) {
          loggedAt = now | 1;
          logEvent(LogLevel::Normal,
                   "Przerwano wysyłanie strony %s po %lu s: przeglądarka nie "
                   "odbiera",
                   uri, static_cast<unsigned long>((now - sendAt) / 1000));
        }
        return false;
      }
      if (r > 0) break;
    }
    size_t n = len < 1024 ? len : 1024;
    server->sendContent(data, n);
    data += n;
    len -= n;
  }
  return true;
}

}  // namespace Gw

// Wołane z biblioteki SuplaDevice po poprawkach ze scripts/patch_supla.py
void gwNetNote(int kind, int code) { Gw::linkNote(kind, code); }
void gwWebStart() { Gw::webSendStart(); }
bool gwWebSend(WebServer *server, const char *data, int len) {
  return Gw::webSend(server, data, len);
}
