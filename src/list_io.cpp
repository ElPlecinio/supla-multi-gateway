// SPDX-License-Identifier: GPL-3.0-or-later
#include "list_io.h"

#include <LittleFS.h>
#include <nvs.h>
#include <supla/log_wrapper.h>

#include <memory>
#include <new>

#include "list_pack.h"

namespace Gw {

static constexpr const char *kBackupSpace = "gw-list";  // NVS

size_t readListFile(const char *path, uint8_t *buf, size_t max) {
  File f = LittleFS.open(path, "r");
  if (!f) return 0;
  size_t n = f.read(buf, max);
  f.close();
  return n;
}

bool writeListFile(const char *path, const uint8_t *buf, size_t len) {
  File f = LittleFS.open(path, "w");
  if (!f) {
    SUPLA_LOG_ERROR("RF: cannot write %s", path);
    return false;
  }
  bool ok = f.write(buf, len) == len;
  f.close();
  return ok;
}

size_t readListBackup(const char *key, uint8_t *buf, size_t max) {
  nvs_handle_t h;
  if (nvs_open(kBackupSpace, NVS_READONLY, &h) != ESP_OK) return 0;
  size_t n = 0;
  size_t out = 0;
  if (nvs_get_blob(h, key, nullptr, &n) == ESP_OK && n > 0) {
    std::unique_ptr<uint8_t[]> packed(new (std::nothrow) uint8_t[n]);
    if (packed && nvs_get_blob(h, key, packed.get(), &n) == ESP_OK) {
      out = unpackList(packed.get(), n, buf, max);
    }
  }
  nvs_close(h);
  return out;
}

bool writeListBackup(const char *key, const uint8_t *buf, size_t len) {
  size_t max = packedMax(len);
  std::unique_ptr<uint8_t[]> packed(new (std::nothrow) uint8_t[max]);
  if (!packed) return false;
  size_t n = packList(buf, len, packed.get(), max);
  nvs_handle_t h;
  esp_err_t err = nvs_open(kBackupSpace, NVS_READWRITE, &h);
  if (err == ESP_OK) {
    err = nvs_set_blob(h, key, packed.get(), n);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
  }
  if (err != ESP_OK) SUPLA_LOG_ERROR("RF: list backup failed (%d)", err);
  return err == ESP_OK;
}

}  // namespace Gw
