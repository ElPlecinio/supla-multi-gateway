// SPDX-License-Identifier: GPL-3.0-or-later
#include "wmbus_receiver.h"

#include "config.h"
#include "meter_keys.h"
#include "raw_log.h"
#include "rf_receiver.h"

#ifdef WMBUS_CS

#include <SPI.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <supla/log_wrapper.h>

// Obiekt SPI z rtl_433_ESP.cpp. Musi być ten sam: blokada działa tylko
// w obrębie jednego obiektu.
extern SPIClass newSPI;

namespace Gw {

WmbusReceiver wmbusReceiver;

namespace {

const SPISettings kSpi(4000000, MSBFIRST, SPI_MODE0);
TaskHandle_t taskHandle = nullptr;

// Rejestry CC1101
constexpr uint8_t REG_FREQ2 = 0x0D;
constexpr uint8_t ST_VERSION = 0xF1, ST_FREQEST = 0xF2, ST_RSSI = 0xF4,
                  ST_MARCSTATE = 0xF5, ST_RXBYTES = 0xFB;
constexpr uint8_t CMD_SRES = 0x30, CMD_SRX = 0x34, CMD_SIDLE = 0x36,
                  CMD_SFRX = 0x3A, FIFO_BURST_READ = 0xFF;

// 2-FSK, 103 kb/s, pasmo 325 kHz, synchronizacja 0x543D, długość bez limitu.
// 0x12 = 0x02 (bez progu nośnej) i 0x1B = 0x07 (pełne wzmocnienie): tak
// licznik jest słyszalny przez ściany (tools/cc1101-868-test, 2026-12-22).
const uint8_t kCfg[][2] = {
    {0x00, 0x2E}, {0x02, 0x06}, {0x03, 0x07}, {0x04, 0x54}, {0x05, 0x3D},
    {0x06, 0xFF}, {0x07, 0x00}, {0x08, 0x02}, {0x0A, 0x00}, {0x0B, 0x08},
    {0x0C, 0x00}, {0x10, 0x5C}, {0x11, 0x04}, {0x12, 0x02}, {0x13, 0x22},
    {0x14, 0xF8}, {0x15, 0x44}, {0x17, 0x00}, {0x18, 0x18}, {0x19, 0x2E},
    {0x1A, 0xBF}, {0x1B, 0x07}, {0x1C, 0x09}, {0x1D, 0xB5}, {0x21, 0xB6},
    {0x22, 0x10}, {0x23, 0xEA}, {0x24, 0x2A}, {0x25, 0x00}, {0x26, 0x1F},
    {0x29, 0x59}, {0x2C, 0x81}, {0x2D, 0x35}, {0x2E, 0x09}};

void IRAM_ATTR onSync() {
  BaseType_t woken = pdFALSE;
  if (taskHandle) vTaskNotifyGiveFromISR(taskHandle, &woken);
  if (woken) portYIELD_FROM_ISR();
}

// Jedna operacja SPI: beginTransaction trzyma blokadę do endTransaction
class Transfer {
 public:
  Transfer() {
    newSPI.beginTransaction(kSpi);
    digitalWrite(WMBUS_CS, LOW);
    uint32_t t = micros();
    ok = true;
    while (digitalRead(RF_MODULE_MISO)) {
      if (micros() - t > 1000) {
        ok = false;
        break;
      }
    }
  }
  ~Transfer() {
    digitalWrite(WMBUS_CS, HIGH);
    newSPI.endTransaction();
  }
  bool ok;
};

int readReg(uint8_t addr) {
  Transfer t;
  if (!t.ok) return -1;
  newSPI.transfer(addr);
  return newSPI.transfer(0);
}

void writeReg(uint8_t addr, uint8_t value) {
  Transfer t;
  if (!t.ok) return;
  newSPI.transfer(addr);
  newSPI.transfer(value);
}

void strobe(uint8_t cmd) {
  Transfer t;
  if (t.ok) newSPI.transfer(cmd);
}

void readFifo(uint8_t *buf, int n) {
  Transfer t;
  if (!t.ok) return;
  newSPI.transfer(FIFO_BURST_READ);
  for (int i = 0; i < n; i++) buf[i] = newSPI.transfer(0);
}

void startRx() {
  strobe(CMD_SIDLE);
  strobe(CMD_SFRX);
  strobe(CMD_SRX);
}

int nibble(uint8_t code) {
  static const uint8_t kT[16] = {0x16, 0x0D, 0x0E, 0x0B, 0x1C, 0x19,
                                 0x1A, 0x13, 0x2C, 0x25, 0x26, 0x23,
                                 0x34, 0x31, 0x32, 0x29};
  for (int i = 0; i < 16; i++) {
    if (kT[i] == code) return i;
  }
  return -1;
}

// Bajt nr i z kodowania 3 z 6 (12 bitów na bajt), -1 = zły kod
int decode3of6(const uint8_t *raw, int i) {
  int bit = i * 12;
  uint32_t w = (raw[bit / 8] << 16) | (raw[bit / 8 + 1] << 8) |
               raw[bit / 8 + 2];
  uint16_t v = (w >> (12 - bit % 8)) & 0xFFF;
  int h = nibble(v >> 6), l = nibble(v & 0x3F);
  return (h < 0 || l < 0) ? -1 : (h << 4 | l);
}

uint16_t crc16(const uint8_t *p, int n) {
  uint16_t c = 0;
  while (n--) {
    c ^= *p++ << 8;
    for (int i = 0; i < 8; i++) c = c & 0x8000 ? (c << 1) ^ 0x3D65 : c << 1;
  }
  return ~c;
}

// Długość ramki formatu A razem z CRC bloków (10 B, potem po 16 B)
int lengthWithCrc(int l) {
  int n = l + 1;
  return n + 2 * (1 + (n > 10 ? (n - 10 + 15) / 16 : 0));
}

}  // namespace

void WmbusReceiver::prepareBus() {
  digitalWrite(WMBUS_CS, HIGH);
  pinMode(WMBUS_CS, OUTPUT);
  digitalWrite(WMBUS_CS, HIGH);
  // Odłączony przewód nie ma zbierać zakłóceń i wywoływać przerwań
  pinMode(WMBUS_GDO0, INPUT_PULLDOWN);
}

void WmbusReceiver::begin() {
  offsetHz = WMBUS_OFFSET_HZ;
  running = initChip();
  if (running) {
    SUPLA_LOG_INFO("WMBUS: CC1101 868 MHz receiver started");
  } else {
    SUPLA_LOG_ERROR("WMBUS: CC1101 868 MHz not responding - check wiring");
  }
  tuning.begin(millis(), offsetHz);
  // Stos statyczny: przydzielony ze sterty dzielił największy wolny blok na
  // pół i strona WWW nie miała dość ciągłej pamięci
  static StackType_t stack[3072];
  static StaticTask_t tcb;
  taskHandle = xTaskCreateStaticPinnedToCore(taskEntry, "wmbus", sizeof(stack),
                                             this, 3, stack, &tcb, 1);
  attachInterrupt(digitalPinToInterrupt(WMBUS_GDO0), onSync, RISING);
}

bool WmbusReceiver::initChip() {
  strobe(CMD_SRES);
  delay(3);
  for (const auto &c : kCfg) writeReg(c[0], c[1]);
  // zapis i odczyt sprawdza wszystkie cztery przewody SPI
  if (readReg(0x84) != 0x54 || readReg(0x85) != 0x3D) return false;
  tune(offsetHz);
  return true;
}

void WmbusReceiver::tune(int32_t hz) {
  offsetHz = hz;
  uint32_t fq = 0x216BD0 + hz * 10 / 3967;  // krok 396,7 Hz
  strobe(CMD_SIDLE);
  writeReg(REG_FREQ2, fq >> 16);
  writeReg(REG_FREQ2 + 1, fq >> 8);
  writeReg(REG_FREQ2 + 2, fq);
  startRx();
}

bool WmbusReceiver::pause(bool on) {
  pauseAsked = on;
  if (taskHandle) xTaskNotifyGive(taskHandle);
  for (int i = 0; i < 150 && paused != on; i++) vTaskDelay(pdMS_TO_TICKS(10));
  return paused == on;
}

void WmbusReceiver::taskEntry(void *arg) {
  static_cast<WmbusReceiver *>(arg)->task();
}

void WmbusReceiver::task() {
  uint32_t lastCheck = millis();
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    // Seria fałszywych przerwań (luźny przewód, zakłócenia) nie może zabrać
    // loop() całego procesora
    vTaskDelay(1);
    if (pauseAsked) {
      paused = true;
      continue;
    }
    if (paused) {
      running = initChip();
      tuning.begin(millis(), offsetHz);  // cisza w czasie skanu się nie liczy
      paused = false;
    }
    if (!running) {
      // Moduł milczy: tylko co sekundę sprawdź, czy pora na nową próbę
      vTaskDelay(pdMS_TO_TICKS(1000));
    } else if (digitalRead(WMBUS_GDO0)) {
      receive();
    }
    uint32_t now = millis();
    if (now - lastCheck < 10000) continue;
    lastCheck = now;
    // Moduł odłączony albo zresetowany: ustaw od nowa
    if (!running || readReg(0x84) != 0x54) {
      running = initChip();
      continue;
    }
    if ((readReg(ST_MARCSTATE) & 0x1F) != 13) startRx();
    // Długa cisza: inny egzemplarz modułu może mieć inną odchyłkę kwarcu
    int32_t hz;
    if (tuning.poll(now, hz)) tune(hz);
  }
}

