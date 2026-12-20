// ble_presence.h - who is in the car, from BLE advertisements. Arduino-free (runs on the PC too).
//
// Each registered person = one phone, known by its IRK (Identity Resolving Key, captured once
// when the phone bonds with the ESP32). Phones advertise with Resolvable Private Addresses
// (RPA) that rotate every ~15 min; an RPA belongs to a person iff ah(IRK, prand) == hash
// (Bluetooth Core Spec Vol 3 Part H 2.2.2 / 1.3.2.3).
//
// PresenceTracker turns sightings into a presence bitmask with hysteresis:
//   arrive = `sightingsToArrive` sightings within `arriveWindowS` (effective: first sighting)
//   leave  = not seen for `absentAfterS`                         (effective: last sighting)
// Changes are reported with their effective (past) time; TripTracker back-dates the split.
//
// Addresses here are MSB-first, as printed: "4F:12:..." -> a[0] = 0x4F.
// IRKs are MSB-first as in the spec's sample data (Bluedroid stores them LSB-first: reverse).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "trips.h"   // kMaxPeople, crc32, LogFn

// ---------------- AES-128 (encrypt only, FIPS-197) ----------------
namespace aes_detail {
static const uint8_t kSbox[256] = {
  0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
  0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
  0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
  0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
  0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
  0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
  0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
  0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
  0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
  0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
  0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
  0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
  0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
  0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
  0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
  0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};
inline uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
}  // namespace aes_detail

inline void aes128Encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
  using namespace aes_detail;
  uint8_t rk[176];
  memcpy(rk, key, 16);
  uint8_t rcon = 1;
  for (int i = 16; i < 176; i += 4) {
    uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
    if (i % 16 == 0) {
      uint8_t u = t[0];
      t[0] = kSbox[t[1]] ^ rcon; t[1] = kSbox[t[2]]; t[2] = kSbox[t[3]]; t[3] = kSbox[u];
      rcon = xtime(rcon);
    }
    for (int k = 0; k < 4; k++) rk[i + k] = rk[i - 16 + k] ^ t[k];
  }
  uint8_t s[16];
  for (int i = 0; i < 16; i++) s[i] = in[i] ^ rk[i];
  for (int round = 1; round <= 10; round++) {
    uint8_t t[16];
    for (int i = 0; i < 16; i++) t[i] = kSbox[s[(i + 4 * (i % 4)) % 16]];   // SubBytes + ShiftRows
    if (round < 10) {
      for (int c = 0; c < 4; c++) {                                          // MixColumns
        uint8_t* a = t + 4 * c;
        uint8_t all = a[0] ^ a[1] ^ a[2] ^ a[3], a0 = a[0];
        a[0] ^= all ^ xtime(a[0] ^ a[1]);
        a[1] ^= all ^ xtime(a[1] ^ a[2]);
        a[2] ^= all ^ xtime(a[2] ^ a[3]);
        a[3] ^= all ^ xtime(a[3] ^ a0);
      }
    }
    for (int i = 0; i < 16; i++) s[i] = t[i] ^ rk[16 * round + i];
  }
  memcpy(out, s, 16);
}

// ah(k, r) = e(k, r') mod 2^24, r' = 104 zero bits || r (24 bits)
inline uint32_t bleAh(const uint8_t irk[16], uint32_t prand) {
  uint8_t r[16] = {0}, e[16];
  r[13] = prand >> 16; r[14] = prand >> 8; r[15] = prand;
  aes128Encrypt(irk, r, e);
  return ((uint32_t)e[13] << 16) | ((uint32_t)e[14] << 8) | e[15];
}

inline bool isRpa(const uint8_t a[6]) { return (a[0] & 0xC0) == 0x40; }

inline bool rpaMatches(const uint8_t irk[16], const uint8_t a[6]) {
  if (!isRpa(a)) return false;
  uint32_t prand = ((uint32_t)a[0] << 16) | ((uint32_t)a[1] << 8) | a[2];
  uint32_t hash = ((uint32_t)a[3] << 16) | ((uint32_t)a[4] << 8) | a[5];
  return bleAh(irk, prand) == hash;
}

