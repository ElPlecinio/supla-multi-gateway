"""Pomija moduł littlefs, gdy Windows go blokuje.

Smart App Control blokuje niepodpisany plik lfs z pakietu littlefs-python, a
PlatformIO wczytuje go zawsze, choć służy tylko do obrazu systemu plików
(buildfs), którego ta bramka nie używa. Zablokowany plik się nie uruchamia,
w jego miejsce wchodzi pusta atrapa.
Użytkownik zgodził się na to 01.01.2027, tylko dla tej bramki.
Aby wrócić do zwykłej drogi, usuń ten skrypt z extra_scripts w platformio.ini.
"""
import sys
import types

try:
    import littlefs  # noqa: F401
except ImportError:
    for name in [m for m in sys.modules if m.split(".")[0] == "littlefs"]:
        del sys.modules[name]

    class LittleFS:
        def __init__(self, *args, **kwargs):
            raise RuntimeError("littlefs zablokowany, buildfs nie zadziała")

    stub = types.ModuleType("littlefs")
    stub.LittleFS = LittleFS
    stub.lfs = types.ModuleType("littlefs.lfs")
    sys.modules["littlefs"] = stub
    sys.modules["littlefs.lfs"] = stub.lfs
    print("skip_littlefs: moduł littlefs pominięty")