void WmbusReceiver::receive() {
  static uint8_t raw[440];
  uint8_t f[260];
  int n = 0, need = 3, l = -1;
  int r = readReg(ST_RSSI);
  int rssi = (r >= 128 ? r - 256 : r) / 2 - 74;
  uint32_t t = millis();
  while (n < need && millis() - t < 45) {
    int a = readReg(ST_RXBYTES), b = readReg(ST_RXBYTES);
    // Zadanie ma wyższy priorytet niż loop(), więc każde czekanie musi
    // oddawać procesor. 1 ms to ok. 13 bajtów, a kolejka mieści 64.
    if (a < 0 || b < 0) {
      vTaskDelay(1);
      continue;
    }
    if ((a & 0x80) && (b & 0x80)) break;  // przepełnienie
    // Między odczytami dochodzą nowe bajty (moduł 433 zajmuje w tym czasie
    // SPI), więc b może być większe od a. Inna różnica = błędny odczyt.
    if (b < a || b - a > 12) {
      vTaskDelay(1);
      continue;
    }
    int k = a - 1;                  // ostatniego bajtu nie czytać w odbiorze
    if (k <= 0) {
      vTaskDelay(1);
      continue;
    }
    if (n + k > static_cast<int>(sizeof(raw)) - 3) break;
    readFifo(raw + n, k);
    n += k;
    if (l < 0 && n >= 3) {
      l = decode3of6(raw, 0);
      if (l < 10) break;
      need = (lengthWithCrc(l) * 12 + 7) / 8;
    }
  }
  int feHz = static_cast<int8_t>(readReg(ST_FREQEST)) * 1587;
  startRx();
  if (l < 10 || n < need) return;

  int out = 0, pos = 0, left = l + 1;
  for (int blk = 0; left > 0; blk++) {
    int sz = min(left, blk ? 16 : 10);
    uint8_t b[18];
    for (int i = 0; i < sz + 2; i++) {
      int v = decode3of6(raw, pos++);
      if (v < 0) return;
      b[i] = v;
    }
    if (crc16(b, sz) != (b[sz] << 8 | b[sz + 1])) return;
    memcpy(f + out, b, sz);
    out += sz;
    left -= sz;
  }
  handleFrame(f, l, rssi, feHz);
}

