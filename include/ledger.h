// ledger.h - who owes what, computed from the trip log. Arduino-free (runs on the PC too).
//
// Settlement rule (decision 2026-12-20): every refuel is an expense of the person who paid it,
// split among the people in proportion to the fuel they burned since the previous refuel, i.e.
// the amount paid at refuel k is split by the consumption of tank k-1 (tank 0 = everything
// before the first refuel). With a full tank at every refuel this is exact - the pump refills
// what was burned - and it needs no calibration of the 0x1D0 counter (only ratios matter).
// Balances sum to zero, except for shares of "Unknown" segments (nobody detected) until they
// are reassigned on the web page, and payments with no consumption to split.
//
// Deleted refuels (REC_UNREFUEL) merge their tank into the previous one. A payment can be split
// equally among chosen people instead (REC_SHARE), e.g. when nothing was burnt before it.
//
// Built by reading the whole log (two passes: corrections first, then the rest), so the
// memory use does not grow with the number of segments - only with the number of tanks.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
#include "trips.h"

struct TankUse {                    // fuel burned while tank k was the current one
  uint64_t person[kMaxPeople];      // counter units (assumed ul), shares of shared segments
  uint64_t unknown;
  uint32_t segments;
  bool     refuel;                  // tank k was started by a refuel record (k >= 1)
  Refuel   ref;
  bool     paid;                    // payment for refuel k entered
  Payment  pay;
  bool     deleted;                 // refuel k deleted: its fuel counts to the tank before it
  uint32_t share;                   // payment split equally among these people (0 = by fuel)
  uint64_t total() const {
    uint64_t t = unknown;
    for (int i = 0; i < kMaxPeople; i++) t += person[i];
    return t;
  }
};

class Ledger {
 public:
  std::vector<TankUse> tanks;       // index = tank number
  int64_t paidCents[kMaxPeople];    // what each person paid
  int64_t owedCents[kMaxPeople];    // their share of the split payments
  int64_t unknownCents = 0;         // shares of "Unknown" segments (reassign to settle)
  int64_t unsplitCents = 0;         // payments with no consumption before them
  uint32_t segments = 0;

  // Recent segments for display (newest last), with reassignments applied.
  static constexpr int kRecent = 40;           // the page's timeline
  Segment recent[kRecent];
  int recentN = 0;
  static constexpr int kUnknownMax = 20;
  Segment unknownSegs[kUnknownMax];  // newest "Unknown" segments still to reassign
  int unknownN = 0;
  uint32_t unknownTotal = 0;         // all of them, also those not listed

  // live = the open segment (not in the log yet), or nullptr.
  void build(TripStore& store, const Segment* live = nullptr) {
    clear();
    store.forEach(&Ledger::collectAssign, this);
    store.forEach(&Ledger::collect, this);
    if (live) addSegment(*live);
    for (auto& s : shr_)
      if (s.seq < tanks.size()) tanks[s.seq].share = s.people;   // seq = tank here
    settle();
  }

  int64_t balanceCents(int person) const { return paidCents[person] - owedCents[person]; }

  // Tank a segment of tank k counts to: k, or the nearest earlier one that was not deleted.
  uint32_t effTank(uint32_t k) const {
    while (k > 0 && isDeleted(k)) k--;
    return k;
  }
  bool isDeleted(uint32_t k) const {
    for (uint32_t d : del_) if (d == k) return true;
    return false;
  }

  // Owed per person for tank k's payment (k >= 1); false if no payment.
  bool split(uint32_t k, int64_t out[kMaxPeople], int64_t& unknown, int64_t& unsplit) const {
    memset(out, 0, sizeof(int64_t) * kMaxPeople);
    unknown = unsplit = 0;
    if (k == 0 || k >= tanks.size() || !tanks[k].paid || tanks[k].pay.amountCents == 0) return false;
    if (tanks[k].deleted) return false;
    const int64_t amount = tanks[k].pay.amountCents;
    if (uint32_t m = tanks[k].share) {               // equal split among chosen people
      int n = 0;
      for (int i = 0; i < kMaxPeople; i++) n += m >> i & 1;
      int64_t left = amount % n;
      for (int i = 0; i < kMaxPeople; i++)
        if (m >> i & 1) out[i] = amount / n + (left-- > 0 ? 1 : 0);
      return true;
    }
    const TankUse& use = tanks[effTank(k - 1)];
    const uint64_t total = use.total();
    if (total == 0) { unsplit = amount; return true; }
    // Largest remainder: exact sum, rounding errors go to the largest fractions.
    int64_t given = 0;
    uint64_t rem[kMaxPeople + 1];
    for (int i = 0; i <= kMaxPeople; i++) {
      uint64_t f = i < kMaxPeople ? use.person[i] : use.unknown;
      int64_t v = (int64_t)((uint64_t)amount * f / total);
      rem[i] = (uint64_t)amount * f % total;
      if (i < kMaxPeople) out[i] = v; else unknown = v;
      given += v;
    }
    for (int64_t left = amount - given; left > 0; left--) {
      int best = 0;
      for (int i = 1; i <= kMaxPeople; i++) if (rem[i] > rem[best]) best = i;
      rem[best] = 0;
      if (best < kMaxPeople) out[best]++; else unknown++;
    }
    return true;
  }

