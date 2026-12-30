// SPDX-License-Identifier: GPL-3.0-or-later
#include "block_list.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <string.h>
#include <supla/log_wrapper.h>

#include <memory>

#include "list_io.h"
#include "list_store.h"

namespace Gw {

BlockList blockList;

namespace {
constexpr size_t kImageMax =
    sizeof(ListHeader) + RF_BLOCK_MAX * sizeof(BlockRec);
}  // namespace

void BlockList::load() {
  if (!list) {
    list = static_cast<BlockRec *>(heap_caps_calloc(
        RF_BLOCK_MAX, sizeof(BlockRec), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  if (!list) {
    SUPLA_LOG_ERROR("RF: no memory for block list");
    return;
  }
  std::unique_ptr<uint8_t[]> img(new uint8_t[kImageMax]);
  const uint16_t rs = sizeof(BlockRec);
  size_t len = readListFile(kBlockFile, img.get(), kImageMax);
  if (!listComplete(img.get(), len, rs, RF_BLOCK_MAX)) {
    len = readListBackup(kBlockBackup, img.get(), kImageMax);
    if (!listComplete(img.get(), len, rs, RF_BLOCK_MAX)) return;
    SUPLA_LOG_WARNING("RF: block list restored from backup");
    writeListFile(kBlockFile, img.get(), len);
  }
  count = listRecords(img.get(), len, rs, RF_BLOCK_MAX);
  memcpy(list, img.get() + sizeof(ListHeader), count * rs);
  for (int i = 0; i < count; i++) {
    list[i].key[RF_KEY_MAX] = '\0';
    list[i].name[RF_NAME_MAX] = '\0';
  }
  SUPLA_LOG_INFO("RF: %d devices blocked", count);
}

bool BlockList::save() {
  size_t len = sizeof(ListHeader) + count * sizeof(BlockRec);
  std::unique_ptr<uint8_t[]> img(new uint8_t[len]);
  ListHeader h = {kListMagic, sizeof(BlockRec), static_cast<uint8_t>(count),
                  0};
  memcpy(img.get(), &h, sizeof(h));
  memcpy(img.get() + sizeof(h), list, count * sizeof(BlockRec));
  bool ok = writeListFile(kBlockFile, img.get(), len);
  writeListBackup(kBlockBackup, img.get(), len);
  return ok;
}

bool BlockList::add(const char *key, const char *name) {
  if (!list) return false;
  count = blockAdd(list, count, RF_BLOCK_MAX, key, name);
  SUPLA_LOG_INFO("RF: '%s' blocked", key);
  return save();
}

bool BlockList::remove(const char *key) {
  int i = blockFind(list, count, key);
  if (i < 0) return false;
  count = blockRemove(list, count, i);
  SUPLA_LOG_INFO("RF: '%s' unblocked", key);
  return save();
}

}  // namespace Gw