void WmbusReceiver::handleFrame(const uint8_t *f, int len, int rssi,
                                int feHz) {
  frames++;
  // Powolne samodostrajanie do odbieranych liczników
  if (abs(feHz) > 6000) {
    tune(constrain(offsetHz + feHz / 4, -130000, 130000));
  }
  tuning.onFrame(millis(), offsetHz);
  uint16_t man = f[2] | f[3] << 8;
  bool apator = man == 0x0601 && f[9] == 0x07 && len == 0x1C &&
                (f[10] == 0xA0 || f[10] == 0xA1);
  if (!apator) {
    others++;
    rawNote868(f, len + 1, rssi);
    return;
  }
  static_assert(kMeterFrame == 0x1C + 1);
  int64_t litres = meterRead(f, rssi);
  if (litres < 0) {
    if (litres == -1) badKey++;
    return;
  }
  char json[128];
  snprintf(json, sizeof(json),
           "{\"model\":\"Apator\",\"id\":\"%02X%02X%02X%02X\","
           "\"total_m3\":%lu.%03lu,\"rssi\":%d,\"band\":868}",
           f[7], f[6], f[5], f[4], static_cast<unsigned long>(litres / 1000),
           static_cast<unsigned long>(litres % 1000), rssi);
  rfReceiver.pushRaw(json, false);
}

}  // namespace Gw

#else  // brak modułu 868 w tym wariancie płytki

namespace Gw {
WmbusReceiver wmbusReceiver;
void WmbusReceiver::prepareBus() {}
void WmbusReceiver::begin() {}
}  // namespace Gw

#endif
