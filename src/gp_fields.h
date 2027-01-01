// Pomiary z Theengs (Bluetooth) i rtl_433 (433 MHz), które nie mają własnego typu kanału w bramce.
// Każdy trafia do Supli jako pomiar ogólny (albo termometr, gdy isTemp).
// Numer wiersza jest zapisywany w pliku z listą urządzeń, dlatego nowe pola
// dopisuj wyłącznie na końcu (najwyżej 64).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

namespace Gw {

struct GpField {
  const char *key;    // nazwa pola w Theengs albo klucz z meter_fields.h
  const char *label;  // opis w panelu i w Supli
  const char *unit;
  uint8_t precision;
  bool isTemp;
};

constexpr GpField GP_FIELDS[] = {
    {"co2", "CO2", "ppm", 0, false},
    {"pm25", "pył PM2.5", "µg/m³", 0, false},
    {"pm10", "pył PM10", "µg/m³", 0, false},
    {"for", "formaldehyd", "mg/m³", 3, false},
    {"fer", "nawożenie gleby", "µS/cm", 0, false},
    {"weight", "waga", "kg", 2, false},
    {"weight_g", "waga", "g", 1, false},
    {"impedance", "impedancja", "Ω", 0, false},
    {"lvl_cm", "poziom", "cm", 1, false},
    {"level", "poziom", "%", 0, false},
    {"position", "pozycja", "%", 0, false},
    {"rot", "obrót", "°", 1, false},
    {"gravity", "gęstość", "SG", 3, false},
    {"tempc1", "temperatura 1", "°C", 1, true},
    {"tempc2", "temperatura 2", "°C", 1, true},
    {"tempc3", "temperatura 3", "°C", 1, true},
    {"tempc4", "temperatura 4", "°C", 1, true},
    {"tempc5", "temperatura 5", "°C", 1, true},
    {"tempc6", "temperatura 6", "°C", 1, true},
    {"tempc2_dp", "punkt rosy", "°C", 1, true},
    {"volt", "napięcie", "V", 2, false},
    {"volt_batt", "napięcie akumulatora", "V", 2, false},
    {"volt_batt_1", "napięcie akumulatora 1", "V", 2, false},
    {"volt_batt_2", "napięcie akumulatora 2", "V", 2, false},
    {"volt_batt_3", "napięcie akumulatora 3", "V", 2, false},
    {"volt_in", "napięcie wejściowe", "V", 2, false},
    {"volt_out", "napięcie wyjściowe", "V", 2, false},
    {"volt_aux", "napięcie dodatkowe", "V", 2, false},
    {"volt_mid", "napięcie środkowe", "V", 2, false},
    {"current", "prąd", "A", 2, false},
    {"current_batt", "prąd akumulatora", "A", 2, false},
    {"current_batt_1", "prąd akumulatora 1", "A", 2, false},
    {"current_batt_2", "prąd akumulatora 2", "A", 2, false},
    {"current_batt_3", "prąd akumulatora 3", "A", 2, false},
    {"current_in", "prąd wejściowy", "A", 2, false},
    {"current_out", "prąd wyjściowy", "A", 2, false},
    {"current_load", "prąd obciążenia", "A", 2, false},
    {"current_ac", "prąd AC", "A", 2, false},
    {"soc", "naładowanie", "%", 1, false},
    {"consumed_ah", "zużyty ładunek", "Ah", 1, false},
    {"ttg", "pozostały czas", "min", 0, false},
    {"pv_power", "moc paneli", "W", 0, false},
    {"yield_today", "uzysk dzisiaj", "kWh", 2, false},
    {"energy", "energia", "kWh", 3, false},
    {"litres", "zużycie wody", "l", 1, false},
    {"sum_kwh", "licznik energii", "kWh", 3, false},
    {"sum_m3", "licznik", "m³", 3, false},
    {"avg_kw", "moc średnia", "kW", 3, false},
    {"bpm", "tętno", "/min", 0, false},
    {"steps", "kroki", "", 0, false},
    // 433 MHz, zob. meter_fields.h
    {"power_w", "moc", "W", 1, false},
    {"current_l1", "prąd fazy 1", "A", 1, false},
    {"current_l2", "prąd fazy 2", "A", 1, false},
    {"current_l3", "prąd fazy 3", "A", 1, false},
    {"power_l1", "moc 1", "W", 0, false},
    {"power_l2", "moc 2", "W", 0, false},
    {"power_l3", "moc 3", "W", 0, false},
    {"dist_cm", "odległość do cieczy", "cm", 0, false},
};
constexpr int GP_COUNT = sizeof(GP_FIELDS) / sizeof(GP_FIELDS[0]);
static_assert(GP_COUNT <= 64, "maska gpMask ma 64 bity");

}  // namespace Gw
