# Multibramka Supla: Bluetooth, 433 MHz i 868 MHz

Program dla płytki ESP32-S3 N16R8, który przekazuje do [Supli](https://www.supla.org)
odczyty czujników radiowych. Urządzenia dodaje się w przeglądarce przyciskiem
„Dodaj”, bez zmian w kodzie.

Co obsługuje:

- **Bluetooth**: termometry i inne czujniki rozpoznawane przez bibliotekę Theengs Decoder
- **433 MHz**: piloty ze stałym kodem, stacje pogody i czujniki z rtl_433
- **868 MHz**: licznik wody Apator z nakładką radiową (potrzebny własny klucz)
- **nadawanie na 433 MHz**: przycisk w Supli, który powtarza kod pilota

To projekt hobbystyczny, nadal w budowie. Nie jest powiązany z firmą AC Software.

## Jak to działa

```mermaid
flowchart LR
  A[Czujniki Bluetooth] --> G
  B[Piloty i czujniki 433 MHz] --> R1[CC1101 433] --> G
  C[Licznik wody 868 MHz] --> R2[CC1101 868] --> G
  G[ESP32-S3] -- WiFi --> S[Supla]
  G -. nadawanie 433 .-> D[Gniazdka, bramy]
```

## Podłączenie

![Schemat podłączenia dwóch modułów CC1101 do ESP32-S3](docs/podlaczenie.svg)

Kropka oznacza połączenie, skrzyżowanie bez kropki to dwa osobne przewody.
3V3, GND, SCK, MISO i MOSI wychodzą z jednej nóżki płytki i idą do obu modułów.
Układ nóżek jest jak w ESP32-S3-DevKitC-1; na innej płytce kieruj się napisami.

| Moduł 433 MHz | Moduł 868 MHz |
|---|---|
| ![Nóżki modułu 433](docs/modul-433.svg) | ![Nóżki modułu 868](docs/modul-868.svg) |

| Sygnał | ESP32-S3 | CC1101 433 | CC1101 868 |
|---|---|---|---|
| zasilanie 3,3 V | 3V3 | VCC | VCC |
| masa | GND | GND | GND |
| SCK (wspólny) | GPIO12 | SCK | SCLK |
| MISO (wspólny) | GPIO13 | MISO | MISO |
| MOSI (wspólny) | GPIO11 | MOSI | MOSI |
| CSN 433 | GPIO10 | CSN | – |
| GDO0 433 | GPIO4 | GDO0 | – |
| GDO2 433 | GPIO5 | GDO2 | – |
| CSN 868 | GPIO14 | – | CSN |
| GDO0 868 | GPIO6 | – | GDO0 |

Zanim włączysz zasilanie:

- **Kolejność nóżek sprawdź na napisach swojego modułu.** Rysunek pokazuje Ebyte
  E07-M1101D (433) i popularny zielony moduł (868); inne mogą mieć inną.
- Moduły zasilaj **tylko z 3V3**. Napięcie 5 V je niszczy.
- Najpierw podłącz anteny, każdą do swojego pasma, dopiero potem zasilanie.
- Przewody daj krótkie, do około 10 cm. Gdy coś się grzeje, od razu odłącz USB.

Części opcjonalne: pamięć FRAM MB85RC256V (SDA GPIO8, SCL GPIO9) i zewnętrzna
dioda stanu (GPIO2, przez rezystor). Bluetooth i WiFi są w samej płytce.

## Pierwsze uruchomienie

1. Zbuduj i wgraj program przez USB: `pio run -e s3 -t upload` (PlatformIO).
2. Połącz się z siecią WiFi, którą nadaje bramka, i otwórz `http://192.168.4.1`.
3. Ustaw hasło panelu, a potem WiFi i dane konta Supla.

Hasło chroni cały panel. W „Konfiguracji bramki” można ustawić, żeby pytała o nie
tylko przy zmianach; odczyty zobaczy wtedy każdy w Twojej sieci WiFi.

## Klucz licznika wody

Bramka sama używa klucza fabrycznego Apatora (same zera). Gdy nie pasuje, licznik
pojawi się w „Wykryte w pobliżu” z polem na klucz AES (32 znaki). Klucz ma właściciel
licznika, zwykle wodociągi. Bramka zapisze go tylko wtedy, gdy odczyta nim odebrane
ramki. Klucza nie ma w kopii ustawień. Sprawdzone tylko na symulowanych ramkach.

## Liczniki wirtualne

Od jednego licznika wody można odjąć do trzech innych, na przykład
dom = główny − ogród. Wynik jest osobnym licznikiem w Supli. Gdy któryś licznik
milczy, wynik stoi, a zaległe zużycie dolicza się po jego powrocie. Licznik
wymieniony przyciskiem „Zamień” nie psuje wyniku.

Sprawdzone tylko na symulowanych odczytach.

## Pomocnik ustawiania anteny

Strona `/zasieg` pokazuje na żywo zasięg wybranego urządzenia i porównuje miejsca:
zmierz, zapisz, przestaw antenę i zmierz ponownie. Miejscom możesz nadać
własne nazwy. Po włączeniu dźwięku każdy odbiór słychać: im wyższy ton, tym lepszy
zasięg.

## Kiedyś widziane

Bramka zapamiętuje niedodane urządzenia, które słyszała: kiedy pierwszy i ostatni
raz, z jakim odczytem i zasięgiem. Domyślnie 20 ostatnich, do ustawienia 5–50.

## Usuwanie urządzeń

Po usunięciu kanału w Supla Cloud bramka usuwa urządzenie także u siebie i wpisuje
je na czarną listę, żeby samo nie wróciło. Odblokujesz je w panelu.

## Aktualizacje

Bramka codziennie po 3 w nocy sprawdza folder [`wydania`](wydania). Nową wersję
pokazuje w panelu, a instaluje ją po kliknięciu (albo automatycznie w nocy, jeśli tak
ustawisz). Plik jest sprawdzany sumą SHA-256, a gdy nowy program nie ruszy,
bramka wraca do poprzedniego.

## Licencja

GPL-3.0-or-later, tekst w pliku [LICENSE](LICENSE). Program korzysta m.in. z bibliotek
supla-device, rtl_433_ESP, RadioLib, Theengs Decoder, NimBLE-Arduino i ArduinoJson.
