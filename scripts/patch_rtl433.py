"""Odchudza bibliotekę rtl_433_ESP v0.7.0, żeby TLS Supli miał dość pamięci.

Bez tego na ESP32 bez PSRAM weryfikacja certyfikatu serwera Supli kończy się
brakiem pamięci (błąd "certificate verification" albo TLS 0x2880).

1. Zwalnia tablicę cfg->devices po rejestracji dekoderów: register_protocol()
   i tak robi kopię każdego dekodera, oryginał jest już zbędny (~27 KB).
2. Zmniejsza bufor impulsów z 1200 do 800 (3 bufory, ~10 KB).
3. Przenosi bufor nagrywania impulsów (2 x 6,4 KB) do wolnego IRAM, z którego
   strona WWW i TLS nie mogą korzystać. IRAM znosi tylko dostęp 32-bitowy,
   dlatego kopiowanie, zerowanie i zapis float idą całymi słowami.

4. Ogranicza liczbę kopii sygnałów w zwykłej pamięci (seria zakłóceń zajmowała
   do 38 KB i strona WWW przestawała odpowiadać).

Działa jako skrypt PlatformIO (extra_scripts = pre:...) i samodzielnie:
    python scripts/patch_rtl433.py <katalog biblioteki>
Można uruchamiać wielokrotnie.
"""
import sys
from pathlib import Path

MARK = "/* GW-PATCH */"

PATCHES = [
    (
        "include/pulse_data.h",
        "  1200 // Maximum number of pulses before forcing End Of Package",
        "  800 " + MARK + " // Maximum number of pulses before forcing End Of Package",
    ),
    (
        "src/signalDecoder.cpp",
        "#endif\n    }\n  }\n\n#ifdef MEMORY_DEBUG\n"
        '  logprintfLn(LOG_DEBUG, "Pre xQueueCreate heap',
        "#endif\n    }\n    free(cfg->devices); " + MARK + "\n"
        "    cfg->devices = nullptr;\n  }\n\n#ifdef MEMORY_DEBUG\n"
        '  logprintfLn(LOG_DEBUG, "Pre xQueueCreate heap',
    ),
    (
        "src/rtl_433_ESP.cpp",
        """pulse_data_t* _pulseTrains;
""",
        """pulse_data_t* _pulseTrains;
bool gwDecoderReady();
/* GW-PATCH: bufor nagrywania leży w IRAM, który znosi tylko wyrównany dostęp
   32-bitowy. volatile nie pozwala zamienić pętli na memcpy/memset. */
static_assert(sizeof(pulse_data_t) % 4 == 0, "pulse_data_t");
static inline void gwCopyWords(void* dst, const void* src) {
  volatile uint32_t* d = static_cast<volatile uint32_t*>(dst);
  const volatile uint32_t* s = static_cast<const volatile uint32_t*>(src);
  for (size_t i = 0; i < sizeof(pulse_data_t) / 4; i++) d[i] = s[i];
}
static inline void IRAM_ATTR gwClearWords(void* dst) {
  volatile uint32_t* d = static_cast<volatile uint32_t*>(dst);
  for (size_t i = 0; i < sizeof(pulse_data_t) / 4; i++) d[i] = 0;
}
static inline void gwStoreFloat(float* dst, float value) {
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  *reinterpret_cast<volatile uint32_t*>(dst) = bits;
}
""",
    ),
    (
        "src/rtl_433_ESP.cpp",
        """_pulseTrains = static_cast<pulse_data_t*>(heap_caps_calloc(
        RECEIVER_BUFFER_SIZE, sizeof(pulse_data_t),
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));""",
        """_pulseTrains = static_cast<pulse_data_t*>(heap_caps_malloc(
        RECEIVER_BUFFER_SIZE * sizeof(pulse_data_t),
        MALLOC_CAP_INTERNAL | MALLOC_CAP_32BIT)); /* GW-PATCH */
    for (int i = 0; _pulseTrains && i < RECEIVER_BUFFER_SIZE; i++) {
      gwClearWords(&_pulseTrains[i]);
    }""",
    ),
    (
        "src/rtl_433_ESP.cpp",
        """    memcpy(destination, &_pulseTrains[currentTrain], sizeof(pulse_data_t));
    memset(&_pulseTrains[currentTrain], 0, sizeof(pulse_data_t));
""",
        """    gwCopyWords(destination, &_pulseTrains[currentTrain]); /* GW-PATCH */
    gwClearWords(&_pulseTrains[currentTrain]);
""",
    ),
    (
        "src/rtl_433_ESP.cpp",
        """memset(&_pulseTrains[_actualPulseTrain], 0, sizeof(pulse_data_t));""",
        """gwClearWords(&_pulseTrains[_actualPulseTrain]); /* GW-PATCH */""",
    ),
    (
        "src/rtl_433_ESP.cpp",
        """_pulseTrains[_actualPulseTrain].centerfreq_hz =
                receiveFrequencyMhz * 1.0e6f;""",
        """gwStoreFloat(&_pulseTrains[_actualPulseTrain].centerfreq_hz,
                         receiveFrequencyMhz * 1.0e6f); /* GW-PATCH */""",
    ),
    # 4. Kopie sygnałów po 6,4 KB: najwyżej 2 naraz zamiast 6. Nadmiar czeka w
    #    buforze nagrywania w IRAM (4 miejsca zamiast 2), więc nic nie ginie.
    (
        "src/rtl_433_ESP.h",
        '#define RECEIVER_BUFFER_SIZE 2',
        '#define RECEIVER_BUFFER_SIZE 4 /* GW-PATCH */',
    ),
    (
        "src/signalDecoder.cpp",
        "rtl_433_Queue = xQueueCreate(5, sizeof(pulse_data_t*));",
        "rtl_433_Queue = xQueueCreate(1, sizeof(pulse_data_t*)); " + MARK,
    ),
    (
        "src/signalDecoder.cpp",
        "void processSignal(pulse_data_t* rtl_pulses) {\n",
        "bool gwDecoderReady() { " + MARK + "\n"
        "  return rtl_433_Queue && uxQueueSpacesAvailable(rtl_433_Queue) > 0;\n"
        "}\n\nvoid processSignal(pulse_data_t* rtl_pulses) {\n",
    ),
    (
        "src/rtl_433_ESP.cpp",
        "    if (_pulseTrains &&\n        _pulseTrains[_avaiablePulseTrain].num_pulses > 0) {",
        "    if (_pulseTrains && gwDecoderReady() && " + MARK + "\n"
        "        _pulseTrains[_avaiablePulseTrain].num_pulses > 0) {",
    ),
]


