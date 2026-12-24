// trips.h - trips & segments on top of CarDecoder. Arduino-free (runs on the PC too).
//
// Trip    = one engine run: opens at the first fuel-counter increment (cranking) or the
//           running edge, closes when the engine stops (or 10 s after a failed start).
// Segment = part of a trip with one constant set of people (bitmask, bit i = registered
//           person i, 0 = "Unknown"). A presence change splits the segment once it has been
//           stable for debounceS; the split is back-dated to the moment of the change. Changes
//           may be reported late with their real (past) time - e.g. BLE decides "absent" 75 s
//           after the last sighting - and are back-dated using a ~4 min fuel/odometer history.
//           Changes settled within graceS of the trip start apply to the whole first segment
//           (phones are found a few seconds after the start - no tiny "Unknown" segments).
// Tank    = number of refuels seen so far (0 = before the first one). The amount paid at
//           refuel k is split among the people by fuel burned in tank k-1 (see ledger.h).
//
// Persistence (power loss must never lose data): closed segments and refuels are appended to
// a log (TripStore); the open segment is checkpointed every checkpointS and recovered on boot.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "carcore.h"

constexpr int kMaxPeople = 32;

enum SegEnd : uint8_t {
  SEG_END_PRESENCE = 1,   // presence set changed
  SEG_END_TRIP = 2,       // engine stopped
  SEG_END_RECOVERED = 3,  // restored from a checkpoint after power loss / reboot
  SEG_END_RESET = 4,      // decoder state reset (replay restarted)
};

inline const char* segEndName(uint8_t r) {
  switch (r) {
    case SEG_END_PRESENCE:  return "presence";
    case SEG_END_TRIP:      return "trip end";
    case SEG_END_RECOVERED: return "recovered";
    case SEG_END_RESET:     return "reset";
    default:                return "?";
  }
}

struct Segment {
  uint32_t seq;        // 1, 2, 3 ... unique
  uint32_t trip;       // 1, 2, 3 ...
  uint32_t people;     // presence bitmask, 0 = Unknown
  uint32_t tank;       // refuels seen before this segment (0 = tank before the first refuel)
  uint32_t odoStart;   // km (0x330); 0 = not known yet
  uint32_t odoEnd;
  uint32_t fuelUl;     // 0x1D0 counter units (assumed ul)
  uint32_t durationS;
  uint8_t  endReason;  // SegEnd
  uint8_t  tankL;      // litres in the tank at the end (0x330 byte 3); 0 = unknown / older record
  uint8_t  pad[2];
};

struct Refuel {
  uint32_t tank;       // tank number this refuel starts (1, 2, ...)
  uint32_t odo;
  uint8_t  fromL, toL; // 0x330 byte 3 before / after
  uint8_t  manual;     // 1 = added on the web page (detection missed it)
  uint8_t  pad;
};

constexpr uint8_t kNobody = 0xFF;

struct Payment {       // amount paid at refuel `tank` (entered on the web page; the last one wins)
  uint32_t tank;
  uint32_t amountCents;  // 0 = payment deleted
  uint8_t  paidBy;       // person id, kNobody = not known
  uint8_t  pad[3];
};

struct Assign {        // segment `seq` belongs to `people` (reassigning; the last one wins)
  uint32_t seq;
  uint32_t people;
};

struct Unrefuel {      // refuel `tank` deleted (1) or restored (0) on the web page; the last one wins.
  uint32_t tank;       // A deleted refuel's segments count to the tank before it, its payment is ignored.
  uint8_t  deleted;
  uint8_t  pad[3];
};

struct Share {         // payment at refuel `tank` split equally among `people` instead of by fuel
  uint32_t tank;       // (used when nothing was burnt before it); people 0 = back to by-fuel
  uint32_t people;
};

enum RecType : uint8_t { REC_SEGMENT = 1, REC_REFUEL = 2, REC_PAYMENT = 3, REC_ASSIGN = 4, REC_UNREFUEL = 5,
                         REC_SHARE = 6 };
constexpr uint32_t kRecMagic = 0x31505254;  // "TRP1"

struct Record {
  uint32_t magic;
  uint8_t  type;
  uint8_t  pad[3];
  union {
    Segment seg;
    Refuel  ref;
    Payment pay;
    Assign  asg;
    Unrefuel unref;
    Share   shr;
    uint8_t raw[36];
  } u;
  uint32_t crc;        // crc32 of all bytes before it
};
static_assert(sizeof(Segment) == 36 && sizeof(Record) == 48, "record layout is stored in flash");

inline uint32_t crc32(const void* data, size_t n) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  uint32_t c = 0xFFFFFFFFu;
  while (n--) {
    c ^= *p++;
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return ~c;
}

