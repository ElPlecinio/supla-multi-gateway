// Ogranicza bufory WiFi. Arduino pozwala na 32 nadawcze i 32 odbiorcze po
// ok. 1,6 KB, więc samo wysyłanie strony WWW potrafiło zająć prawie całą
// wolną pamięć (Supla po TLS zostawia ok. 40 KB). Podmianę wywołania włącza
// -Wl,--wrap=esp_wifi_init w scripts/patch_rtl433.py.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <esp_wifi.h>

extern "C" esp_err_t __real_esp_wifi_init(const wifi_init_config_t *config);

extern "C" esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t *config) {
  wifi_init_config_t cfg = *config;
  if (cfg.dynamic_tx_buf_num > 8) cfg.dynamic_tx_buf_num = 8;
  if (cfg.dynamic_rx_buf_num == 0 || cfg.dynamic_rx_buf_num > 12) {
    cfg.dynamic_rx_buf_num = 12;
  }
  return __real_esp_wifi_init(&cfg);
}