 private:
  struct Asg { uint32_t seq, people; };
  std::vector<Asg> asg_;
  std::vector<uint32_t> del_;       // deleted refuels
  std::vector<Asg> shr_;            // manual splits (tank, people)

  void clear() {
    tanks.clear();
    memset(paidCents, 0, sizeof paidCents);
    memset(owedCents, 0, sizeof owedCents);
    unknownCents = unsplitCents = 0;
    segments = 0;
    recentN = unknownN = 0;
    unknownTotal = 0;
    asg_.clear();
    del_.clear();
    shr_.clear();
  }

  TankUse& tank(uint32_t k) {
    if (k > 100000) k = 100000;                      // corrupt record guard
    while (tanks.size() <= k) {
      TankUse t;
      memset(&t, 0, sizeof t);
      tanks.push_back(t);
    }
    return tanks[k];
  }

  static void collectAssign(const Record& r, void* ctx) {
    Ledger* self = static_cast<Ledger*>(ctx);
    if (r.type == REC_UNREFUEL) {
      auto& d = self->del_;
      for (size_t i = 0; i < d.size(); i++)
        if (d[i] == r.u.unref.tank) { d.erase(d.begin() + i); break; }
      if (r.u.unref.deleted && r.u.unref.tank > 0) d.push_back(r.u.unref.tank);
      return;
    }
    if (r.type == REC_SHARE) {
      for (auto& a : self->shr_)
        if (a.seq == r.u.shr.tank) { a.people = r.u.shr.people; return; }
      self->shr_.push_back({r.u.shr.tank, r.u.shr.people});
      return;
    }
    if (r.type != REC_ASSIGN) return;
    for (auto& a : self->asg_)
      if (a.seq == r.u.asg.seq) { a.people = r.u.asg.people; return; }
    self->asg_.push_back({r.u.asg.seq, r.u.asg.people});
  }

  static void collect(const Record& r, void* ctx) {
    Ledger* self = static_cast<Ledger*>(ctx);
    if (r.type == REC_SEGMENT) {
      self->addSegment(r.u.seg);
    } else if (r.type == REC_REFUEL) {
      TankUse& t = self->tank(r.u.ref.tank);
      t.refuel = true;
      t.ref = r.u.ref;
      t.deleted = self->isDeleted(r.u.ref.tank);
    } else if (r.type == REC_PAYMENT) {
      TankUse& t = self->tank(r.u.pay.tank);
      t.paid = r.u.pay.amountCents != 0;
      t.pay = r.u.pay;
    }
  }

  void addSegment(Segment s) {
    for (auto& a : asg_)
      if (a.seq == s.seq) s.people = a.people;
    tank(s.tank);                                    // keep the numbering dense
    TankUse& t = tank(effTank(s.tank));
    t.segments++;
    addShares(s, t.person, t.unknown);
    segments++;
    if (recentN == kRecent) { memmove(recent, recent + 1, sizeof(Segment) * (kRecent - 1)); recentN--; }
    recent[recentN++] = s;
    if (s.people == 0 && s.fuelUl > 0) {
      unknownTotal++;
      if (unknownN == kUnknownMax) { memmove(unknownSegs, unknownSegs + 1, sizeof(Segment) * (kUnknownMax - 1)); unknownN--; }
      unknownSegs[unknownN++] = s;
    }
  }

  void settle() {
    for (uint32_t k = 1; k < tanks.size(); k++) {
      const TankUse& t = tanks[k];
      if (!t.paid || t.deleted) continue;
      if (t.pay.paidBy < kMaxPeople) paidCents[t.pay.paidBy] += t.pay.amountCents;
      int64_t owed[kMaxPeople], unk, uns;
      split(k, owed, unk, uns);
      for (int i = 0; i < kMaxPeople; i++) owedCents[i] += owed[i];
      unknownCents += unk;
      unsplitCents += uns;
    }
  }
};

// Amount typed on the web page ("251,37", "251.37", "251") -> cents; false if malformed.
inline bool parseCents(const char* s, uint32_t& cents) {
  while (*s == ' ') s++;
  uint64_t v = 0;
  int digits = 0, frac = -1;
  for (; *s; s++) {
    if (*s >= '0' && *s <= '9') {
      if (frac >= 2) return false;
      v = v * 10 + (*s - '0');
      digits++;
      if (frac >= 0) frac++;
      if (v > 100000000ULL) return false;            // > 1 000 000 zl
    } else if ((*s == ',' || *s == '.') && frac < 0) {
      frac = 0;
    } else if (*s == ' ') {
      while (*s == ' ') s++;
      if (*s) return false;
      break;
    } else {
      return false;
    }
  }
  if (!digits || frac == 0) return false;
  if (frac < 0) frac = 0;
  while (frac < 2) { v *= 10; frac++; }
  cents = (uint32_t)v;
  return true;
}