inline int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// n bytes of hex, MSB first: "a1b2..." or "a1:b2:..." (':' / '-' between bytes only).
inline bool parseHex(const char* s, uint8_t* out, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (i && (*s == ':' || *s == '-')) s++;
    int hi = hexNibble(s[0]), lo = hi < 0 ? -1 : hexNibble(s[1]);
    if (lo < 0) return false;
    out[i] = (uint8_t)(hi << 4 | lo);
    s += 2;
  }
  return true;
}

// ---------------- registry ----------------
struct Person {                 // 64 bytes, stored in flash
  uint32_t magic;               // kPersonMagic when the slot is used
  uint8_t  id;                  // bit number in the presence mask
  uint8_t  idAddrType;          // bit 0: identity address type (0 public, 1 random static);
                                // bit 7: retired (removed on the web page - the id is never
                                // reused, old segments keep pointing at this person)
  uint8_t  idAddr[6];           // identity address, MSB-first (all 0 = unknown)
  uint8_t  irk[16];             // MSB-first
  char     name[32];
  uint32_t crc;
};
static_assert(sizeof(Person) == 64, "stored in flash");
constexpr uint32_t kPersonMagic = 0x31525850;  // "PXR1"

inline void sealPerson(Person& p) { p.magic = kPersonMagic; p.crc = crc32(&p, offsetof(Person, crc)); }
inline bool personValid(const Person& p) {
  return p.magic == kPersonMagic && p.id < kMaxPeople && p.crc == crc32(&p, offsetof(Person, crc));
}

class PeopleRegistry {
 public:
  Person slot[kMaxPeople];
  PeopleRegistry() { clear(); }
  void clear() { memset(slot, 0, sizeof slot); cacheClear(); }
  bool used(int id) const { return id >= 0 && id < kMaxPeople && slot[id].magic == kPersonMagic; }
  int  count() const { int n = 0; for (int i = 0; i < kMaxPeople; i++) n += used(i); return n; }
  int  firstFree() const { for (int i = 0; i < kMaxPeople; i++) if (!used(i)) return i; return -1; }
  bool retired(int id) const { return used(id) && (slot[id].idAddrType & kRetired); }
  bool active(int id) const { return used(id) && !(slot[id].idAddrType & kRetired); }
  void retire(int id) {
    if (!active(id)) return;
    slot[id].idAddrType |= kRetired;
    memset(slot[id].irk, 0, 16);
    memset(slot[id].idAddr, 0, 6);
    sealPerson(slot[id]);
    cacheClear();
  }
  static constexpr uint8_t kRetired = 0x80;

  bool add(int id, const uint8_t irk[16], const char* name, const uint8_t* idAddr = nullptr, uint8_t idType = 0) {
    if (id < 0 || id >= kMaxPeople) return false;
    Person& p = slot[id];
    memset(&p, 0, sizeof p);
    p.id = (uint8_t)id;
    memcpy(p.irk, irk, 16);
    if (idAddr) memcpy(p.idAddr, idAddr, 6);
    p.idAddrType = idType;
    snprintf(p.name, sizeof p.name, "%s", name ? name : "");
    sealPerson(p);
    cacheClear();
    return true;
  }
  void remove(int id) { if (used(id)) { memset(&slot[id], 0, sizeof(Person)); cacheClear(); } }

  // Person id for an advertising address, or -1. Results (also misses) are cached: phones
  // advertise many times per RPA and resolving costs one AES per registered person.
  int resolve(const uint8_t a[6]) {
    for (int i = 0; i < kCache; i++)
      if (cache_[i].valid && !memcmp(cache_[i].addr, a, 6)) return cache_[i].person;
    int found = -1;
    for (int i = 0; i < kMaxPeople && found < 0; i++) {
      if (!active(i)) continue;
      static const uint8_t zero[6] = {0};
      if (memcmp(slot[i].idAddr, zero, 6) && !memcmp(slot[i].idAddr, a, 6)) found = i;
      else if (rpaMatches(slot[i].irk, a)) found = i;
    }
    Entry& e = cache_[cacheNext_];
    cacheNext_ = (cacheNext_ + 1) % kCache;
    memcpy(e.addr, a, 6);
    e.person = (int8_t)found;
    e.valid = true;
    return found;
  }

 private:
  static constexpr int kCache = 64;
  struct Entry { uint8_t addr[6]; int8_t person; bool valid; };
  Entry cache_[kCache];
  int cacheNext_ = 0;
  void cacheClear() { memset(cache_, 0, sizeof cache_); cacheNext_ = 0; }
};

