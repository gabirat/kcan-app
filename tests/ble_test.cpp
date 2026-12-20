// Unit tests for ble_presence.h (vectors from FIPS-197 and the Bluetooth Core Spec).
//   g++ -std=c++17 -O2 -Iinclude tests/ble_test.cpp -o ble_test && ./ble_test
#include <cstdarg>
#include <cstdio>
#include <vector>
#include "ble_presence.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void quiet(const char*, ...) {}

struct Change { uint32_t mask; uint64_t t; };
static void collect(uint32_t mask, uint64_t t, void* ctx) {
  static_cast<std::vector<Change>*>(ctx)->push_back({mask, t});
}
static uint64_t S(double s) { return (uint64_t)(s * 1e6); }

int main() {
  // FIPS-197 Appendix C.1
  uint8_t key[16], pt[16], ct[16], exp[16];
  parseHex("000102030405060708090a0b0c0d0e0f", key, 16);
  parseHex("00112233445566778899aabbccddeeff", pt, 16);
  parseHex("69c4e0d86a7b0430d8cdb78070b4c55a", exp, 16);
  aes128Encrypt(key, pt, ct);
  CHECK(!memcmp(ct, exp, 16));

  // Core Spec Vol 3 Part H, Appendix D.7 (ah sample data)
  uint8_t irk[16];
  parseHex("ec0234a357c8ad05341010a60a397d9b", irk, 16);
  CHECK(bleAh(irk, 0x708194) == 0x0dfbaa);
  uint8_t rpa[6], other[6], staticAddr[6];
  parseHex("70:81:94:0d:fb:aa", rpa, 6);
  parseHex("70:81:94:0d:fb:ab", other, 6);
  parseHex("c0:11:22:33:44:55", staticAddr, 6);
  CHECK(isRpa(rpa) && rpaMatches(irk, rpa));
  CHECK(!rpaMatches(irk, other));
  CHECK(!isRpa(staticAddr) && !rpaMatches(irk, staticAddr));

  // Registry: resolve (twice -> cache), identity address, unknown
  PeopleRegistry reg;
  uint8_t irk2[16];
  parseHex("00112233445566778899aabbccddeeff", irk2, 16);
  reg.add(3, irk, "Gabriel");
  reg.add(5, irk2, "Ola", staticAddr, 1);
  CHECK(reg.count() == 2 && reg.firstFree() == 0);
  CHECK(reg.resolve(rpa) == 3 && reg.resolve(rpa) == 3);
  CHECK(reg.resolve(other) == -1 && reg.resolve(other) == -1);
  CHECK(reg.resolve(staticAddr) == 5);
  reg.remove(3);
  CHECK(reg.resolve(rpa) == -1);        // cache cleared on change

  // People file round trip
  {
    PeopleFile pf(".");
    reg.add(3, irk, "Gabriel");
    CHECK(pf.save(reg));
    PeopleRegistry r2;
    CHECK(pf.load(r2) && r2.count() == 2 && r2.resolve(rpa) == 3 && !strcmp(r2.slot[3].name, "Gabriel"));
    pf.wipe();
  }

  // parseBle
  uint64_t t; uint8_t a[6]; int8_t rssi;
  CHECK(parseBle("(12.345678) ble 708194 0dfbaa -62", t, a, rssi) == false);   // must be contiguous
  CHECK(parseBle("(12.345678) ble 7081940DFBAA -62", t, a, rssi) && t == 12345678 && !memcmp(a, rpa, 6) && rssi == -62);
  CHECK(!parseBle("(12.345678) can0 1D0#00", t, a, rssi));

  // PresenceTracker
  std::vector<Change> ch;
  PresenceTracker pt2(quiet);
  pt2.onChange(collect, &ch);
  pt2.sighting(1, S(10), -60);                 // one sighting: not yet
  CHECK(ch.empty());
  pt2.sighting(1, S(12), -60);                 // second: present, effective at first sighting
  CHECK(ch.size() == 1 && ch[0].mask == 0x2 && ch[0].t == S(10));
  pt2.sighting(2, S(20), -115);                // too weak: ignored
  pt2.sighting(2, S(21), -115);
  CHECK(ch.size() == 1);
  pt2.sighting(4, S(20), -70);
  pt2.sighting(4, S(100), -70);                // outside the 60 s window: restarts
  CHECK(ch.size() == 1);
  pt2.sighting(4, S(130), -70);
  CHECK(ch.size() == 2 && ch[1].mask == 0x12 && ch[1].t == S(100));
  for (int k = 0; k < 20; k++) pt2.sighting(1, S(130 + 5 * k), -60);   // person 1 seen until 225 s
  pt2.update(S(200));
  CHECK(ch.size() == 2);
  pt2.update(S(206));                          // person 4 last seen 130 s -> absent after 205 s
  CHECK(ch.size() == 3 && ch[2].mask == 0x2 && ch[2].t == S(130));
  pt2.update(S(300));                          // person 1 last seen 225 s -> absent after 300 s
  CHECK(ch.size() == 3);
  pt2.update(S(301));
  CHECK(ch.size() == 4 && ch[3].mask == 0 && ch[3].t == S(225));

  // hold(): while detection is impaired nobody goes absent; the clock restarts afterwards,
  // and an absent person is not made present by it
  {
    std::vector<Change> c;
    PresenceTracker pt(quiet);
    pt.onChange(collect, &c);
    pt.sighting(0, S(0), -60);
    pt.sighting(0, S(1), -60);                 // present, last seen 1 s
    for (int s = 2; s <= 200; s++) { pt.hold(S(s)); pt.update(S(s)); }   // page open 2..200 s
    CHECK(c.size() == 1 && pt.mask() == 1);
    pt.update(S(275));
    CHECK(c.size() == 1);
    pt.update(S(276));                         // 75 s after the hold ended
    CHECK(c.size() == 2 && pt.mask() == 0 && c[1].t == S(200));
    pt.hold(S(300));
    pt.update(S(300));
    CHECK(pt.mask() == 0 && c.size() == 2);
  }

  // PhonePoller + FuelApp-like flow: answers -> present, 75 s of misses -> absent
  {
    PeopleRegistry reg;
    uint8_t irk0[16] = {1}, pub[6] = {0x08, 0x02, 0x3c, 0x28, 0xc3, 0x35};
    reg.add(0, irk0, "pub", pub, 0);
    reg.add(1, irk0, "noaddr");                       // no identity address: never polled
    reg.add(2, irk0, "random", pub, 1);               // random identity: never polled
    reg.add(3, irk0, "pub3", pub, 0);
    CHECK(PhonePoller::pollable(reg, 0) && !PhonePoller::pollable(reg, 1) && !PhonePoller::pollable(reg, 2));
    PhonePoller pp;
    CHECK(pp.next(reg, S(1)) == 0);
    pp.done(0, false, false, S(1));                   // absent: next in 30 s
    CHECK(pp.next(reg, S(1)) == 3);                   // round robin
    pp.done(3, false, false, S(6));
    CHECK(pp.next(reg, S(30)) == -1);
    CHECK(pp.next(reg, S(31)) == 0);
    pp.done(0, true, false, S(31));                   // answered once: confirm in 5 s
    CHECK(pp.next(reg, S(35)) == -1);
    CHECK(pp.next(reg, S(36)) == 3);                  // both due: round robin goes on to 3 first
    pp.done(3, false, false, S(41));
    CHECK(pp.next(reg, S(41)) == 0);
    pp.done(0, true, true, S(36));                    // present: every 20 s
    CHECK(pp.next(reg, S(37)) == 3 || pp.next(reg, S(37)) == -1);
    CHECK(pp.next(reg, S(55)) != 0);
    // person 3 never answered: after 3 misses only every 300 s
    pp.done(3, false, false, S(60));
    CHECK(pp.silent(3) && !pp.silent(0));
    CHECK(pp.next(reg, S(100)) != 3 && pp.next(reg, S(359)) != 3);
  }
  {
    std::vector<Change> c2;
    PresenceTracker pt3(quiet);
    pt3.onChange(collect, &c2);
    PhonePoller pp;
    PeopleRegistry reg;
    uint8_t irk0[16] = {1}, pub[6] = {0x08, 0x02, 0x3c, 0x28, 0xc3, 0x35};
    reg.add(0, irk0, "pub", pub, 0);
    bool answers = true;
    uint64_t presentAt = 0, absentAt = 0;
    for (uint64_t now = S(0); now < S(400); now += S(1)) {   // phone answers until 200 s
      if (now == S(200)) answers = false;
      pt3.update(now);
      int i = pp.next(reg, now);
      if (i < 0) continue;
      bool ok = answers;
      if (ok) pt3.sighting(i, now, 0);
      pp.done(i, ok, pt3.mask() & 1, ok ? now : now + S(5));  // a miss takes ~5 s
      if (!presentAt && (pt3.mask() & 1)) presentAt = now;
      if (presentAt && !absentAt && !(pt3.mask() & 1)) absentAt = now;
    }
    CHECK(presentAt == S(5));                          // asked at 0 and 5 s
    CHECK(c2.size() == 2 && c2[0].t == S(0));
    CHECK(absentAt > S(260) && absentAt < S(300));     // last answer ~185-200 s + 75 s
    CHECK(c2.size() == 2 && c2[1].t >= S(180) && c2[1].t < S(200));
  }

  printf("%s (%d failures)\n", failures ? "FAILED" : "all ble tests pass", failures);
  return failures ? 1 : 0;
}
