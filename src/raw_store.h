// Surowe dane nierozpoznanych urządzeń: grupy po urządzeniu, w każdej kilka
// ostatnich różnych odbiorów do porównania. Całe miejsce jest przydzielane raz,
// więc zajętość pamięci nigdy nie rośnie. Bez sprzętu; obsługa w raw_log.cpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <algorithm>

#include "block_list.h"

namespace Gw {

constexpr int kRawKeep = 10;      // odbiorów na urządzenie
constexpr int kRawPulses = 800;   // tyle impulsów nagrywa odbiornik 433
constexpr int kRawMinPulses = 16;

// Układ impulsów: po nim poznajemy, że sygnały 433 są z takiego samego nadajnika
struct PulseShape {
  uint8_t np = 0;          // ile typowych długości impulsu
  uint8_t ng = 0;          // ile typowych długości przerwy
  uint16_t p[3] = {};      // µs, rosnąco
  uint16_t g[3] = {};
  uint16_t row = 0;        // impulsów w jednym powtórzeniu
};

struct RawEntry {
  uint32_t first = 0;    // sekundy od startu
  uint32_t last = 0;
  uint32_t repeats = 0;  // ile razy te same dane
  uint32_t durMs = 0;
  int16_t rssi = 0;
  uint16_t len = 0;      // bajtów
};

struct RawGroup {
  uint32_t uid = 0;      // 0 = wolne miejsce
  uint32_t first = 0;
  uint32_t last = 0;
  uint32_t newest = 0;   // kiedy przybył ostatni nowy wpis
  uint32_t hits = 0;
  char key[24] = {};
  char note[72] = {};
  PulseShape shape;
  RawEntry e[kRawKeep];
};

constexpr uint16_t rawClip(int v) {
  return v < 0 ? 0 : v > 65535 ? 65535 : static_cast<uint16_t>(v);
}

// Do trzech najczęstszych długości; zwraca, ile wartości się w nich mieści
constexpr int rawClusters(uint16_t *v, int n, uint8_t *count, uint16_t *out) {
  std::sort(v, v + n);
  int left = n, covered = 0;
  *count = 0;
  while (*count < 3 && left > 0) {
    int from = 0, to = 0;
    for (int i = 0, j = 0; i < left; i++) {
      if (j < i) j = i;
      while (j < left && v[j] <= v[i] * 29 / 20 + 20) j++;
      if (j - i > to - from) {
        from = i;
        to = j;
      }
    }
    int size = to - from;
    if (size < 2 || size * 100 < n * 8) break;
    uint32_t sum = 0;
    for (int i = from; i < to; i++) sum += v[i];
    out[(*count)++] = sum / size;
    covered += size;
    std::copy(v + to, v + left, v + from);
    left -= size;
  }
  std::sort(out, out + *count);
  return covered;
}

// data: na przemian impuls i przerwa. scratch: miejsce na n liczb.
// false = zakłócenie, czyli długości bez żadnego porządku.
constexpr bool rawShape(const uint16_t *data, int n, uint16_t *scratch,
                     PulseShape *s) {
  *s = PulseShape();
  if (n < kRawMinPulses) return false;
  for (int i = 0; i < n; i++) scratch[i] = data[2 * i];
  if (rawClusters(scratch, n, &s->np, s->p) * 100 < n * 80) return false;
  for (int i = 0; i < n; i++) scratch[i] = data[2 * i + 1];
  if (rawClusters(scratch, n, &s->ng, s->g) * 100 < n * 75) return false;
  // Szum układa się w długości idące jedna za drugą, bez odstępu
  if (s->np == 3 && s->p[1] < s->p[0] * 17 / 10 && s->p[2] < s->p[1] * 17 / 10) {
    return false;
  }
  // Powtórzenia rozdziela wyraźnie dłuższa przerwa; liczy się najczęstsza długość
  const uint32_t pause = s->g[s->ng - 1] * 3 / 2;
  std::fill(scratch, scratch + n, 0);
  int start = 0, best = 0;
  for (int i = 0; i < n; i++) {
    if (i < n - 1 && data[2 * i + 1] <= pause) continue;
    int len = i - start + 1;
    start = i + 1;
    if (len < 8) continue;
    int c = ++scratch[len - 1];
    if (c > best || (c == best && len > s->row)) {
      best = c;
      s->row = len;
    }
  }
  return s->row > 0;
}

constexpr bool rawNear(int a, int b, int percent, int least) {
  int d = a > b ? a - b : b - a;
  return d <= least || d * 100 <= std::max(a, b) * percent;
}

// Długości krótszej listy muszą być także na dłuższej: nadanie z samych zer
// nie ma długich impulsów, a pochodzi z tego samego pilota
constexpr bool rawSubset(const uint16_t *a, int na, const uint16_t *b, int nb) {
  if (na > nb) {
    std::swap(a, b);
    std::swap(na, nb);
  }
  for (int i = 0; i < na; i++) {
    bool ok = false;
    for (int j = 0; j < nb; j++) ok |= rawNear(a[i], b[j], 20, 60);
    if (!ok) return false;
  }
  return na > 0;
}

constexpr bool rawSameShape(const PulseShape &a, const PulseShape &b) {
  return rawNear(a.row, b.row, 15, 2) && rawSubset(a.p, a.np, b.p, b.np) &&
         rawSubset(a.g, a.ng, b.g, b.ng);
}

// Te same dane: bajty równe, a impulsy z tolerancją pomiaru
constexpr bool rawSameBytes(const uint8_t *a, const uint8_t *b, int len) {
  return std::equal(a, a + len, b);
}
constexpr bool rawSamePulses(const uint8_t *a, const uint8_t *b, int len) {
  // ostatnia przerwa to koniec nagrania, a nie dane
  for (int i = 0; i < len - 2; i += 2) {
    if (!rawNear(a[i] | a[i + 1] << 8, b[i] | b[i + 1] << 8, 25, 120)) {
      return false;
    }
  }
  return true;
}

// Lokalizator Google (sieć Find Hub): dane usługi FEAA z ramką 40 albo 41
constexpr bool rawIsFindHub(const uint8_t *ad, int len) {
  for (int i = 0; i + 1 < len && ad[i]; i += ad[i] + 1) {
    if (ad[i] < 4 || i + ad[i] >= len) continue;
    if (ad[i + 1] == 0x16 && ad[i + 2] == 0xAA && ad[i + 3] == 0xFE &&
        (ad[i + 4] & 0xFE) == 0x40) {
      return true;
    }
  }
  return false;
}

struct RawStore {
  RawGroup *groups = nullptr;
  uint8_t *data = nullptr;
  int max = 0;         // urządzeń
  int entryBytes = 0;  // miejsce na jeden odbiór
  uint32_t nextUid = 1;
  uint32_t uidStep = 1;