inline void sealRecord(Record& r) {
  r.magic = kRecMagic;
  r.crc = crc32(&r, offsetof(Record, crc));
}
inline bool recordValid(const Record& r) {
  return r.magic == kRecMagic && r.crc == crc32(&r, offsetof(Record, crc)) &&
         r.type >= REC_SEGMENT && r.type <= REC_SHARE;
}
inline Record makeRecord(uint8_t type) {
  Record r;
  memset(&r, 0, sizeof r);
  r.type = type;
  return r;
}

// Storage backend: an append-only record log + one overwritable checkpoint slot.
class TripStore {
 public:
  typedef void (*RecordFn)(const Record&, void* ctx);
  virtual ~TripStore() {}
  virtual bool append(const Record& r) = 0;       // record is sealed by the caller
  virtual void forEach(RecordFn fn, void* ctx) = 0;  // valid records in order
  virtual bool saveOpen(const Record& r) = 0;     // checkpoint of the open segment
  virtual bool loadOpen(Record& r) = 0;           // false if none / invalid
  virtual void clearOpen() = 0;
  virtual void wipe() = 0;                        // delete everything
};

// Split a segment's fuel among the people in it (exact: the remainder goes to the lowest bits).
inline void addShares(const Segment& s, uint64_t perPerson[kMaxPeople], uint64_t& unknown) {
  int n = __builtin_popcount(s.people);
  if (n == 0) { unknown += s.fuelUl; return; }
  uint32_t share = s.fuelUl / n, rem = s.fuelUl % n;
  for (int i = 0; i < kMaxPeople; i++)
    if (s.people & (1u << i)) {
      perPerson[i] += share + (rem ? 1 : 0);
      if (rem) rem--;
    }
}

struct TripConfig {
  uint32_t debounceS = 30;     // a presence change must hold this long to split a segment
  uint32_t graceS = 90;        // changes within this time after trip start relabel segment 1
  uint32_t checkpointS = 10;   // save the open segment at most this often (power is cut with the
                               // ignition: up to this much of the last segment is lost)
  uint32_t failedStartS = 10;  // close a trip whose engine never ran after this long w/o fuel
};

class TripTracker {
 public:
  TripTracker(TripStore& store, LogFn log, TripConfig cfg = TripConfig())
      : store_(store), log_(log), cfg_(cfg) {}

  // Call once at boot: restores counters from the log and closes a checkpointed segment.
  void begin() {
    open_ = false;
    hasPending_ = false;
    synced_ = false;
    nextSeq_ = 1; trip_ = 0; tank_ = 0;
    lastTankL_ = 0;
    store_.forEach(&TripTracker::scanRecord, this);
    Record r;
    if (store_.loadOpen(r) && r.type == REC_SEGMENT) {
      if (r.u.seg.seq >= nextSeq_) {
        r.u.seg.endReason = SEG_END_RECOVERED;
        sealRecord(r);
        store_.append(r);
        logSegment(0, r.u.seg, "RECOVERED SEGMENT");
        nextSeq_ = r.u.seg.seq + 1;
        if (r.u.seg.trip > trip_) trip_ = r.u.seg.trip;
        if (r.u.seg.tankL) lastTankL_ = r.u.seg.tankL;
      }
    }
    store_.clearOpen();
  }

  // Presence from the BLE layer (bitmask of registered people in the car), effective at t_us
  // (may lie in the past, up to the history length).
  void setPresence(uint32_t mask, uint64_t t_us) {
    if (mask == people_) { hasPending_ = false; return; }
    if (hasPending_ && mask == pendingMask_) return;
    hasPending_ = true;
    pendingMask_ = mask;
    pendingT_ = t_us;
    stateAt(t_us, pendingFuel_, pendingOdo_);
    maybeCommit(t_us > lastT_ ? t_us : lastT_);
  }

