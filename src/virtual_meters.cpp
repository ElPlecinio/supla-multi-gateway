// SPDX-License-Identifier: GPL-3.0-or-later
#include "virtual_meters.h"

#include <Arduino.h>
#include <string.h>

#include "list_io.h"

namespace Gw {

VirtualMeters virtualMeters;

namespace {
constexpr const char *kFile = "/rf_virt.bin";
constexpr uint32_t kMagic = 0x31545256;  // "VRT1"
constexpr uint32_t kSaveMs = 30 * 60000UL;

struct Image {
  uint32_t magic;
  uint32_t recSize;
  VirtState s[RF_VIRT_MAX];
};

bool sameKey(const VirtState &s, const VirtKey &k) {
  for (int i = 0; i < kVirtSources; i++) {
    if (s.ch[i] != k.ch[i]) return false;
  }
  return true;
}
}  // namespace

void VirtualMeters::load() {
  if (loaded) return;
  loaded = true;
  Image img;
  if (readListFile(kFile, reinterpret_cast<uint8_t *>(&img), sizeof(img)) !=
          sizeof(img) ||
      img.magic != kMagic || img.recSize != sizeof(VirtState)) {
    return;
  }
  for (int i = 0; i < RF_VIRT_MAX; i++) m[i].s = img.s[i];
}

void VirtualMeters::save() {
  Image img;
  memset(&img, 0, sizeof(img));
  img.magic = kMagic;
  img.recSize = sizeof(VirtState);
  for (int i = 0; i < RF_VIRT_MAX; i++) {
    img.s[i] = m[i].s;
    m[i].urgent = false;
  }
  writeListFile(kFile, reinterpret_cast<const uint8_t *>(&img), sizeof(img));
  dirty = false;
  savedMs = millis();
}

int VirtualMeters::find(const char *key) const {
  VirtKey k = parseVirtKey(key);
  if (!k.n) return -1;
  for (int i = 0; i < RF_VIRT_MAX; i++) {
    if (sameKey(m[i].s, k)) return i;
  }
  return -1;
}

bool VirtualMeters::create(const char *key, int64_t startLitres) {
  VirtKey k = parseVirtKey(key);
  if (!k.n) return false;
  int at = find(key);  // stan po kiedyś usuniętym
  for (int i = 0; at < 0 && i < RF_VIRT_MAX; i++) {
    if (!used(i)) at = i;
  }
  if (at < 0) return false;
  m[at] = VirtMeter();
  for (int i = 0; i < kVirtSources; i++) m[at].s.ch[i] = k.ch[i];
  m[at].s.result = startLitres;
  save();
  return true;
}

int VirtualMeters::attach(const char *key, int64_t fallback) {
  int i = find(key);
  if (i < 0 && create(key, fallback)) i = find(key);
  return i;
}

void VirtualMeters::remove(const char *key) {
  int i = find(key);
  if (i < 0) return;
  m[i] = VirtMeter();
  save();
}

void VirtualMeters::markSwapped(int ch) {
  bool any = false;
  for (auto &v : m) {
    int i = v.find(ch);
    if (i < 0) continue;
    v.s.swapped |= 1 << i;
    any = true;
  }
  if (any) save();
}

void VirtualMeters::tick(uint32_t now) {
  bool urgent = false;
  for (const auto &v : m) urgent = urgent || v.urgent;
  if (urgent || (dirty && now - savedMs >= kSaveMs)) save();
}

void VirtualMeters::flush() {
  if (dirty) save();
}

}  // namespace Gw
