// Obliczenia skanera częstotliwości. Bez sprzętu, sprawdzane static_assert.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

enum class ScanRadio : uint8_t { R433, R868 };

struct ScanRange {
  ScanRadio radio;
  uint32_t loKhz;
  uint32_t hiKhz;
};

// Kolejność jest znana stronie /skaner
constexpr ScanRange SCAN_RANGES[] = {
    {ScanRadio::R433, 430000, 440000}, {ScanRadio::R433, 387000, 464000},
    {ScanRadio::R433, 300000, 348000}, {ScanRadio::R868, 863000, 870000},
    {ScanRadio::R868, 779000, 928000}};
constexpr int SCAN_RANGE_COUNT = sizeof(SCAN_RANGES) / sizeof(SCAN_RANGES[0]);

constexpr uint32_t kScanStepKhz = 400;  // szeroki krok, pasmo 406 kHz
constexpr int kScanBinsMax = 376;
constexpr int scanBins(const ScanRange &r) {
  return (r.hiKhz - r.loKhz) / kScanStepKhz + 1;
}

// Zakresy, które potrafi CC1101
constexpr bool chipCanTune(uint32_t khz) {
  return (khz >= 300000 && khz <= 348000) || (khz >= 387000 && khz <= 464000) ||
         (khz >= 779000 && khz <= 928000);
}

constexpr bool scanRangesOk() {
  for (const ScanRange &r : SCAN_RANGES) {
    if (!chipCanTune(r.loKhz) || !chipCanTune(r.hiKhz) ||
        scanBins(r) > kScanBinsMax) {
      return false;
    }
  }
  return true;
}
static_assert(scanRangesOk());

// Słowo częstotliwości CC1101 (kwarc 26 MHz, krok 396,7 Hz)
constexpr uint32_t freqWord(uint32_t khz) {
  return static_cast<uint32_t>((static_cast<uint64_t>(khz) << 16) / 26000);
}
static_assert(freqWord(433920) == 0x10B071 && freqWord(868950) == 0x216BD0);

constexpr int rssiDbm(uint8_t reg) {
  return (reg >= 128 ? reg - 256 : reg) / 2 - 74;
}
static_assert(rssiDbm(0) == -74 && rssiDbm(128) == -138 && rssiDbm(127) == -11);

// Tło: szybko w dół, powoli w górę, żeby krótki sygnał go nie podniósł.
// Wartości w 1/16 dB.
constexpr int nextFloor(int floor16, int dbm) {
  int d = dbm * 16 - floor16;
  return floor16 + d / (d < 0 ? 4 : 64);
}
static_assert(nextFloor(-100 * 16, -60) == -100 * 16 + 10 &&
              nextFloor(-60 * 16, -100) == -70 * 16);

constexpr int kHitDb = 12;      // tyle ponad tło = coś nadaje
constexpr int kHitMinDbm = -102;
constexpr bool isHit(int floor16, int dbm) {
  return dbm >= kHitMinDbm && dbm * 16 >= floor16 + kHitDb * 16;
}
static_assert(isHit(-105 * 16, -90) && !isHit(-105 * 16, -95) &&
              !isHit(-130 * 16, -110));

// Po zawężeniu pasma szum słabnie o 6 dB, a prawdziwy sygnał prawie wcale
constexpr bool isConfirmed(int floor16, int wideDbm, int narrowDbm) {
  return narrowDbm >= kHitMinDbm && narrowDbm >= wideDbm - 8 &&
         narrowDbm * 16 >= floor16 + 8 * 16;
}
static_assert(isConfirmed(-105 * 16, -90, -92) &&
              !isConfirmed(-105 * 16, -92, -101));

// Przy bardzo silnym nadajniku odbiornik widzi jego echa na innych
// częstotliwościach
constexpr bool isEcho(int dbm, int strongDbm, uint32_t sinceMs) {
  return sinceMs < 300 && strongDbm - dbm >= 25;
}

