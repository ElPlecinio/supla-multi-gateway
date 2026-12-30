// SPDX-License-Identifier: GPL-3.0-or-later
#include "cloud_sync.h"

#include <LittleFS.h>
#include <SuplaDevice.h>
#include <string.h>
#include <supla/device/channel_conflict_resolver.h>
#include <supla/device/register_device.h>
#include <supla/log_wrapper.h>

#include "event_log.h"
#include "list_io.h"

namespace Gw {
namespace {

constexpr const char *kPath = "/gw_sync.bin";
constexpr uint8_t kVersion = 1;

struct State {
  uint8_t version = kVersion;
  uint8_t tries = 0;
  ChanSet confirmed;
  ChanSet skip;
};

State state;
bool loaded = false;
bool conflict = false;  // przyszła odpowiedź serwera do rozpatrzenia
bool wrongType = false;
bool settled = false;   // lista tego startu jest już potwierdzona
ChanSet server;

void store() {
  writeListFile(kPath, reinterpret_cast<const uint8_t *>(&state),
                sizeof(state));
}

ChanSet currentChannels() {
  ChanSet s;
  for (int n = 0; n < kSyncChannels; n++) {
    if (!Supla::RegisterDevice::isChannelNumberFree(n)) s.set(n);
  }
  return s;
}

class Resolver : public Supla::Device::ChannelConflictResolver {
 public:
  // Tylko zapamiętuje; zmiany listy robi pętla bramki
  bool onChannelConflictReport(uint8_t *report, uint8_t size, bool badType,
                               bool, bool) override {
    server = ChanSet();
    for (int n = 0; n < size; n++) {
      if (report[n] & CHANNEL_REPORT_CHANNEL_REGISTERED) server.set(n);
    }
    wrongType = badType;
    conflict = true;
    return false;
  }
};

}  // namespace

void syncLoad() {
  if (loaded) return;
  loaded = true;
  // Ustawienia Supli nie są jeszcze wczytane, dlatego własny plik
  LittleFS.begin(false);
  State s;
  if (readListFile(kPath, reinterpret_cast<uint8_t *>(&s), sizeof(s)) ==
          sizeof(s) &&
      s.version == kVersion) {
    state = s;
  }
  if (!state.skip.empty()) {
    SUPLA_LOG_INFO("SYNC: some channels are left out until Supla accepts us");
  }
}

void syncBegin() {
  static Resolver resolver;
  SuplaDevice.addChannelConflictResolver(&resolver);
  SuplaDevice.addFlags(SUPLA_DEVICE_FLAG_BLOCK_ADDING_CHANNELS_AFTER_DELETION);
}

bool syncSkipped(int channel) { return state.skip.has(channel); }

void syncForget(int channel) {
  if (channel < 0) {
    state.confirmed = ChanSet();
  } else {
    state.confirmed.clear(channel);
  }
  store();
}

bool syncTick(ChanSet *deleted) {
  *deleted = ChanSet();
  if (conflict) {
    conflict = false;
    if (!state.skip.empty()) {
      // Lista bez nowych kanałów też nie pasuje: wróć do pełnej
      state.skip = ChanSet();
      store();
      return true;
    }
    SyncPlan p = planSync(currentChannels(), state.confirmed, server,
                          wrongType, state.tries);
    if (!p.any()) {
      SUPLA_LOG_WARNING("SYNC: channel conflict left as it is");
      return false;
    }
    *deleted = p.deleted;
    for (int n = 0; n < kSyncChannels; n++) {
      if (p.deleted.has(n)) state.confirmed.clear(n);
    }
    state.skip = p.skip;
    if (!p.skip.empty()) state.tries++;
    store();
    return true;
  }
  if (settled ||
      SuplaDevice.getCurrentStatus() != STATUS_REGISTERED_AND_READY) {
    return false;
  }
  settled = true;
  ChanSet now = currentChannels();
  bool again = !state.skip.empty();
  if (again || state.tries || !(now == state.confirmed)) {
    state.confirmed = now;
    state.skip = ChanSet();
    if (!again) state.tries = 0;
    store();
  }
  if (again) {
    logEvent(LogLevel::Normal, "Supla przyjęła listę, wracają pozostałe kanały");
  }
  return again;
}

}  // namespace Gw
