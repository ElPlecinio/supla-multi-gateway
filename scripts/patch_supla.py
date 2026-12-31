"""Poprawka biblioteki SuplaDevice v26.12: strona WWW bez awarii przy braku pamięci.

Sekcja protokołu rezerwuje przy każdym wyświetleniu strony 2 x 4000 bajtów na
pola "Custom CA" i "Broker CA" (MQTT) zwykłym new[]. W czasie łączenia TLS z serwerem Supli na ESP32 bez
PSRAM nie ma tak dużego wolnego bloku, new[] rzuca wyjątek i program się
wywraca (abort, restart w pętli, gdy karta przeglądarki odświeża stronę).
Po poprawce pole zostaje wtedy puste.

Kolejne poprawki przekazują do dziennika bramki przyczyny i kody przerw oraz
ograniczają czas wysyłania stron WWW.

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
    # Przyczyny przerw do dziennika bramki (src/link_log.cpp) i wysyłanie stron
    # z limitem czasu
    (
        'src/supla/protocol/supla_srpc.cpp',
        'void Supla::Protocol::SuplaSrpc::onRegisterResult(\n    TSD_SuplaRegisterDeviceResult *registerDeviceResult) {\n',
        'void gwNetNote(int kind, int code); /* GW-PATCH */\nvoid Supla::Protocol::SuplaSrpc::onRegisterResult(\n    TSD_SuplaRegisterDeviceResult *registerDeviceResult) {\n',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '    if (ping() == false) {\n',
        '    if (ping() == false) {\n      gwNetNote(1, (millis() - lastResponseMs) / 1000); /* GW-PATCH */\n',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '    if (registered != 0) {\n      sdc->uptime',
        '    if (registered != 0) {\n      gwNetNote(2, 0); /* GW-PATCH */\n      sdc->uptime',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '  if (srpcIterateResult == SUPLA_RESULT_FALSE) {\n',
        '  if (srpcIterateResult == SUPLA_RESULT_FALSE) {\n    gwNetNote(3, 0); /* GW-PATCH */\n',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '    if (_millis - lastIterateTime > 10 * 1000) {\n',
        '    if (_millis - lastIterateTime > 10 * 1000) {\n      gwNetNote(4, 0); /* GW-PATCH */\n',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '    SUPLA_LOG_WARNING("SRPC write failure; reconnecting");\n',
        '    gwNetNote(5, 0); /* GW-PATCH */\n    SUPLA_LOG_WARNING("SRPC write failure; reconnecting");\n',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '      SUPLA_LOG_DEBUG("Connection fail (%d). Server: %s",\n',
        '      gwNetNote(6, 0); /* GW-PATCH */\n      SUPLA_LOG_DEBUG("Connection fail (%d). Server: %s",\n',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '      sdc->status(STATUS_REGISTERED_AND_READY, F("Registered and ready"));\n',
        '      gwNetNote(7, 0); /* GW-PATCH */\n      sdc->status(STATUS_REGISTERED_AND_READY, F("Registered and ready"));\n',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '  // server rejected registration\n  registered = 2;',
        '  // server rejected registration\n  gwNetNote(9, registerDeviceResult->result_code); /* GW-PATCH */\n  registered = 2;',
    ),
    (
        'src/supla/protocol/supla_srpc.cpp',
        '  firstConnectionAttempt = true;\n  registered = 0;\n',
        '  if (registered == 1) gwNetNote(10, 0); /* GW-PATCH */\n  firstConnectionAttempt = true;\n  registered = 0;\n',
    ),
    (
        'src/SuplaDevice.cpp',
        '    requestNetworkLayerRestart = false;\n    SUPLA_LOG_WARNING(\n',
        '    requestNetworkLayerRestart = false;\n    extern void gwNetNote(int kind, int code); /* GW-PATCH */\n    gwNetNote(8, 0);\n    SUPLA_LOG_WARNING(\n',
    ),
    (
        'src/supla/network/async_client.cpp',
        'Supla::AsyncClient::~AsyncClient() {\n',
        'void gwNetNote(int kind, int code); /* GW-PATCH */\nSupla::AsyncClient::~AsyncClient() {\n',
    ),
    (
        'src/supla/network/async_client.cpp',
        '  const int16_t tlsError = failure == failure_ ? tlsError_ : 0;\n',
        '  const int16_t tlsError = failure == failure_ ? tlsError_ : 0;\n  gwNetNote(16, failure); /* GW-PATCH */\n  gwNetNote(17, tlsError);\n',
    ),
    (
        'src/supla/network/async_client.cpp',
        '        connectionError_ = ConnectionError::CONNECTION_TIMEOUT;\n        stop();\n',
        '        gwNetNote(14, 0); /* GW-PATCH */\n        connectionError_ = ConnectionError::CONNECTION_TIMEOUT;\n        stop();\n',
    ),
    (
        'src/supla/network/esp_async_client.cpp',
        'struct Supla::EspAsyncClient::Tls {\n',
        'void gwNetNote(int kind, int code); /* GW-PATCH */\nstruct Supla::EspAsyncClient::Tls {\n',
    ),
    (
        'src/supla/network/esp_async_client.cpp',
        'bool wouldBlock() {\n  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;\n}',
        'bool wouldBlock() {\n  if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return true;\n  gwNetNote(12, errno); /* GW-PATCH */\n  return false;\n}',
    ),
    (
        'src/supla/network/esp_async_client.cpp',
        '    if (getsockopt(fd_, SOL_SOCKET, SO_ERROR, &error, &length) || error) {\n',
        '    if (getsockopt(fd_, SOL_SOCKET, SO_ERROR, &error, &length) || error) {\n      gwNetNote(12, error); /* GW-PATCH */\n',
    ),
    (
        'src/supla/network/esp_async_client.cpp',
        '  return result > 0 || (result < 0 && wouldBlock());',
        '  if (result == 0) gwNetNote(11, 0); /* GW-PATCH */\n  return result > 0 || (result < 0 && wouldBlock());',
    ),
    (
        'src/supla/network/esp_async_client.cpp',
        '  if (result <= 0) {\n    connectionError_ = ConnectionError::CONNECTION_LOST;',
        '  if (result <= 0) {\n    gwNetNote(result ? 13 : 11, result); /* GW-PATCH */\n    connectionError_ = ConnectionError::CONNECTION_LOST;',
    ),
    (
        'src/supla/network/esp_web_server.cpp',
        'Supla::EspSender::EspSender(::ESPWebServer *req)\n',
        'void gwWebStart(); /* GW-PATCH */\nbool gwWebSend(::ESPWebServer *server, const char *data, int len);\n\nSupla::EspSender::EspSender(::ESPWebServer *req)\n',
    ),
    (
        'src/supla/network/esp_web_server.cpp',
        '  reqHandler->setContentLength(CONTENT_LENGTH_UNKNOWN);\n  reqHandler->sendHeader("X-Frame',
        '  gwWebStart(); /* GW-PATCH */\n  reqHandler->setContentLength(CONTENT_LENGTH_UNKNOWN);\n  reqHandler->sendHeader("X-Frame',
    ),
    (
        'src/supla/network/esp_web_server.cpp',
        '  req->sendContent(buf, size);\n  return true;\n',
        '  return gwWebSend(req, buf, size); /* GW-PATCH */\n',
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