// Szerokie zakłócenie: wąski nadajnik ma moc tylko blisko swojej
// częstotliwości, a zakłócenie także dalej. near = pomiary co kLookStepKhz
constexpr int kLookStepKhz = 50;
constexpr int kLookPoints = 17;  // od -400 do +400 kHz
constexpr bool isSpread(const int16_t *near, int n) {
  int top = 0;
  for (int i = 1; i < n; i++) {
    if (near[i] > near[top]) top = i;
  }
  int far = 0;
  for (int i = 0; i < n; i++) {
    int d = (i > top ? i - top : top - i) * kLookStepKhz;
    if (d > 250 && near[i] >= near[top] - 10) far++;
  }
  return far >= 4;
}
constexpr bool spreadTest(int from, int to, int step) {
  int16_t p[kLookPoints] = {};
  for (int i = 0; i < kLookPoints; i++) {
    p[i] = i >= from && i <= to && (i - from) % step == 0 ? -70 : -100;
  }
  return isSpread(p, kLookPoints);
}
static_assert(!spreadTest(8, 8, 1) && !spreadTest(5, 10, 1) &&
              !spreadTest(0, 5, 1) && spreadTest(0, 16, 1) &&
              spreadTest(0, 16, 2));

// Kroki zakresu do sprawdzenia, czy w tej samej chwili głośno jest też daleko
constexpr int kProbes = 4;
constexpr int probeBin(int bin, int bins, int k) {
  int step = bins / 5 < 15 ? bins / 5 : 15;  // najwyżej co 6 MHz
  int d = (k / 2 + 1) * step;
  return (bin + (k % 2 ? bins - d : d)) % bins;
}
constexpr bool probesOk() {
  for (const ScanRange &r : SCAN_RANGES) {
    int n = scanBins(r);
    for (int i = 0; i < n; i++) {
      for (int k = 0; k < kProbes; k++) {
        int p = probeBin(i, n, k);
        int d = p > i ? p - i : i - p;
        if (p < 0 || p >= n || d < 3) return false;  // min. 1,2 MHz dalej
      }
    }
  }
  return true;
}
static_assert(probesOk());

// Najmocniejszy odczyt z kilkunastu ms, więc próg wyższy niż kHitDb.
// Dużo słabszy od badanego sygnału = jego echo albo coś bez związku
constexpr bool isProbeLoud(int floor16, int dbm, int signalDbm) {
  return dbm * 16 >= floor16 + 14 * 16 && dbm >= signalDbm - 20;
}
static_assert(isProbeLoud(-100 * 16, -75, -65) &&
              !isProbeLoud(-100 * 16, -88, -80) &&
              !isProbeLoud(-100 * 16, -70, -40));

enum class SignalKind : uint8_t { Unknown, OnOff, Steady };

// Próbki mocy jednego nadania: moc skacze = OOK, stała = FSK
constexpr SignalKind signalKind(const int8_t *dbm, int n, int peak) {
  int last = -1;
  for (int i = 0; i < n; i++) {
    if (dbm[i] >= peak - 10) last = i;
  }
  if (last < 20) return SignalKind::Unknown;
  int changes = 0;
  bool was = true;
  for (int i = 0; i <= last; i++) {
    bool on = dbm[i] >= peak - 10;
    if (on != was) changes++;
    was = on;
  }
  return changes >= 4   ? SignalKind::OnOff
         : changes == 0 ? SignalKind::Steady
                        : SignalKind::Unknown;
}

constexpr SignalKind kindTest(int period, int length) {
  int8_t s[60] = {};
  for (int i = 0; i < 60; i++) {
    s[i] = i < length && (period == 0 || i / period % 2 == 0) ? -50 : -100;
  }
  return signalKind(s, 60, -50);
}
static_assert(kindTest(0, 60) == SignalKind::Steady &&
              kindTest(0, 40) == SignalKind::Steady &&
              kindTest(3, 60) == SignalKind::OnOff &&
              kindTest(0, 10) == SignalKind::Unknown);

}  // namespace Gw
