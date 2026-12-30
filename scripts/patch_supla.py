"""Poprawka biblioteki SuplaDevice v26.12: strona WWW bez awarii przy braku pamięci.

Sekcja protokołu rezerwuje przy każdym wyświetleniu strony 2 x 4000 bajtów na
pola "Custom CA" i "Broker CA" (MQTT) zwykłym new[]. W czasie łączenia TLS z serwerem Supli na ESP32 bez
PSRAM nie ma tak dużego wolnego bloku, new[] rzuca wyjątek i program się
wywraca (abort, restart w pętli, gdy karta przeglądarki odświeża stronę).
Po poprawce pole zostaje wtedy puste.

Działa jako skrypt PlatformIO (extra_scripts = pre:...) i samodzielnie:
    python scripts/patch_supla.py <katalog biblioteki SuplaDevice>
Można uruchamiać wielokrotnie.
"""
import sys
from pathlib import Path

MARK = "/* GW-PATCH */"

PATCHES = [
    (
        "src/supla/network/html/protocol_parameters.cpp",
        "          char* bufCert = new char[4000];\n"
        "          memset(bufCert, 0, 4000);\n"
        "          if (cfg->getCustomCA(bufCert, 4000)) {",
        "          char* bufCert = new (std::nothrow) char[4000];  " + MARK + "\n"
        "          if (bufCert) memset(bufCert, 0, 4000);\n"
        "          if (bufCert && cfg->getCustomCA(bufCert, 4000)) {",
    ),
    (
        "src/supla/network/html/protocol_parameters.cpp",
        "          char* bufCert = new char[4001];\n"
        "          memset(bufCert, 0, 4001);\n"
        "          if (cfg->getMqttCA(bufCert, 4001)) {",
        "          char* bufCert = new (std::nothrow) char[4001];  " + MARK + "\n"
        "          if (bufCert) memset(bufCert, 0, 4001);\n"
        "          if (bufCert && cfg->getMqttCA(bufCert, 4001)) {",
    ),
    (
        "src/supla/network/html/protocol_parameters.cpp",
        "#include <stdio.h>\n",
        "#include <stdio.h>\n#include <new>  " + MARK + "\n",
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
                "patch_supla: %s wygląda inaczej niż w v26.12, "
                "sprawdź poprawkę" % path
            )
        text = text.replace(old, new)
        path.write_bytes((text.replace("\n", "\r\n") if crlf else text).encode("utf-8"))
        print("patch_supla: poprawiono", rel)


if __name__ == "__main__":
    patch(sys.argv[1])
elif __name__ != "patch_supla":
    # uruchomiony przez PlatformIO jako extra_script (przy imporcie
    # z patch_rtl433.py nic tu nie robimy, tam jest wołane patch())
    Import("env")  # noqa: F821
    patch(
        Path(env.subst("$PROJECT_LIBDEPS_DIR"))  # noqa: F821
        / env.subst("$PIOENV")  # noqa: F821
        / "SuplaDevice"
    )
