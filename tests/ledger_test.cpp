// Unit tests for ledger.h (payment split by fuel burned since the previous refuel).
#include <cstdio>
#include "ledger.h"
#include "tripstore_mem.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static uint32_t seqN = 1;
static void seg(MemTripStore& st, uint32_t tank, uint32_t people, uint32_t fuel) {
  Record r = makeRecord(REC_SEGMENT);
  r.u.seg.seq = seqN++; r.u.seg.trip = 1; r.u.seg.tank = tank; r.u.seg.people = people; r.u.seg.fuelUl = fuel;
  sealRecord(r); st.append(r);
}
static void refuel(MemTripStore& st, uint32_t tank) {
  Record r = makeRecord(REC_REFUEL); r.u.ref.tank = tank; sealRecord(r); st.append(r);
}
static void pay(MemTripStore& st, uint32_t tank, uint32_t cents, uint8_t by) {
  Record r = makeRecord(REC_PAYMENT); r.u.pay.tank = tank; r.u.pay.amountCents = cents; r.u.pay.paidBy = by;
  sealRecord(r); st.append(r);
}
static void assign(MemTripStore& st, uint32_t seq, uint32_t people) {
  Record r = makeRecord(REC_ASSIGN); r.u.asg.seq = seq; r.u.asg.people = people; sealRecord(r); st.append(r);
}

static void unrefuel(MemTripStore& st, uint32_t tank, bool del) {
  Record r = makeRecord(REC_UNREFUEL); r.u.unref.tank = tank; r.u.unref.deleted = del; sealRecord(r); st.append(r);
}

static void share(MemTripStore& st, uint32_t tank, uint32_t people) {
  Record r = makeRecord(REC_SHARE); r.u.shr.tank = tank; r.u.shr.people = people; sealRecord(r); st.append(r);
}

