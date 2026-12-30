"""Składa pliki tej bramki esptoolem uruchomionym przez Pythona.

Smart App Control w Windows blokuje niepodpisany esptool.exe z PlatformIO.
Użytkownik zgodził się na to obejście 29.12.2026, tylko dla tej bramki.
Aby wrócić do zwykłej drogi, usuń ten skrypt z extra_scripts w platformio.ini.
"""
Import("env")  # noqa: F821

env.Replace(OBJCOPY='"$PYTHONEXE" -X utf8 -m esptool')  # noqa: F821
