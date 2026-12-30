// Układ strony głównej: zamiast jednego "Additional Settings" osobne sekcje
// (Konfiguracja bramki, Dodane urządzenia, Wykryte w pobliżu, Czarna lista).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <supla/network/html_element.h>
#include <supla/network/html_generator.h>
#include <supla/network/web_sender.h>

#include "rf_devices.h"

namespace Gw {

class PanelPage : public Supla::HtmlGenerator {
 public:
  void sendForm(Supla::WebSender *sender) override {
    // Biblioteka zwęża formularz do 500 px
    sender->send("<style>.form{max-width:960px}</style>");
    sender->send("<form id=\"cfgform\" method=\"post\"><div class=\"box\">");
    sender->sendCsrfField();
    sendSection(sender, Supla::HTML_SECTION_NETWORK);
    sender->send("</div>");
    sendSection(sender, Supla::HTML_SECTION_PROTOCOL);
    sender->send("<div class=\"box\"><h3>Konfiguracja bramki</h3>");
    sendSection(sender, Supla::HTML_SECTION_FORM);
    sender->send("</div>");
    // Urządzenia radiowe same rysują swoje sekcje
    if (auto radio = rfDevices.webElement()) radio->send(sender);
    sendButtons(sender);
    sender->send("</form>");
  }

  // Przypięte do dołu ekranu, żeby nie przewijać całej strony
  void sendSubmitButton(Supla::WebSender *sender) override {
    sender->send(
        "<style>.gwsave{position:sticky;bottom:0;z-index:5;display:flex;"
        "gap:8px;padding:8px 0;background:#00d151}"
        ".gwsave button{flex:1;width:auto;min-width:0;margin:0;"
        "padding:10px 8px;font-size:15px;line-height:1.3}</style>"
        "<div class=\"gwsave\"><button type=\"submit\">Zapisz</button>"
        "<button type=\"button\" onclick=\"saveAndReboot();\">"
        "Zapisz i uruchom ponownie</button></div>"
        "<input type=\"hidden\" name=\"rbt\" value=\"0\">");
  }

 private:
  static void sendSection(Supla::WebSender *sender,
                          Supla::HtmlSection section) {
    for (auto el = Supla::HtmlElement::begin(); el; el = el->next()) {
      if (el->section == section && el != rfDevices.webElement()) {
        el->send(sender);
      }
      delay(0);
    }
  }
};

}  // namespace Gw
