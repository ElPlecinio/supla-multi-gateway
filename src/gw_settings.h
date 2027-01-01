// Ustawienia bramki w panelu: nazwa, hasło, aktualizacje.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace Gw {

void settingsCreateHtml();
// Ile urządzeń pamięta lista "Kiedyś widziane"
int seenLimit();
// Czy odczyty widać bez hasła
bool previewOpen();
// Czy nocne sprawdzenie ma od razu instalować nową wersję
bool autoUpdate();
// Czy strona aktualizacji pokazuje też wersje testowe (dev)
bool devVersions();
void setDevVersions(bool on);

// Biblioteka Supla przyjmuje w nazwie bramki tylko ASCII
constexpr bool isPlainName(const char *s) {
  if (!s[0]) return false;
  for (; *s; s++) {
    if (*s < ' ' || *s > '~') return false;
  }
  return true;
}
static_assert(isPlainName("Bramka 1") && !isPlainName("") &&
              !isPlainName("Łazienka"));

}  // namespace Gw