  static constexpr size_t bytes(int groups, int perEntry) {
    return static_cast<size_t>(groups) *
           (sizeof(RawGroup) + static_cast<size_t>(kRawKeep) * perEntry);
  }
  // mem: wyzerowane bytes(max, entryBytes)
  void attach(void *mem, int maxGroups, int perEntry) {
    groups = static_cast<RawGroup *>(mem);
    max = maxGroups;
    entryBytes = perEntry;
    data = reinterpret_cast<uint8_t *>(groups + max);
    clear();
  }
  constexpr void clear() {
    for (int i = 0; i < max; i++) groups[i] = RawGroup();
  }
  constexpr uint8_t *at(int g, int e) const {
    return data + (static_cast<size_t>(g) * kRawKeep + e) * entryBytes;
  }
  constexpr int find(const char *key) const {
    for (int i = 0; i < max; i++) {
      if (groups[i].uid && sameText(groups[i].key, key)) return i;
    }
    return -1;
  }
  constexpr int findShape(const PulseShape &s) const {
    for (int i = 0; i < max; i++) {
      if (groups[i].uid && rawSameShape(groups[i].shape, s)) return i;
    }
    return -1;
  }
  constexpr int findUid(uint32_t uid) const {
    for (int i = 0; uid && i < max; i++) {
      if (groups[i].uid == uid) return i;
    }
    return -1;
  }
  constexpr int used() const {
    int n = 0;
    for (int i = 0; i < max; i++) n += groups[i].uid != 0;
    return n;
  }
  // Nowa grupa. Gdy brak miejsca, znika najdawniej słyszana, a najpierw takie,
  // które odezwały się najwyżej dwa razy (przypadkowe).
  constexpr int create(const char *key, uint32_t now) {
    int slot = -1;
    for (int i = 0; i < max; i++) {
      const RawGroup &g = groups[i];
      if (!g.uid) {
        slot = i;
        break;
      }
      if (slot < 0) {
        slot = i;
        continue;
      }
      const RawGroup &s = groups[slot];
      bool rare = g.hits < 3, slotRare = s.hits < 3;
      if (rare != slotRare ? rare : g.last < s.last) slot = i;
    }
    if (slot < 0) return -1;
    RawGroup &g = groups[slot];
    g = RawGroup();
    g.uid = nextUid;
    nextUid += uidStep;
    g.first = now;
    for (size_t i = 0; key[i] && i < sizeof(g.key) - 1; i++) g.key[i] = key[i];
    return slot;
  }
  constexpr void remove(int i) {
    if (i >= 0) groups[i] = RawGroup();
  }
  // Te same dane tylko zwiększają licznik, inne zajmują miejsce najstarszych.
  // Nowe dane częściej niż co minGap sekund są liczone, ale nie zapisywane,
  // żeby szybko nadające urządzenie nie skróciło historii do kilku sekund.
  constexpr void add(int i, const uint8_t *in, int len, uint32_t now, int rssi,
           uint32_t durMs, uint32_t minGap,
           bool (*same)(const uint8_t *, const uint8_t *, int)) {
    RawGroup &g = groups[i];
    len = std::min(len, entryBytes);
    g.hits++;
    g.last = now;
    int slot = 0;
    for (int k = 0; k < kRawKeep; k++) {
      RawEntry &e = g.e[k];
      if (e.repeats && e.len == len && same(at(i, k), in, len)) {
        e.repeats++;
        e.last = now;
        e.rssi = rssi;
        return;
      }
      if (e.repeats ? g.e[slot].repeats && e.last < g.e[slot].last
                    : g.e[slot].repeats != 0) {
        slot = k;
      }
    }
    if (g.hits > 1 && now - g.newest < minGap) return;
    g.newest = now;
    RawEntry &e = g.e[slot];
    e = RawEntry();
    e.first = e.last = now;
    e.repeats = 1;
    e.durMs = durMs;
    e.rssi = rssi;
    e.len = len;
    std::copy(in, in + len, at(i, slot));
  }
};

}  // namespace Gw
