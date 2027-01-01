// Prąd, moc, energia i poziom zbiornika z rtl_433 (433 MHz) -> GP_FIELDS.
// Bez sprzętu: na końcu sprawdzenie na symulowanych ramkach.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

#include "gp_fields.h"

namespace Gw {

constexpr bool sameText(const char *a, const char *b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

// Numer wiersza GP_FIELDS, -1 = nie ma takiego
constexpr int gpFind(const char *key) {
  for (int i = 0; i < GP_COUNT; i++) {
    if (sameText(GP_FIELDS[i].key, key)) return i;
  }
  return -1;
}

struct MeterField {
  const char *name;  // pole rtl_433
  const char *key;   // klucz w GP_FIELDS
};

constexpr MeterField METER_FIELDS[] = {
    {"power_W", "power_w"},        {"current_A", "current"},
    {"voltage_V", "volt"},         {"energy_kWh", "energy"},
    {"current_1_A", "current_l1"}, {"current_2_A", "current_l2"},
    {"current_3_A", "current_l3"}, {"power1_W", "power_l1"},
    {"power2_W", "power_l2"},      {"power3_W", "power_l3"},
    {"depth_cm", "dist_cm"},
};

constexpr bool meterFieldsOk() {
  for (const MeterField &f : METER_FIELDS) {
    if (gpFind(f.key) < 0) return false;
  }
  return true;
}
static_assert(meterFieldsOk(), "brak klucza w GP_FIELDS");

// get(nazwa, &wartość) = czy pole jest w ramce. Wynik: maska GP_FIELDS.
template <typename Get>
constexpr uint64_t readMeter(Get get, float *gp) {
  double v = 0;
  // Samo napięcie to zwykle zasilanie czujnika, a nie pomiar sieci
  const bool mains = get("power_W", &v) || get("current_A", &v);
  uint64_t mask = 0;
  for (const MeterField &f : METER_FIELDS) {
    if (!get(f.name, &v)) continue;
    if (sameText(f.name, "voltage_V") && !mains) continue;
    // Czujniki zbiornika: 0 (Oil) i 1500 (TS-FT002) = brak odczytu
    if (sameText(f.name, "depth_cm") && (v <= 0 || v >= 1500)) continue;
    int i = gpFind(f.key);
    mask |= 1ULL << i;
    gp[i] = static_cast<float>(v);
  }
  return mask;
}

// ---- Symulowane ramki

struct TestField {
  const char *name;
  double value;
};

// Czy z ramki wychodzą dokładnie te pomiary (klucze GP_FIELDS)
template <int N, int M>
constexpr bool meterTest(const TestField (&frame)[N],
                         const TestField (&want)[M]) {
  float gp[GP_COUNT] = {};
  uint64_t mask = readMeter(
      [&](const char *name, double *out) {
        for (const TestField &f : frame) {
          if (!sameText(f.name, name)) continue;
          *out = f.value;
          return true;
        }
        return false;
      },
      gp);
  uint64_t expected = 0;
  for (const TestField &w : want) {
    if (!w.name[0]) continue;  // "" = nic
    int i = gpFind(w.name);
    if (i < 0 || gp[i] != static_cast<float>(w.value)) return false;
    expected |= 1ULL << i;
  }
  return mask == expected;
}

// Revolt ZX-7717: moc i energia przychodzą w osobnych ramkach
static_assert(meterTest({{"id", 2005}, {"current_A", 0.604},
                         {"voltage_V", 231.2}, {"power_W", 120.5}},
                        {{"current", 0.604}, {"volt", 231.2},
                         {"power_w", 120.5}}));
static_assert(meterTest({{"id", 2005}, {"energy_kWh", 12.34}},
                        {{"energy", 12.34}}));
// Zero to prawidłowy odczyt: urządzenie w gniazdku jest wyłączone
static_assert(meterTest({{"current_A", 0}, {"voltage_V", 230}, {"power_W", 0}},
                        {{"current", 0}, {"volt", 230}, {"power_w", 0}}));
static_assert(meterTest({{"current_1_A", 1.5}, {"current_2_A", 0},
                         {"current_3_A", 7.2}},
                        {{"current_l1", 1.5}, {"current_l2", 0},
                         {"current_l3", 7.2}}));
static_assert(meterTest({{"power1_W", 100}, {"power2_W", 200},
                         {"power3_W", 300}, {"energy_kWh", 5}},
                        {{"power_l1", 100}, {"power_l2", 200},
                         {"power_l3", 300}, {"energy", 5}}));
static_assert(meterTest({{"depth_cm", 45}, {"temperature_C", 9.5}},
                        {{"dist_cm", 45}}));
static_assert(meterTest({{"depth_cm", 1500}}, {{"", 0}}) &&
              meterTest({{"depth_cm", 0}}, {{"", 0}}));
// Zwykły termometr i napięcie baterii czujnika nie dają nowych kanałów
static_assert(meterTest({{"temperature_C", 21}, {"humidity", 50}}, {{"", 0}}) &&
              meterTest({{"voltage_V", 3.1}}, {{"", 0}}));

}  // namespace Gw