  // Call after every CarDecoder::handle().
  void update(const CarState& st) {
    uint64_t t = st.lastT;
    if (!synced_) {                                   // first frame after boot
      resync(st);
      lastRefuels_ = 0;                               // this very frame may have detected one
      synced_ = true;
    }
    if (st.fuelTotalUl < lastFuel_ || t + 1000000ULL < lastT_) {   // decoder was reset
      if (open_) closeTrip(lastT_, SEG_END_RESET);
      resync(st);
    }
    if (st.kombiValid) {
      lastOdo_ = st.odoRaw;
      if (st.tankL) lastTankL_ = st.tankL;
      if (open_ && seg_.odoStart == 0) seg_.odoStart = st.odoRaw;
    }
    if (st.refuelCount != lastRefuels_) {
      lastRefuels_ = st.refuelCount;
      Record r = makeRecord(REC_REFUEL);
      r.u.ref.tank = ++tank_;
      if (open_) seg_.tank = tank_;                   // found just after boot, engine already on
      r.u.ref.odo = lastOdo_;
      r.u.ref.fromL = st.refuelFromL;
      r.u.ref.toL = st.refuelToL;
      sealRecord(r);
      store_.append(r);
      log_("[%7.1fs] TANK #%lu starts: %u L -> %u L at %lu km\n", t / 1e6, (unsigned long)tank_,
           st.refuelFromL, st.refuelToL, (unsigned long)lastOdo_);
    }
    if (st.fuelTotalUl > lastFuel_) {
      lastFuelT_ = t;
      if (!open_) openTrip(t, lastFuel_);             // first increment (cranking) counts too
    }
    if (st.running && !open_) openTrip(t, st.fuelTotalUl);
    lastFuel_ = st.fuelTotalUl;
    lastT_ = t;
    if (histN_ == 0 || t >= hist_[(histHead_ + kHist - 1) % kHist].t + 1000000ULL) {
      hist_[histHead_] = {t, lastFuel_, lastOdo_};
      histHead_ = (histHead_ + 1) % kHist;
      if (histN_ < kHist) histN_++;
    }

    maybeCommit(t);

    if (open_) {
      if (st.running) ranInTrip_ = true;
      if (!st.running && (ranInTrip_ || t > lastFuelT_ + cfg_.failedStartS * 1000000ULL)) {
        closeTrip(t, SEG_END_TRIP);
      } else if (t >= lastCheckpointT_ + cfg_.checkpointS * 1000000ULL) {
        Record r = makeRecord(REC_SEGMENT);
        r.u.seg = snapshot(t, lastFuel_, lastOdo_, SEG_END_RECOVERED);
        sealRecord(r);
        store_.saveOpen(r);
        lastCheckpointT_ = t;
      }
    }
  }

  bool tripOpen() const { return open_; }
  uint32_t presence() const { return people_; }
  uint32_t tank() const { return tank_; }
  uint32_t trip() const { return trip_; }
  uint8_t  lastTankL() const { return lastTankL_; }   // survives a power-off; 0 = unknown

  // The open segment as it would be closed now (live display); false when no trip is open.
  bool liveSegment(Segment& out) const {
    if (!open_) return false;
    out = snapshot(lastT_, lastFuel_, lastOdo_, 0);
    return true;
  }

  // Refuel that the 0x330 detection missed, entered on the web page. Only with no trip open.
  bool manualRefuel() {
    if (open_) return false;
    Record r = makeRecord(REC_REFUEL);
    r.u.ref.tank = ++tank_;
    r.u.ref.odo = lastOdo_;
    r.u.ref.manual = 1;
    r.u.ref.toL = lastTankL_;                         // so the next boot does not detect it again
    sealRecord(r);
    store_.append(r);
    log_("[%7.1fs] TANK #%lu starts (entered manually)\n", lastT_ / 1e6, (unsigned long)tank_);
    return true;
  }

 private:
  TripStore& store_;
  LogFn log_;
  TripConfig cfg_;

  uint32_t nextSeq_ = 1, trip_ = 0, tank_ = 0;
  bool synced_ = false;
  uint64_t lastFuel_ = 0, lastT_ = 0, lastFuelT_ = 0;
  uint32_t lastOdo_ = 0, lastRefuels_ = 0;
  uint8_t  lastTankL_ = 0;

  bool open_ = false, ranInTrip_ = false, firstSeg_ = false;
  Segment seg_{};
  uint64_t segStartT_ = 0, segStartFuel_ = 0, tripStartT_ = 0, lastCheckpointT_ = 0;

  // fuel / odometer history, one entry per second (back-dating late presence changes)
  struct Snap { uint64_t t, fuel; uint32_t odo; };
  static constexpr int kHist = 240;
  Snap hist_[kHist];
  int histHead_ = 0, histN_ = 0;

  uint32_t people_ = 0;
  bool hasPending_ = false;
  uint32_t pendingMask_ = 0, pendingOdo_ = 0;
  uint64_t pendingT_ = 0, pendingFuel_ = 0;

  static void scanRecord(const Record& r, void* ctx) {
    TripTracker* self = static_cast<TripTracker*>(ctx);
    if (r.type == REC_SEGMENT) {
      if (r.u.seg.seq >= self->nextSeq_) self->nextSeq_ = r.u.seg.seq + 1;
      if (r.u.seg.trip > self->trip_) self->trip_ = r.u.seg.trip;
      if (r.u.seg.tankL) self->lastTankL_ = r.u.seg.tankL;
    } else if (r.type == REC_REFUEL && r.u.ref.tank > self->tank_) {
      self->tank_ = r.u.ref.tank;
      self->lastTankL_ = r.u.ref.toL;
    }
  }

