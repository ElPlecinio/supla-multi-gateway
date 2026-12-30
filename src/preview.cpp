// SPDX-License-Identifier: GPL-3.0-or-later
#include "preview.h"

#include <SuplaDevice.h>
#include <supla/device/register_device.h>
#include <supla/network/esp_web_server.h>

#include "rf_devices.h"

namespace Gw {
namespace {

WebServer *web = nullptr;

void sendBody(Supla::WebSender *sender) {
  bool online = SuplaDevice.getCurrentStatus() == STATUS_REGISTERED_AND_READY;
  sender->send(online ? "<p class=\"ok\">Połączono z Suplą</p>"
                      : "<p class=\"bad\">Brak połączenia z Suplą</p>");
  rfDevices.sendPreview(sender);
}

}  // namespace

void previewSendPage() {
  web->sendHeader("Cache-Control", "no-store");
  Supla::EspSender out(web);
  Supla::WebSender &sender = out;
  sender.send(
      "<!DOCTYPE html><html lang=\"pl\"><head><meta charset=\"utf-8\">"
      "<meta name=\"viewport\" content=\"width=device-width,"
      "initial-scale=1\"><title>Bramka - podgląd</title><style>"
      "body{font:15px/1.5 Helvetica,Arial,sans-serif;background:#00d151;"
      "margin:0;padding:20px 10px}.b{background:#fff;border-radius:10px;"
      "padding:10px 16px;max-width:640px;margin:0 auto}h3{font-weight:300;"
      "font-size:23px;margin:4px 0}h4{margin:14px 0 0}p{margin:4px 0}"
      ".b>a{display:block;color:#fff;background:#000;border-radius:10px;"
      "padding:10px 16px;margin:10px 0;text-align:center;"
      "text-decoration:none}p.ok{color:#00852b}p.bad{color:#c62828}"
      ".rfg{display:grid;gap:10px;padding:10px 0;"
      "grid-template-columns:repeat(auto-fill,minmax(180px,1fr))}"
      ".rft{border:1px solid #dfe3e8;border-radius:10px;padding:10px 12px;"
      "min-width:0}.rft.warn{border:2px solid #c62828}"
      ".rft .nm{font-weight:bold;overflow-wrap:anywhere}"
      ".rft .val{font-size:26px;line-height:1.3;overflow-wrap:anywhere}"
      ".rft .old{color:#999}.rft .hot{color:#00852b}"
      ".rft small{display:block;color:#666;font-size:12px}"
      ".rft .msg{color:#c62828;font-weight:bold}"
      ".rft .bar{height:6px;border-radius:3px;background:#e6e8eb;"
      "margin:2px 0 6px;overflow:hidden}.rft .bar i{display:block;height:6px}"
      ".rft .ok{background:#00a63f}.rft .mid{background:#e0a100}"
      ".rft .bad{background:#c62828}</style></head><body><div class=\"b\"><h3>");
  sender.sendSafe(Supla::RegisterDevice::getName());
  sender.send("</h3><div id=\"d\">");
  sendBody(&sender);
  sender.send(
      "</div><a href=\"/?panel=1\">Zaloguj się, żeby coś zmienić</a></div>"
      "<script>setInterval(function(){if(document.hidden)return;"
      "fetch('/podglad',{cache:'no-store'}).then(function(r){"
      "return r.ok?r.text():null;}).then(function(t){"
      "if(t)document.getElementById('d').innerHTML=t;})"
      ".catch(function(){});},5000);</script></body></html>");
}

void previewBegin(WebServer *server) {
  web = server;
  web->on("/podglad", HTTP_GET, []() {
    web->sendHeader("Cache-Control", "no-store");
    Supla::EspSender sender(web);
    sendBody(&sender);
  });
}

}  // namespace Gw
