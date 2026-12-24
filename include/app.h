// app.h - the whole fuel-splitter pipeline in one place, shared by the ESP32 firmware and the
// PC host test (Arduino-free):  K-CAN frames -> CarDecoder -> TripTracker
//                               BLE adverts  -> PeopleRegistry -> PresenceTracker -> TripTracker
#pragma once
#include "ble_presence.h"
#include "carcore.h"
#include "trips.h"

class FuelApp {
 public:
  CarDecoder car;
  TripTracker trips;
  PeopleRegistry people;
  PresenceTracker presence;
  PhonePoller poller;

  FuelApp(TripStore& store, LogFn log, TripConfig tc = TripConfig(), PresenceConfig pc = PresenceConfig())
      : car(log), trips(store, log, tc), presence(log, pc), log_(log) {
    presence.onChange(&FuelApp::presenceChanged, this);
  }

  void begin() {                                     // boot: recover trips, nobody present yet
    presence.reset();
    poller.reset();
    trips.begin();
    car.setTankBefore(trips.lastTankL());            // refuel while the power was off
  }

  void resetCar() { car = CarDecoder(log_); }

  void frame(const Frame& f) {
    car.handle(f);
    presence.update(f.t_us);
    trips.update(car.st);
  }

  // One BLE advertisement (address MSB-first). Time base = frame time, so the ESP32 can pass
  // now() for live scanning and replay keeps the log's clock.
  void ble(const uint8_t addr[6], int8_t rssi, uint64_t t) {
    int p = people.resolve(addr);
    if (p >= 0) presence.sighting(p, t, rssi);
  }

  // Classic BT polling: whom to ask now (-1 = nobody due), and the answer.
  int pollNext(uint64_t t) { return poller.next(people, t); }
  void pollResult(int person, bool answered, uint64_t t) {
    if (answered) presence.sighting(person, t, 0);
    poller.done(person, answered, presence.mask() >> person & 1, t);
  }

  // Stand-in for BLE in synthetic logs / replay.
  void presenceLine(uint32_t mask, uint64_t t) { lineMask_ = mask; trips.setPresence(mask, t); }

  // Who is in the car now (BLE, or the stand-in presence lines of synthetic logs).
  uint32_t presentMask() const { return presence.mask() | lineMask_; }

  uint64_t now() const { return car.st.lastT; }

  // Scan for phones while the key is in (bus awake, terminal != off) or a trip is still open.
  bool scanWanted() const {
    return (car.st.terminalValid && car.st.terminal != 0x00) || trips.tripOpen();
  }

 private:
  LogFn log_;
  uint32_t lineMask_ = 0;
  static void presenceChanged(uint32_t mask, uint64_t t, void* ctx) {
    static_cast<FuelApp*>(ctx)->trips.setPresence(mask, t);
  }
};

// "# PERSON 3 ec0234a357c8ad05341010a60a397d9b Gabriel" (synthetic log header) or
// "!person 3 ec02... Gabriel" (replay command): registers a phone. Returns the id or -1.
inline int parsePersonLine(const char* s, PeopleRegistry& reg) {
  const char* p = strstr(s, "PERSON ");
  if (!p) p = strstr(s, "person ");
  if (!p) return -1;
  p += 7;
  char* e;
  long id = strtol(p, &e, 10);
  if (e == p || *e != ' ' || id < 0 || id >= kMaxPeople) return -1;
  uint8_t irk[16];
  if (!parseHex(e + 1, irk, 16)) return -1;
  const char* name = e + 1 + 32;
  while (*name == ' ') name++;
  char nm[32];
  size_t n = 0;
  while (name[n] && name[n] != '\r' && name[n] != '\n' && n < sizeof nm - 1) { nm[n] = name[n]; n++; }
  nm[n] = 0;
  return reg.add((int)id, irk, nm) ? (int)id : -1;
}
