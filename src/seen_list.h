// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "seen_rules.h"

namespace Gw {

// Aktualny czas, 0 = zegar nie jest jeszcze ustawiony
uint32_t seenClock();

class SeenList {
 public:
  void load();
  // frames = ile odbiorów przybyło od poprzedniego wywołania
  void note(const SeenRec &r, uint32_t frames, int limit);
  void remove(const char *key);
  void trim(int limit);  // po zmniejszeniu limitu usuwa najstarsze
  void tick(uint32_t now);
  void flush();  // przed planowym restartem
  int size() const { return count; }
  const SeenRec &at(int i) const { return list[i]; }
  int next(int prev) const { return seenNext(list, count, prev); }
  int find(const char *key) const { return seenFind(list, count, key); }

 private:
  void save();
  SeenRec *list = nullptr;  // w PSRAM
  int count = 0;
  bool added = false;
  bool dates = false;
  bool savedOnce = false;
  uint32_t savedMs = 0;
};

extern SeenList seenList;

}  // namespace Gw
