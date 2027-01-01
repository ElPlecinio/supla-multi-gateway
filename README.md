# Multibramka Supla

Bramka na ESP32-S3, która dodaje do [Supli](https://www.supla.org) termometry
Bluetooth, piloty i czujniki 433 MHz oraz radiowy licznik wody. Gotowy program
wgrywasz z przeglądarki, a urządzenia dodajesz przyciskiem „Dodaj”.

![Panel bramki: dodane piloty, nadajnik i licznik wody](docs/panel-dodane.png)

## Co obsługuje

| Radio | Urządzenia |
|---|---|
| **Bluetooth** | termometry i inne czujniki z [listy Theengs Decoder](https://decoder.theengs.io/devices/devices.html), lokalizatory jako „jest / nie ma” |
| **433 MHz** | stacje pogody i czujniki znane rtl_433, piloty ze stałym kodem |
| **433 MHz, nadawanie** | przycisk w Supli, który powtarza kod pilota, np. do gniazdka |
| **868 MHz** | licznik wody Apator z nakładką radiową |

Nie działają piloty z kodem zmiennym i szyfrowane czujniki Bluetooth.

## Co jest potrzebne

- płytka **ESP32-S3 N16R8** (16 MB flash, 8 MB PSRAM)
- do 433 MHz: moduł CC1101 433 MHz (np. Ebyte E07-M1101D) i antena
- do 868 MHz: moduł CC1101 868 MHz i antena
- krótkie przewody, do około 10 cm

Do samego Bluetooth wystarczy goła płytka. Moduły radiowe możesz dołożyć później.

## Podłączenie

![Schemat podłączenia dwóch modułów CC1101 do ESP32-S3](docs/podlaczenie.svg)

Kropka oznacza połączenie, skrzyżowanie bez kropki to dwa osobne przewody.
3V3, GND, SCK, MISO i MOSI idą z płytki do obu modułów.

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
- Gdy coś się grzeje, od razu odłącz USB.

Opcjonalnie: pamięć FRAM MB85RC256V (SDA GPIO8, SCL GPIO9) i zewnętrzna dioda stanu
(GPIO2, przez rezystor).

## Instalacja

Potrzebujesz komputera z Chrome albo Edge i kabla USB, który przesyła dane.

1. Pobierz plik
   [bramka-s3-0.7.15-pierwsza-instalacja.bin](https://github.com/ElPlecinio/supla-multi-gateway/raw/main/wydania/bramka-s3-0.7.15-pierwsza-instalacja.bin).
2. Podłącz płytkę do komputera. Jeśli ma dwa gniazda USB, użyj opisanego UART lub COM.
3. Otwórz <https://espressif.github.io/esptool-js/>, kliknij **Connect** i wybierz port płytki.
4. Wskaż pobrany plik, a w polu **Flash Address** wpisz `0x0`.
5. Kliknij **Program** i poczekaj do końca.
6. Naciśnij na płytce przycisk RST. Dioda zacznie migać na niebiesko.

Gdy płytka nie chce się połączyć, przytrzymaj BOOT, naciśnij krótko RST, puść BOOT
i spróbuj ponownie.

> Ten plik jest tylko do pierwszej instalacji. Wgrany ponownie skasuje ustawienia WiFi,
> konta i hasło. Później używaj aktualizacji z panelu.

## Pierwsze uruchomienie

1. Połącz telefon lub komputer z siecią WiFi bramki; jej nazwa zaczyna się od
   `SUPLA-RF-GW`.
2. Otwórz `http://192.168.4.1` i ustaw hasło. Później logujesz się jako `admin` i tym hasłem.
3. Wpisz swoją sieć WiFi, serwer Supla i e-mail konta, a potem zapisz.
4. W Supla Cloud musi być włączone dodawanie nowych urządzeń. Po chwili pojawi się tam bramka.

Potem panel otwierasz pod adresem IP bramki; znajdziesz go na liście urządzeń w routerze.

**Nie pamiętasz hasła albo zmieniasz WiFi?** Przytrzymaj przycisk BOOT, aż dioda zacznie
migać na niebiesko, i znowu połącz się z siecią bramki.

## Jak używać

### Dodawanie urządzeń

W panelu, w „Wykryte w pobliżu”, są urządzenia, które bramka słyszy. Kliknij „Dodaj”,
a kanały pojawią się w Supli. Pilota najpierw naciśnij, żeby bramka go usłyszała.

Możesz też włączyć w Supli „Auto dodawanie”, osobno dla Bluetooth, 433 i 868. Po
10 minutach wyłączy się samo.

![Lista „Wykryte w pobliżu” z przyciskiem „Dodaj”](docs/panel-wykryte.png)

### Wymiana i usuwanie

- **Zamień**: gdy czujnik po wymianie baterii ma nowy numer albo wstawiasz w jego miejsce
  taki sam nowy. Przycisk jest przy nowym czujniku w „Wykryte w pobliżu”, a kanał w Supli
  zostaje ten sam.
- **Usuwanie**: w panelu albo przez usunięcie kanału w Supla Cloud. Urządzenie usunięte
  w Supla Cloud trafia na czarną listę, żeby samo nie wróciło. Odblokujesz je w panelu.

### Nadawanie na 433 MHz

Naciśnij pilota, a potem przy nim w panelu kliknij „Nadajnik” (albo „Zrób nadajnik”,
jeśli pilot jest już dodany). W Supli powstanie przycisk, który wysyła ten sam kod.
Działa z pilotami o stałym, 24-bitowym kodzie.

### Licznik wody

Licznik z kluczem fabrycznym odczytuje się od razu. Gdy klucz nie pasuje, w „Wykryte
w pobliżu” zobaczysz pole na klucz AES (32 znaki). Klucz ma właściciel licznika, zwykle
wodociągi. Własny klucz jest na razie sprawdzony tylko na symulowanych ramkach.

### Liczniki wirtualne

Od jednego licznika wody można odjąć do trzech innych, na przykład
dom = główny − ogród. Wynik jest osobnym licznikiem w Supli. Gdy któryś licznik milczy,
wynik stoi, a zaległe zużycie dolicza się po jego powrocie. Sprawdzone tylko na
symulowanych odczytach.

### Ustawianie anteny

Strona `/zasieg` pokazuje na żywo zasięg wybranego urządzenia. Zmierz, zapisz miejsce,
przestaw antenę i porównaj. Po włączeniu dźwięku wyższy ton oznacza lepszy zasięg.

<img src="docs/panel-antena.png" alt="Pomocnik ustawiania anteny" width="500">

### Nierozpoznane urządzenia

Strona `/nierozpoznane` (przycisk na dole panelu) pokazuje urządzenia, których bramka
nie umie odczytać. Dla każdego pamięta 10 ostatnich różnych odbiorów i zaznacza różnice
między nimi, co pomaga rozkodować dane.

- 433 MHz: impulsy, grupowane według ich układu; plik dla rtl_433 (wczytanie w rtl_433
  jeszcze niesprawdzone)
- 868 MHz: całe ramki innych liczników wM-Bus T1
- Bluetooth: całe rozgłoszenia, bez urządzeń zmieniających adres; lokalizatory Google
  są łączone po nazwie

Dane zajmują stałe 612 KB pamięci PSRAM i znikają po restarcie. Mogą zawierać numery
urządzeń sąsiadów, więc przejrzyj plik, zanim go komuś wyślesz.

### Pozostałe funkcje

- alarm w Supli, gdy czujnik ma słabą baterię
- „Kiedyś widziane”: niedodane urządzenia, które bramka kiedyś słyszała
- dziennik do 1000 zdarzeń z przyczynami i kodami przerw w WiFi i Supli; po zerwaniu
  połączenia z Suplą bramka sprawdza pingiem router i internet (1.1.1.1); błędy przetrwają brak prądu i znikają
  dopiero przez nowsze błędy albo przycisk „Wyczyść dziennik”
- kopia listy urządzeń do pliku
- podgląd odczytów i dziennik bez hasła, jeśli włączysz go w „Konfiguracji bramki”

## Co pokazuje dioda

| Dioda | Znaczenie |
|---|---|
| zielona, krótko co 4 s | wszystko działa |
| zielona, miga szybko | szuka nowych urządzeń |
| biały błysk | odebrano sygnał 433 |
| błękitny błysk | odebrano licznik 868 |
| niebieska miga | tryb konfiguracji |
| czerwona miga | brak WiFi |
| żółta miga | brak połączenia z Suplą |
| fioletowa, 1 lub 2 mignięcia | nie odpowiada moduł 433 (1) lub 868 (2) |
| biała ciągle | trwa aktualizacja, nie odłączaj zasilania |

Fioletowa miga też wtedy, gdy danego modułu po prostu nie masz.

## Aktualizacja

Bramka codziennie po 3 w nocy sprawdza, czy jest nowa wersja. W panelu otwórz
„Aktualizacja i kopia ustawień” i kliknij „Zainstaluj”. Możesz też włączyć instalowanie
automatyczne. Ustawienia i urządzenia zostają, a gdy nowy program nie ruszy, bramka
wraca do poprzedniego.

### Wersje główne i testowe (dev)

| | główna | testowa |
|---|---|---|
| numer | `0.7.16` | `0.7.16-dev1` |
| gałąź | [`main`](https://github.com/ElPlecinio/supla-multi-gateway/tree/main) | [`dev`](https://github.com/ElPlecinio/supla-multi-gateway/tree/dev) |
| dla kogo | dla wszystkich | do prób, może mieć błędy |

Od wersji 0.7.16 na stronie aktualizacji jest pole „Pokaż wersje testowe (dev)”.
Po włączeniu możesz wybrać dowolną z 10 ostatnich wersji testowych, także starszą, albo
wrócić do najnowszej głównej. Przed instalacją starszej wersji zapisz kopię ustawień.
Automatycznie instalują się tylko wersje główne.

Plik do ręcznego wgrania na tej samej stronie znajdziesz w folderze [`wydania`](wydania).
Wybierz ten bez dopisku „pierwsza-instalacja”.

## Dla programistów

Kod jest w folderze `src`. Projekt buduje się w PlatformIO: `pio run -e s3`.

## Licencja

GPL-3.0-or-later, tekst w pliku [LICENSE](LICENSE). Program korzysta m.in. z bibliotek
supla-device, rtl_433_ESP, RadioLib, Theengs Decoder, NimBLE-Arduino i ArduinoJson.

To projekt hobbystyczny, nadal w budowie. Nie jest powiązany z firmą AC Software.
