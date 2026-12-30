// SPDX-License-Identifier: GPL-3.0-or-later
#include "gw_settings.h"

#include <stdlib.h>
#include <string.h>
#include <supla/device/register_device.h>
#include <supla/network/html_element.h>
#include <supla/network/web_sender.h>
#include <supla/storage/config.h>
#include <supla/storage/storage.h>

#include "config.h"

namespace Gw {
namespace {

constexpr const char *kSilentKey = "gw_silent_h";
constexpr const char *kAutoKey = "gw_autoupd";
constexpr const char *kPreviewKey = "gw_preview";
constexpr const char *kSeenKey = "gw_seen_n";
constexpr int kNameMax = 60;
const int kHours[] = {2, 6, 12, 24, 48};

class SettingsHtml : public Supla::HtmlElement {
 public:
  SettingsHtml() : Supla::HtmlElement(Supla::HTML_SECTION_FORM) {}

  void send(Supla::WebSender *sender) override {
    sender->labeledField("gwname", "Nazwa bramki", [&]() {
      char buf[96];
      snprintf(buf, sizeof(buf),
               "<input name=\"gwname\" id=\"gwname\" maxlength=\"%d\" "
               "pattern=\"[ -~]+\" title=\"Bez polskich liter\" value=\"",
               kNameMax);
      sender->send(buf);
      sender->sendSafe(Supla::RegisterDevice::getName());
      sender->send("\">");
    });
    int now = silentHours();
    sender->labeledField("gwsilent", "Alarm, gdy czujnik milczy", [&]() {
      sender->selectTag("gwsilent", "gwsilent").body([&]() {
        for (int h : kHours) {
          char t[16];
          snprintf(t, sizeof(t), "%d godz.", h);
          sender->selectOption(h, t, h == now);
        }
      });
    });
    sender->labeledField("gwseen", "Ile urządzeń w „Kiedyś widziane”", [&]() {
      char buf[128];
      snprintf(buf, sizeof(buf),
               "<input type=\"number\" name=\"gwseen\" id=\"gwseen\" "
               "min=\"%d\" max=\"%d\" value=\"%d\">",
               RF_SEEN_MIN, RF_SEEN_MAX, seenLimit());
      sender->send(buf);
    });
    bool open = previewOpen();
    sender->labeledField("gwprev", "Hasło do panelu", [&]() {
      sender->selectTag("gwprev", "gwprev").body([&]() {
        sender->selectOption(0, "od razu, także do podglądu", !open);
        sender->selectOption(1, "dopiero przy zmianach", open);
      });
    });
    bool automatic = autoUpdate();
    sender->labeledField("gwauto", "Nowa wersja programu", [&]() {
      sender->selectTag("gwauto", "gwauto").body([&]() {
        sender->selectOption(0, "tylko pokaż w panelu", !automatic);
        sender->selectOption(1, "zainstaluj sama w nocy", automatic);
      });
    });
  }

  bool handleResponse(const char *key, const char *value) override {
    auto cfg = Supla::Storage::ConfigInstance();
    if (strcmp(key, "gwname") == 0) {
      if (cfg && strlen(value) <= kNameMax && isPlainName(value)) {
        cfg->setDeviceName(value);
        Supla::RegisterDevice::setName(value);
      }
      return true;
    }
    if (strcmp(key, "gwauto") == 0) {
      if (cfg) cfg->setInt8(kAutoKey, atoi(value) == 1 ? 1 : 0);
      return true;
    }
    if (strcmp(key, "gwprev") == 0) {
      if (cfg) cfg->setInt8(kPreviewKey, atoi(value) == 1 ? 1 : 0);
      return true;
    }
    if (strcmp(key, "gwseen") == 0) {
      int v = atoi(value);
      if (cfg && v >= RF_SEEN_MIN && v <= RF_SEEN_MAX) {
        cfg->setInt32(kSeenKey, v);
      }
      return true;
    }
    if (strcmp(key, "gwsilent") == 0) {
      int v = atoi(value);
      for (int h : kHours) {
        if (cfg && h == v) cfg->setInt32(kSilentKey, v);
      }
      return true;
    }
    return false;
  }
};

}  // namespace

void settingsCreateHtml() { new SettingsHtml(); }

bool previewOpen() {
  int8_t v = 0;
  auto cfg = Supla::Storage::ConfigInstance();
  return cfg && cfg->getInt8(kPreviewKey, &v) && v == 1;
}

bool autoUpdate() {
  int8_t v = 0;
  auto cfg = Supla::Storage::ConfigInstance();
  return cfg && cfg->getInt8(kAutoKey, &v) && v == 1;
}

int seenLimit() {
  int32_t v = RF_SEEN_DEFAULT;
  auto cfg = Supla::Storage::ConfigInstance();
  if (cfg) cfg->getInt32(kSeenKey, &v);
  return v >= RF_SEEN_MIN && v <= RF_SEEN_MAX ? v : RF_SEEN_DEFAULT;
}

int silentHours() {
  int32_t v = RF_SILENT_HOURS;
  auto cfg = Supla::Storage::ConfigInstance();
  if (cfg) cfg->getInt32(kSilentKey, &v);
  return v >= 1 && v <= 168 ? v : RF_SILENT_HOURS;
}

}  // namespace Gw