  // Fuel and odometer at time t: interpolated from the history, current values for t >= now.
  void stateAt(uint64_t t, uint64_t& fuel, uint32_t& odo) const {
    fuel = lastFuel_;
    odo = lastOdo_;
    if (t >= lastT_ || histN_ == 0) return;
    const Snap* next = nullptr;                      // walk back from the newest entry
    for (int k = 1; k <= histN_; k++) {
      const Snap& s = hist_[(histHead_ + kHist - k) % kHist];
      if (s.t <= t) {
        fuel = s.fuel;
        odo = s.odo;
        uint64_t nt = next ? next->t : lastT_, nf = next ? next->fuel : lastFuel_;
        if (nt > s.t) fuel += (nf - s.fuel) * (t - s.t) / (nt - s.t);
        return;
      }
      next = &s;
    }
    fuel = next->fuel;                               // older than the history: oldest entry
    odo = next->odo;
  }

  void resync(const CarState& st) {
    histN_ = 0;
    lastFuel_ = st.fuelTotalUl;
    lastT_ = st.lastT;
    lastFuelT_ = st.lastT;
    lastRefuels_ = st.refuelCount;
    if (st.kombiValid) lastOdo_ = st.odoRaw;
  }

  Segment snapshot(uint64_t t, uint64_t fuel, uint32_t odo, uint8_t reason) const {
    Segment s = seg_;
    s.fuelUl = (uint32_t)(fuel - segStartFuel_);
    s.odoEnd = odo;
    s.durationS = (uint32_t)((t - segStartT_) / 1000000ULL);
    s.endReason = reason;
    s.tankL = lastTankL_;
    return s;
  }

  void openSegment(uint64_t t, uint64_t fuel, uint32_t odo) {
    memset(&seg_, 0, sizeof seg_);
    seg_.seq = nextSeq_++;
    seg_.trip = trip_;
    seg_.people = people_;
    seg_.tank = tank_;
    seg_.odoStart = odo;
    segStartT_ = t;
    segStartFuel_ = fuel;
    lastCheckpointT_ = t;
  }

  void closeSegment(uint64_t t, uint64_t fuel, uint32_t odo, uint8_t reason) {
    Record r = makeRecord(REC_SEGMENT);
    r.u.seg = snapshot(t, fuel, odo, reason);
    sealRecord(r);
    store_.append(r);
    store_.clearOpen();
    logSegment(t, r.u.seg, "SEGMENT");
  }

  void openTrip(uint64_t t, uint64_t fuelBase) {
    trip_++;
    open_ = true;
    ranInTrip_ = false;
    firstSeg_ = true;
    tripStartT_ = t;
    openSegment(t, fuelBase, lastOdo_);
    log_("[%7.1fs] TRIP #%lu started, people=0x%lx, tank #%lu\n", t / 1e6, (unsigned long)trip_,
         (unsigned long)people_, (unsigned long)tank_);
  }

  void closeTrip(uint64_t t, uint8_t reason) {
    closeSegment(t, lastFuel_, lastOdo_, reason);
    open_ = false;
    log_("[%7.1fs] TRIP #%lu ended\n", t / 1e6, (unsigned long)trip_);
  }

  void maybeCommit(uint64_t now) {
    if (!hasPending_ || now < pendingT_ + cfg_.debounceS * 1000000ULL) return;
    hasPending_ = false;
    uint32_t mask = pendingMask_;
    if (open_) {
      bool inGrace = firstSeg_ && pendingT_ < tripStartT_ + cfg_.graceS * 1000000ULL;
      if (inGrace || pendingT_ <= segStartT_) {
        log_("[%7.1fs] people 0x%lx -> 0x%lx (segment #%lu relabelled)\n", now / 1e6,
             (unsigned long)seg_.people, (unsigned long)mask, (unsigned long)seg_.seq);
        seg_.people = mask;
      } else {
        closeSegment(pendingT_, pendingFuel_, pendingOdo_, SEG_END_PRESENCE);
        people_ = mask;
        openSegment(pendingT_, pendingFuel_, pendingOdo_);
        firstSeg_ = false;
      }
    }
    people_ = mask;
  }

  void logSegment(uint64_t t, const Segment& s, const char* what) {
    log_("[%7.1fs] %s #%lu trip %lu people=0x%lx tank %lu: %.6f L, odo %lu-%lu, %lu s (%s)\n",
         t / 1e6, what, (unsigned long)s.seq, (unsigned long)s.trip, (unsigned long)s.people,
         (unsigned long)s.tank, s.fuelUl / 1e6, (unsigned long)s.odoStart, (unsigned long)s.odoEnd,
         (unsigned long)s.durationS, segEndName(s.endReason));
  }
};
