// ESP32 Supla Multi-Gateway - konfiguracja części radiowej (ESP32-C3)
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#define GW_NAME "Multibramka BLE 433 868"
// Wersja protokołu Supli; 25 = pierwsza, która przesyła grupy (podurządzenia)
#define GW_PROTO 25
#define GW_STR2(x) #x
#define GW_STR(x) GW_STR2(x)
#define GW_SW_VERSION "0.7.11-s3-p" GW_STR(GW_PROTO)
static_assert(sizeof(GW_SW_VERSION) <= 21, "Supla przyjmuje 20 znaków");
#define GW_HOSTNAME_PREFIX "SUPLA-RF-GW"

// Urządzenia radiowe dodaje się na stronie płytki przyciskiem "Dodaj".
// Każde dostaje tyle kanałów Supli, ile pomiarów nadaje (np. stacja pogody:
// temperatura z wilgotnością + wiatr + deszcz). Lista: /rf_devices.bin.
#define RF_DEV_MAX RF_CH_MAX  // miejsce na liście; o dodaniu decyduje channelRoom()
#define RF_RAM_RESERVE (15 * 1024)  // tyle RAM ma zawsze zostać wolne
#define RF_RAM_PER_CH 128           // najmniejszy przyjmowany koszt kanału
#define RF_DEV_MAX_CH 12     // ile kanałów może mieć jedno urządzenie
#define RF_NAME_MAX 32       // długość nazwy nadanej przez użytkownika

// Maksymalna długość klucza urządzenia, np. "Nexus-TH/123/1"
#define RF_KEY_MAX 40

// Po ilu minutach bez danych czujnik pokazuje "brak odczytu"
#define RF_TH_TIMEOUT_MIN 30

// Lokalizator Bluetooth niesłyszany przez tyle minut = "nie ma"
#define RF_PRESENCE_MIN 5

// Pilot powtarza ramkę kilka razy w jednym naciśnięciu - kolejne
// wystąpienia tego samego klucza w tym czasie są ignorowane
// Jedno nadanie pilota = jedno naciśnięcie (biblioteka zgłasza je na końcu
// nadania razem z długością). Nadania z przerwą krótszą niż RF_BTN_MERGE_MS
// to jedno naciśnięcie (zanik odbioru). Nadanie dłuższe niż RF_BTN_HOLD_MS =
// przytrzymanie. Po RF_BTN_MULTI_MS ciszy seria jest wysyłana jako 1x..5x.
#define RF_BTN_MERGE_MS 110

// Strona WWW tylko przy dość dużym wolnym bloku pamięci; w czasie łączenia TLS
// z Suplą zamiast strony idzie krótki komunikat 503 (inaczej abort i restart)
#define GW_WEB_MIN_BLOCK 10000  // największy bufor strony ma 4 KB
#define GW_WEB_MIN_FREE 14000   // tylko pamięć 8-bitowa (bez IRAM)
#define RF_BTN_HOLD_MS 800
#define RF_BTN_MULTI_MS 600

// Odchyłka kwarcu modułu CC1101 868 w Hz, wartość początkowa. Odbiornik sam
// dostraja się do liczników, a po 2 min ciszy próbuje innych wartości.
#define WMBUS_OFFSET_HZ 77000

// Ile ostatnio usłyszanych urządzeń pokazuje panel WWW
#define RF_DISCOVERED_MAX 24
#define RF_VIRT_MAX 4          // liczniki wirtualne
#define RF_SEEN_DEFAULT 20     // wpisy na liście "Kiedyś widziane"
#define RF_SEEN_MIN 5
#define RF_SEEN_MAX 50
#define RF_NEARBY_MIN 30       // tyle minut ciszy = już nie "w pobliżu"

// Adres FRAM MB85RC256V na I2C (A0..A2 = GND)
#define FRAM_I2C_ADDR 0x50
#define FRAM_SIZE_BYTES 32768

// Pozostałe piny ustawiane są w platformio.ini (build_flags)
#ifndef STATUS_LED_GPIO
#define STATUS_LED_GPIO 8
#endif
#ifndef STATUS_LED_INVERTED
#define STATUS_LED_INVERTED true  // true = dioda świeci przy LOW
#endif
#ifndef RGB_LED_GPIO
#define RGB_LED_GPIO 48  // dioda RGB na płytce S3
#endif
#ifndef GW_BOARD_NAME
#define GW_BOARD_NAME "ESP32"
#endif
#ifndef CONFIG_BUTTON_GPIO
#define CONFIG_BUTTON_GPIO 9
#endif
#ifndef FRAM_SDA
#define FRAM_SDA 20
#endif
#ifndef FRAM_SCL
#define FRAM_SCL 21
#endif

// Kanały urządzeń mają numery 0-123, dalej są kanały samej bramki.
// Nie zmieniać: Supla pamięta kanały po numerach.
#define RF_CH_MAX 124
#define RF_CH_ALARM 124    // "Alarm czujników"
#define RF_CH_SWITCH 125   // 125-127: "Auto dodawanie"
#define RF_SILENT_HOURS 6  // domyślny czas ciszy do alarmu, zmiana w panelu
#define RF_AUTO_ADD_MIN 10    // po ilu minutach auto dodawanie się wyłącza
#define RF_AUTO_WAIT_MS 6000  // zbiera kilka urządzeń przed jednym restartem
#define RF_BLOCK_MAX 40       // ile urządzeń mieści czarna lista
