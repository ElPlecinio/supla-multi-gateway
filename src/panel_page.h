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
