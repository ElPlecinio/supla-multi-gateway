// Czarna lista: urządzenia, których bramka nie pokazuje i nie dodaje sama.
// Działania na tablicy bez sprzętu; zapis jest w block_list.cpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

#include "config.h"

namespace Gw {

// Rekord zapisany w pliku - nie zmieniać rozmiaru
struct BlockRec {
  char key[RF_KEY_MAX + 1] = {};
  char name[RF_NAME_MAX + 1] = {};
};

constexpr bool sameText(const char *a, const char *b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

constexpr void copyText(char *to, const char *from, int size) {
  int i = 0;
  for (; from[i] && i < size - 1; i++) to[i] = from[i];
  for (; i < size; i++) to[i] = '\0';
}

constexpr int blockFind(const BlockRec *list, int count, const char *key) {
  for (int i = 0; i < count; i++) {
    if (sameText(list[i].key, key)) return i;
  }
  return -1;
}

constexpr int blockRemove(BlockRec *list, int count, int index) {
  if (index < 0 || index >= count) return count;
  for (int i = index; i < count - 1; i++) list[i] = list[i + 1];
  return count - 1;
}

// Zwraca nową liczbę wpisów. Pełna lista gubi najstarszy wpis.
constexpr int blockAdd(BlockRec *list, int count, int max, const char *key,
                       const char *name) {
  if (!key[0]) return count;
  int i = blockFind(list, count, key);
  if (i < 0) {
    if (count >= max) count = blockRemove(list, count, 0);
    i = count++;
    copyText(list[i].key, key, sizeof(list[i].key));
  }
  copyText(list[i].name, name, sizeof(list[i].name));
  return count;
}

class BlockList {
 public:
  void load();
  bool contains(const char *key) const {
    return blockFind(list, count, key) >= 0;
  }
  bool add(const char *key, const char *name);
  bool remove(const char *key);
  int size() const { return count; }
  const BlockRec &at(int i) const { return list[i]; }

 private:
  bool save();
  BlockRec *list = nullptr;  // w PSRAM
  int count = 0;
};

constexpr const char *kBlockFile = "/rf_blocked.bin";
constexpr const char *kBlockBackup = "blocked";

extern BlockList blockList;

}  // namespace Gw