// People file: up to kMaxPeople Person records, rewritten (tmp + rename) on every change.
class PeopleFile {
 public:
  explicit PeopleFile(const char* dir) {
    ok_ = snprintf(path_, sizeof path_, "%s/people.bin", dir) < (int)sizeof path_ &&
          snprintf(tmp_, sizeof tmp_, "%s/people.tmp", dir) < (int)sizeof tmp_;
  }
  bool load(PeopleRegistry& reg) {
    reg.clear();
    FILE* f = ok_ ? fopen(path_, "rb") : nullptr;
    if (!f) return false;
    Person p;
    while (fread(&p, sizeof p, 1, f) == 1)
      if (personValid(p)) reg.slot[p.id] = p;
    fclose(f);
    return true;
  }
  bool save(const PeopleRegistry& reg) {
    FILE* f = ok_ ? fopen(tmp_, "wb") : nullptr;
    if (!f) return false;
    bool ok = true;
    for (int i = 0; i < kMaxPeople; i++)
      if (reg.used(i)) ok &= fwrite(&reg.slot[i], sizeof(Person), 1, f) == 1;
    ok = (fclose(f) == 0) && ok;
    if (!ok) return false;
    if (rename(tmp_, path_) == 0) return true;
    remove(path_);
    return rename(tmp_, path_) == 0;
  }
  void wipe() { if (ok_) { remove(path_); remove(tmp_); } }

 private:
  bool ok_ = false;
  char path_[192], tmp_[192];
};

// ---------------- presence ----------------
struct PresenceConfig {
  uint8_t  sightingsToArrive = 2;   // decision log: present after 2 sightings
  uint32_t arriveWindowS = 60;      // ... within this window
  uint32_t absentAfterS = 75;       // absent after this long unseen (decision log: 60-90 s)
  int8_t   minRssi = -110;          // weaker sightings are ignored. A locked Samsung A55 10 cm from
                                    // the ESP32 arrives at -90..-103 dBm (2026-12-20): keep it low
};

class PresenceTracker {
 public:
  typedef void (*ChangeFn)(uint32_t mask, uint64_t effectiveT_us, void* ctx);
  PresenceTracker(LogFn log, PresenceConfig cfg = PresenceConfig()) : log_(log), cfg_(cfg) {}
  void onChange(ChangeFn fn, void* ctx) { fn_ = fn; ctx_ = ctx; }

  void sighting(int person, uint64_t t, int8_t rssi) {
    if (person < 0 || person >= kMaxPeople || rssi < cfg_.minRssi) return;
    P& p = p_[person];
    if (!p.present) {
      if (p.count == 0 || t > p.firstT + cfg_.arriveWindowS * 1000000ULL) {
        p.firstT = t;
        p.count = 0;
      }
      if (++p.count >= cfg_.sightingsToArrive) {
        p.present = true;
        mask_ |= 1u << person;
        log_("[%7.1fs] BLE person %d present (rssi %d, first seen %.1fs)\n", t / 1e6, person, rssi,
             p.firstT / 1e6);
        if (fn_) fn_(mask_, p.firstT, ctx_);
      }
    }
    if (t > p.lastT) p.lastT = t;
  }

  // Call regularly (e.g. every frame) to time out people who are no longer seen.
  void update(uint64_t now) {
    for (int i = 0; i < kMaxPeople; i++) {
      P& p = p_[i];
      if (p.present && now > p.lastT + cfg_.absentAfterS * 1000000ULL) {
        p.present = false;
        p.count = 0;
        mask_ &= ~(1u << i);
        log_("[%7.1fs] BLE person %d absent (last seen %.1fs)\n", now / 1e6, i, p.lastT / 1e6);
        if (fn_) fn_(mask_, p.lastT, ctx_);
      }
    }
  }

  // Detection is impaired right now (the shared radio is busy with the web page, BLE scanning is
  // paused): treat present people as seen, so nobody goes absent just because we could not look.
  // Arrivals still need real sightings.
  void hold(uint64_t now) {
    for (int i = 0; i < kMaxPeople; i++)
      if (p_[i].present && now > p_[i].lastT) p_[i].lastT = now;
  }

