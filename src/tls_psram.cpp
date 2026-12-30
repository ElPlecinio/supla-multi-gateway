// Szyfrowanie połączenia z Suplą w PSRAM (ok. 33 KB), żeby nie zabierało
// pamięci w układzie. Wołać na początku setup(), przed pierwszym użyciem.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <esp_heap_caps.h>
#include <mbedtls/platform.h>

static void *psCalloc(size_t n, size_t size) {
  void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : heap_caps_calloc(n, size, MALLOC_CAP_8BIT);
}
static void psFree(void *p) { heap_caps_free(p); }

void tlsUsePsram() { mbedtls_platform_set_calloc_free(psCalloc, psFree); }