def patch(lib_dir):
    for rel, old, new in PATCHES:
        path = Path(lib_dir) / rel
        raw = path.read_bytes().decode("utf-8")
        crlf = "\r\n" in raw
        text = raw.replace("\r\n", "\n")
        if new in text:
            continue
        if text.count(old) != 1:
            raise RuntimeError(
                "patch_rtl433: %s wygląda inaczej niż w v0.7.0, "
                "sprawdź poprawkę" % path
            )
        text = text.replace(old, new)
        path.write_bytes((text.replace("\n", "\r\n") if crlf else text).encode("utf-8"))
        print("patch_rtl433: poprawiono", rel)


if __name__ == "__main__":
    patch(sys.argv[1])
else:
    Import("env")  # noqa: F821
    # Mniej buforów WiFi: src/wifi_buffers.cpp
    env.Append(LINKFLAGS=["-Wl,--wrap=esp_wifi_init"])  # noqa: F821
    patch(
        Path(env.subst("$PROJECT_LIBDEPS_DIR"))  # noqa: F821
        / env.subst("$PIOENV")  # noqa: F821
        / "rtl_433_ESP"
    )
    # Poprawka SuplaDevice (strona WWW przy braku pamięci) - osobny plik,
    # wołany stąd, żeby nie zmieniać platformio.ini (pełna przebudowa)
    sys.path.insert(0, str(Path(env.subst("$PROJECT_DIR")) / "scripts"))  # noqa: F821
    import patch_supla  # noqa: E402

    patch_supla.patch(
        Path(env.subst("$PROJECT_LIBDEPS_DIR"))  # noqa: F821
        / env.subst("$PIOENV")  # noqa: F821
        / "SuplaDevice"
    )
