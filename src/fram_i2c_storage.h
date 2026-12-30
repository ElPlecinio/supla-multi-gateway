// Pamięć stanu Supli w FRAM I2C (MB85RC256V, 32 KB).
// FRAM znosi praktycznie nieograniczoną liczbę zapisów, więc stan liczników
// można zapisywać często bez zużywania flasha ESP.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Adafruit_FRAM_I2C.h>
#include <Wire.h>
#include <supla/log_wrapper.h>
#include <supla/storage/storage.h>

namespace Gw {

class FramI2cStorage : public Supla::Storage {
 public:
  FramI2cStorage(uint8_t sda, uint8_t scl, uint8_t addr, unsigned int size)
      : Supla::Storage(0, size), sda(sda), scl(scl), addr(addr) {
    setStateSavePeriod(1000);
  }

  bool init() override {
    Wire.begin(sda, scl);
    found = fram.begin(addr);
    if (found) {
      SUPLA_LOG_INFO("FRAM I2C: found at 0x%02X", addr);
    } else {
      SUPLA_LOG_ERROR("FRAM I2C: not found at 0x%02X", addr);
    }
    return Supla::Storage::init();
  }

  void commit() override {}

  bool isPresent() const { return found; }

 protected:
  int readStorage(unsigned int offset, unsigned char *buf, unsigned int size,
                  bool) override {
    if (!found) {
      memset(buf, 0, size);
      return size;
    }
    // Adafruit_FRAM_I2C::read() dzieli odczyt na porcje mieszczące się w buforze Wire
    if (!fram.read(offset, buf, size)) {
      SUPLA_LOG_ERROR("FRAM I2C: read failed (offset %u)", offset);
    }
    return size;
  }

  int writeStorage(unsigned int offset, const unsigned char *buf,
                   unsigned int size) override {
    if (!found) {
      return size;
    }
    if (!fram.write(offset, const_cast<uint8_t *>(buf), size)) {
      SUPLA_LOG_ERROR("FRAM I2C: write failed (offset %u)", offset);
    }
    return size;
  }

 private:
  Adafruit_FRAM_I2C fram;
  uint8_t sda;
  uint8_t scl;
  uint8_t addr;
  bool found = false;
};

}  // namespace Gw