int main() {
  uint32_t c;
  CHECK(parseCents("251,37", c) && c == 25137);
  CHECK(parseCents("251.3", c) && c == 25130);
  CHECK(parseCents(" 251 ", c) && c == 25100);
  CHECK(!parseCents("251,", c) && !parseCents("2,513", c) && !parseCents("abc", c) && !parseCents("", c));
  CHECK(!parseCents("1,2,3", c) && !parseCents("-5", c) && !parseCents("5 5", c));

  MemTripStore st;
  // tank 0: person 0 alone 3 L, persons 0+1 together 2 L, unknown 1 L
  seg(st, 0, 0x1, 3000000);
  seg(st, 0, 0x3, 2000000);
  seg(st, 0, 0x0, 1000000);   // seq 3
  refuel(st, 1);
  seg(st, 1, 0x2, 500000);    // tank 1 burned by person 1 (paid at refuel 2, not entered yet)

  Ledger L;
  L.build(st);
  CHECK(L.tanks.size() == 2 && L.tanks[0].total() == 6000000 && L.tanks[1].refuel);
  CHECK(L.balanceCents(0) == 0 && L.unknownCents == 0 && L.unknownN == 1 && L.unknownSegs[0].seq == 3);

  pay(st, 1, 30000, 1);       // person 1 paid 300.00 zl at refuel 1 -> split by tank 0: 4/6, 1/6, unknown 1/6
  L.build(st);
  CHECK(L.paidCents[1] == 30000);
  CHECK(L.owedCents[0] == 20000 && L.owedCents[1] == 5000 && L.unknownCents == 5000);
  CHECK(L.balanceCents(0) == -20000 && L.balanceCents(1) == 25000);

  assign(st, 3, 0x1);         // the unknown litre was person 0
  L.build(st);
  CHECK(L.unknownCents == 0 && L.unknownN == 0 && L.owedCents[0] == 25000);
  CHECK(L.balanceCents(0) + L.balanceCents(1) == 0);

  pay(st, 1, 30001, 0);       // correction: the last payment wins, now person 0 paid 300.01
  L.build(st);
  CHECK(L.paidCents[0] == 30001 && L.paidCents[1] == 0);
  int64_t sum = 0;
  for (int i = 0; i < kMaxPeople; i++) sum += L.balanceCents(i);
  CHECK(sum == 0);            // remainders exact

  // rounding: 100 cents over three equal shares -> 34/33/33, sum exact
  MemTripStore s2;
  seg(s2, 0, 0x7, 3000000);
  refuel(s2, 1);
  pay(s2, 1, 100, 0);
  Ledger L2;
  L2.build(s2);
  CHECK(L2.owedCents[0] + L2.owedCents[1] + L2.owedCents[2] == 100);
  CHECK(L2.owedCents[0] >= 33 && L2.owedCents[0] <= 34 && L2.owedCents[2] >= 33);

  // payment with nothing burned before it, payment deleted (0), live segment counted
  MemTripStore s3;
  refuel(s3, 1);
  pay(s3, 1, 5000, 2);
  Ledger L3;
  L3.build(s3);
  CHECK(L3.unsplitCents == 5000 && L3.paidCents[2] == 5000);
  pay(s3, 1, 0, 2);
  L3.build(s3);
  CHECK(L3.unsplitCents == 0 && L3.paidCents[2] == 0 && !L3.tanks[1].paid);
  Segment live{};
  live.seq = 99; live.tank = 1; live.people = 0x4; live.fuelUl = 700000;
  L3.build(s3, &live);
  CHECK(L3.tanks[1].person[2] == 700000 && L3.recentN == 1);

  // deleting a refuel (false detection): tank 2 merges into tank 1, the payment at 2 is ignored,
  // the payment at 3 is split by tanks 1+2 together; restoring brings it all back
  MemTripStore s4;
  seg(s4, 0, 0x1, 1000000);
  refuel(s4, 1);
  seg(s4, 1, 0x1, 1000000);   // person 0, 1 L
  refuel(s4, 2);              // false refuel
  pay(s4, 2, 1000, 0);
  seg(s4, 2, 0x2, 3000000);   // person 1, 3 L
  refuel(s4, 3);
  pay(s4, 3, 4000, 1);        // 40.00 zl by person 1
  Ledger L4;
  L4.build(s4);
  CHECK(L4.owedCents[0] == 1000 + 0 && L4.owedCents[1] == 4000 && L4.paidCents[0] == 1000);
  unrefuel(s4, 2, true);
  L4.build(s4);
  CHECK(L4.tanks[2].deleted && L4.tanks[2].total() == 0 && L4.tanks[1].total() == 4000000);
  CHECK(L4.paidCents[0] == 0 && L4.owedCents[0] == 1000 && L4.owedCents[1] == 3000);
  CHECK(L4.effTank(2) == 1 && L4.effTank(3) == 3);
  CHECK(L4.balanceCents(0) + L4.balanceCents(1) == 0);
  unrefuel(s4, 2, false);
  L4.build(s4);
  CHECK(!L4.tanks[2].deleted && L4.paidCents[0] == 1000 && L4.owedCents[1] == 4000);
  unrefuel(s4, 3, true);      // the current tank deleted: live fuel counts to tank 2
  Segment lv{};
  lv.seq = 50; lv.tank = 3; lv.people = 0x1; lv.fuelUl = 500000;
  L4.build(s4, &lv);
  CHECK(L4.effTank(3) == 2 && L4.tanks[2].person[0] == 500000 && L4.paidCents[1] == 0);

  // manual equal split of a payment with nothing burnt before it; 0 = back to unsplit
  MemTripStore s5;
  refuel(s5, 1);
  pay(s5, 1, 1001, 0);
  Ledger L5;
  L5.build(s5);
  CHECK(L5.unsplitCents == 1001);
  share(s5, 1, 0x7);
  L5.build(s5);
  CHECK(L5.unsplitCents == 0 && L5.tanks[1].share == 0x7);
  CHECK(L5.owedCents[0] == 334 && L5.owedCents[1] == 334 && L5.owedCents[2] == 333);
  CHECK(L5.balanceCents(0) + L5.balanceCents(1) + L5.balanceCents(2) == 0);
  share(s5, 1, 0);
  L5.build(s5);
  CHECK(L5.unsplitCents == 1001 && L5.owedCents[0] == 0);

  printf("%s (%d failures)\n", failures ? "FAILED" : "all ledger tests pass", failures);
  return failures ? 1 : 0;
}
