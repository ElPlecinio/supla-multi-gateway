// SPDX-License-Identifier: GPL-3.0-or-later
#include "seen_list.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <string.h>
#include <supla/log_wrapper.h>
#include <time.h>

#include "list_io.h"
#include "list_store.h"

namespace Gw {

SeenList seenList;

namespace {
constexpr const char *kFile = "/rf_seen.bin";
constexpr size_t kImageMax = sizeof(ListHeader) + RF_SEEN_MAX * sizeof(SeenRec);

uint8_t *image() {
  return static_cast<uint8_t *>(
      heap_caps_calloc(1, kImageMax, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}
}  // namespace

uint32_t seenClock() {
  time_t t = time(nullptr);
  return t > 1700000000 ? static_cast<uint32_t>(t) : 0;
}

void SeenList::load() {
  if (!list) {
    list = static_cast<SeenRec *>(heap_caps_calloc(
        RF_SEEN_MAX, sizeof(SeenRec), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  uint8_t *img = list ? image() : nullptr;
  if (!img) return;
  size_t len = readListFile(kFile, img, kImageMax);
  if (listComplete(img, len, sizeof(SeenRec), RF_SEEN_MAX)) {
    count = listRecords(img, len, sizeof(SeenRec), RF_SEEN_MAX);
    memcpy(list, img + sizeof(ListHeader), count * sizeof(SeenRec));
    for (int i = 0; i < count; i++) {
      list[i].key[sizeof(list[i].key) - 1] = '\0';
      list[i].label[sizeof(list[i].label) - 1] = '\0';
      list[i].summary[sizeof(list[i].summary) - 1] = '\0';
    }
  }
  heap_caps_free(img);
}

void SeenList::save() {
  added = dates = false;
  savedOnce = true;
  savedMs = millis();
  uint8_t *img = image();
  if (!img) return;
  ListHeader h = {kListMagic, sizeof(SeenRec), static_cast<uint8_t>(count), 0};
  memcpy(img, &h, sizeof(h));
  memcpy(img + sizeof(h), list, count * sizeof(SeenRec));
  writeListFile(kFile, img, sizeof(h) + count * sizeof(SeenRec));
  heap_caps_free(img);
}

void SeenList::note(const SeenRec &r, uint32_t frames, int limit) {
  if (!list) return;
  int i = find(r.key);
  if (i < 0) {
    i = seenSlot(list, &count, limit, r.last);
    if (i < 0) return;
    list[i] = r;
    list[i].frames = frames;
    added = true;
    return;
  }
  if (!frames) return;
  uint32_t first = list[i].first;
  uint32_t total = list[i].frames + frames;
  list[i] = r;
  list[i].first = first;
  list[i].frames = total;
  dates = true;
}

void SeenList::remove(const char *key) {
  int i = list ? find(key) : -1;
  if (i < 0) return;
  for (; i < count - 1; i++) list[i] = list[i + 1];
  count--;
  added = true;
}

void SeenList::trim(int limit) {
  while (list && count > limit) remove(list[seenOldest(list, count)].key);
}

void SeenList::tick(uint32_t now) {
  // Pierwszy zapis po starcie też czeka, liczony od uruchomienia
  if (seenSaveDue(added, dates, savedOnce ? now - savedMs : now)) save();
}

void SeenList::flush() {
  if (list && (added || dates)) save();
}

}  // namespace Gw