  void reset() { memset(p_, 0, sizeof p_); mask_ = 0; }
  uint32_t mask() const { return mask_; }

 private:
  struct P { bool present; uint8_t count; uint64_t firstT, lastT; };
  LogFn log_;
  PresenceConfig cfg_;
  P p_[kMaxPeople] = {};
  uint32_t mask_ = 0;
  ChangeFn fn_ = nullptr;
  void* ctx_ = nullptr;
};

// ---------------- polling phones by address ----------------
// Android phones (Samsung A55, 2026-12-20) send IRK-resolvable adverts only in bursts; their steady
// beacons use non-resolvable addresses. So the ESP32 also asks each registered phone for its name
// over Classic BT (remote name request to its public identity address): a phone with Bluetooth on
// answers in < 1 s, without pairing or an app; an absent one times out after ~5 s. An answer
// counts as a sighting in PresenceTracker. One request at a time; PhonePoller says whom to ask.
struct PollConfig {
  uint32_t presentEveryS = 20;      // present phones: 3 misses in a row -> absent (absentAfterS 75)
  uint32_t confirmEveryS = 5;       // answered once, not yet present: confirm quickly
  uint32_t absentEveryS = 30;       // absent phones: a miss costs ~5 s of radio time
  // iPhones never answer name requests (2026-12-20): a phone that has not answered once in
  // `silentAfter` tries is asked only every silentEveryS (it is found by its adverts instead).
  uint32_t silentAfter = 3;
  uint32_t silentEveryS = 300;
};

class PhonePoller {
 public:
  explicit PhonePoller(PollConfig cfg = PollConfig()) : cfg_(cfg) {}

  static bool pollable(const PeopleRegistry& reg, int i) {
    if (!reg.active(i) || reg.slot[i].idAddrType != 0) return false;   // needs a public address
    for (int k = 0; k < 6; k++) if (reg.slot[i].idAddr[k]) return true;
    return false;
  }

  // Person to ask now (round robin among those due), or -1.
  int next(const PeopleRegistry& reg, uint64_t now) {
    for (int k = 0; k < kMaxPeople; k++) {
      int i = (rr_ + k) % kMaxPeople;
      if (pollable(reg, i) && now >= due_[i]) { rr_ = i + 1; return i; }
    }
    return -1;
  }

  // Result of asking person i at time t; present = person counts as present after it.
  void done(int i, bool answered, bool present, uint64_t t) {
    if (i < 0 || i >= kMaxPeople) return;
    if (answered) answeredEver_[i] = true;
    else if (misses_[i] < 255) misses_[i]++;
    uint32_t s = present ? cfg_.presentEveryS : answered ? cfg_.confirmEveryS : cfg_.absentEveryS;
    if (silent(i)) s = cfg_.silentEveryS;
    due_[i] = t + s * 1000000ULL;
  }
  bool silent(int i) const { return !answeredEver_[i] && misses_[i] >= cfg_.silentAfter; }

  void reset() {
    memset(due_, 0, sizeof due_);
    memset(misses_, 0, sizeof misses_);
    memset(answeredEver_, 0, sizeof answeredEver_);
    rr_ = 0;
  }

 private:
  PollConfig cfg_;
  uint64_t due_[kMaxPeople] = {};
  uint8_t misses_[kMaxPeople] = {};
  bool answeredEver_[kMaxPeople] = {};
  int rr_ = 0;
};

// "(12.345678) ble 4F12A9C3D2E1 -62" = advertisement from address (MSB-first hex) with RSSI.
inline bool parseBle(const char* s, uint64_t& t_us, uint8_t addr[6], int8_t& rssi) {
  const char* p = strchr(s, '(');
  if (!p) return false;
  char* e;
  unsigned long sec = strtoul(p + 1, &e, 10);
  if (*e != '.') return false;
  unsigned long us = strtoul(e + 1, &e, 10);
  if (*e != ')') return false;
  p = strstr(e, " ble ");
  if (!p || !parseHex(p + 5, addr, 6)) return false;
  const char* q = p + 5;
  while (*q && *q != ' ') q++;
  long r = strtol(q, &e, 10);
  if (e == q) return false;
  rssi = (int8_t)r;
  t_us = (uint64_t)sec * 1000000ULL + us;
  return true;
}
