// Liczniki wirtualne: stan w pliku i podział odczytów między nie.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "config.h"
#include "virtual_calc.h"

namespace Gw {

class VirtualMeters {
 public:
  // Miejsce o numerze = kolejność w tablicy; -1 = nie ma
  int find(const char *key) const;
  bool create(const char *key, int64_t startLitres);
  // Po starcie: bez zapisanego stanu liczy dalej od fallback
  int attach(const char *key, int64_t fallback);
  void remove(const char *key);
  // Licznik na tym kanale wymieniono, następny odczyt to nowy początek
  void markSwapped(int ch);
  void load();
  void tick(uint32_t now);
  void flush();
  bool used(int i) const { return m[i].s.ch[0] >= 0; }
  VirtMeter &at(int i) { return m[i]; }
  const VirtMeter &at(int i) const { return m[i]; }
  void touched() { dirty = true; }

 private:
  void save();
  VirtMeter m[RF_VIRT_MAX];
  bool loaded = false;
  bool dirty = false;
  uint32_t savedMs = 0;
};

extern VirtualMeters virtualMeters;

}  // namespace Gw
