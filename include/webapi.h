// webapi.h - the web page's JSON API, independent of the HTTP server (Arduino-free): the ESP32
// maps its WebServer onto WebApi::handle(), the PC test server (tools/web_host.cpp) its sockets.
//
//   GET  /api/state                       everything the page shows
//   POST /api/pay      tank, amount, by   amount paid at refuel `tank` by person `by` (0 = delete)
//   POST /api/assign   seq, people        segment `seq` belongs to `people` (bitmask)
//   POST /api/refuel   [amount, by]       refuel the detection missed (only with no trip open), + payment
//   POST /api/share    tank, people       split payment `tank` equally among `people` (0 = by fuel)
//   POST /api/unrefuel tank, deleted      delete (1) / restore (0) refuel `tank`
//   POST /api/register name               start phone enrollment (pairing window)
//   POST /api/forget   id                 remove a registered phone (its history stays)
// POST bodies are application/x-www-form-urlencoded.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include "app.h"
#include "ledger.h"

// Platform services the API needs (enrollment runs in the BLE code, people.bin is on flash).
class WebHooks {
 public:
  virtual ~WebHooks() {}
  virtual bool startEnroll(int id, const char* name) = 0;
  virtual std::string enrollStatus() = 0;   // JSON object
  virtual bool savePeople() = 0;
  virtual bool memoryOk() { return true; }  // enough free heap to build a response
  virtual bool scanning() { return true; }  // looking for phones right now
  virtual uint32_t scanningForS() { return 600; }   // ... for how long (phones show up within ~2 min)
};

struct WebResp {
  int status = 200;
  const char* type = "application/json";
  std::string body;
};

// Value of `key` in a form body ("a=1&name=Ala+Ma%20Kota"), URL-decoded; false if missing.
inline bool formValue(const char* body, const char* key, std::string& out) {
  size_t klen = strlen(key);
  const char* p = body;
  while (p && *p) {
    const char* amp = strchr(p, '&');
    const char* end = amp ? amp : p + strlen(p);
    if ((size_t)(end - p) > klen && !strncmp(p, key, klen) && p[klen] == '=') {
      out.clear();
      for (const char* q = p + klen + 1; q < end; q++) {
        if (*q == '+') out += ' ';
        else if (*q == '%' && q + 2 < end + 1 && hexNibble(q[1]) >= 0 && hexNibble(q[2]) >= 0) {
          out += (char)(hexNibble(q[1]) << 4 | hexNibble(q[2]));
          q += 2;
        } else out += *q;
      }
      return true;
    }
    p = amp ? amp + 1 : nullptr;
  }
  return false;
}

inline bool parseUint(const std::string& s, uint32_t& v) {
  if (s.empty() || s.size() > 10) return false;
  uint64_t x = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
    x = x * 10 + (c - '0');
  }
  if (x > 0xFFFFFFFFull) return false;
  v = (uint32_t)x;
  return true;
}

class Json {                        // tiny JSON writer
 public:
  std::string s;
  Json& raw(const char* t) { s += t; return *this; }
  Json& key(const char* k) { comma(); quote(k); s += ':'; fresh_ = true; return *this; }
  Json& str(const char* v) { comma(); quote(v); return *this; }
  Json& num(int64_t v) { comma(); s += std::to_string(v); return *this; }
  Json& boolean(bool v) { comma(); s += v ? "true" : "false"; return *this; }
  Json& open(char c) { comma(); s += c; fresh_ = true; return *this; }
  Json& close(char c) { s += c; fresh_ = false; return *this; }
  Json& insert(const std::string& v) { comma(); s += v; return *this; }

 private:
  bool fresh_ = true;
  void quote(const char* v) {
    s += '"';
    for (const unsigned char* p = (const unsigned char*)v; *p; p++) {
      if (*p == '"' || *p == '\\') { s += '\\'; s += (char)*p; }
      else if (*p < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", *p); s += b; }
      else s += (char)*p;
    }
    s += '"';
  }
  void comma() {
    if (!fresh_) s += ',';
    fresh_ = false;
  }
};

class WebApi {
 public:
  WebApi(FuelApp& app, TripStore& store, WebHooks& hooks) : app_(app), store_(store), hooks_(hooks) {}

  WebResp handle(const char* method, const char* path, const char* body) {
    bool post = !strcmp(method, "POST");
    // The ESP32 aborts on a failed allocation (std::bad_alloc, no exceptions): refuse instead.
    if (!hooks_.memoryOk()) return error(503, "brak pamięci - spróbuj za chwilę");
    if (!strcmp(path, "/api/state")) return state();
    if (post && !strcmp(path, "/api/pay")) return pay(body);
    if (post && !strcmp(path, "/api/assign")) return assign(body);
    if (post && !strcmp(path, "/api/refuel")) return refuel(body);
    if (post && !strcmp(path, "/api/share")) return share(body);
    if (post && !strcmp(path, "/api/unrefuel")) return unrefuel(body);
    if (post && !strcmp(path, "/api/register")) return reg(body);
    if (post && !strcmp(path, "/api/forget")) return forget(body);
    return error(404, "nieznane zapytanie");
  }

 private:
  FuelApp& app_;
  TripStore& store_;
  WebHooks& hooks_;

  static WebResp error(int status, const char* msg) {
    WebResp r;
    r.status = status;
    Json j;
    j.open('{').key("ok").boolean(false).key("error").str(msg).close('}');
    r.body = j.s;
    return r;
  }
  static WebResp ok() {
    WebResp r;
    r.body = "{\"ok\":true}";
    return r;
  }

  bool append(uint8_t type, const Record& filled) {
    Record r = filled;
    r.type = type;
    sealRecord(r);
    return store_.append(r);
  }

  WebResp state() {
    std::string enroll = hooks_.enrollStatus();   // first: a finished enrollment adds a person
    std::unique_ptr<Ledger> L(new Ledger());   // ~2 KB: off the task stack; freed even on bad_alloc
    Segment live;
    bool hasLive = app_.trips.liveSegment(live);
    L->build(store_, hasLive ? &live : nullptr);
    const CarState& st = app_.car.st;
    Json j;
    j.s.reserve(2048);
    j.open('{');
    j.key("ok").boolean(true);
    j.key("tripOpen").boolean(hasLive);
    j.key("tank").num(L->effTank(app_.trips.tank()));   // the tank being burnt now
    j.key("present").num(app_.presentMask());
    j.key("scanning").boolean(hooks_.scanning());
    j.key("scanningForS").num(hooks_.scanningForS());
    j.key("car").open('{');
    j.key("terminal").num(st.terminalValid ? st.terminal : -1);
    j.key("running").boolean(st.running);
    j.key("odo").num(st.kombiValid ? st.odoRaw : -1);
    j.key("tankL").num(st.kombiValid ? st.tankL : -1);
    j.key("rangeKm").num(st.kombiValid ? st.rangeKm : -1);
    j.close('}');
    if (hasLive) segJson(j.key("live"), live, *L);

    j.key("people").open('[');
    for (int i = 0; i < kMaxPeople; i++) {
      if (!app_.people.used(i)) continue;
      j.open('{');
      j.key("id").num(i).key("name").str(app_.people.slot[i].name);
      j.key("retired").boolean(app_.people.retired(i));
      j.key("present").boolean(app_.presentMask() >> i & 1);
      j.key("paid").num(L->paidCents[i]).key("owed").num(L->owedCents[i]).key("balance").num(L->balanceCents(i));
      j.close('}');
    }
    j.close(']');
    j.key("unknownCents").num(L->unknownCents);
    j.key("unsplitCents").num(L->unsplitCents);

    j.key("tanks").open('[');
    for (uint32_t k = 0; k < L->tanks.size(); k++) {
      const TankUse& t = L->tanks[k];
      j.open('{');
      j.key("k").num(k).key("refuel").boolean(t.refuel).key("deleted").boolean(t.deleted);
      if (t.refuel) {
        j.key("manual").boolean(t.ref.manual).key("odo").num(t.ref.odo);
        j.key("fromL").num(t.ref.fromL).key("toL").num(t.ref.toL);
      }
      j.key("segments").num(t.segments).key("fuelUl").num(t.total()).key("unknownUl").num(t.unknown);
      j.key("use").open('[');
      for (int i = 0; i < kMaxPeople; i++)
        if (t.person[i]) j.open('{').key("id").num(i).key("ul").num(t.person[i]).close('}');
      j.close(']');
      j.key("share").num(t.share);
      j.key("paid").boolean(t.paid);
      if (t.paid) {
        j.key("amount").num(t.pay.amountCents).key("by").num(t.pay.paidBy < kMaxPeople ? t.pay.paidBy : -1);
        int64_t owed[kMaxPeople], unk, uns;
        L->split(k, owed, unk, uns);
        j.key("split").open('[');
        for (int i = 0; i < kMaxPeople; i++)
          if (owed[i]) j.open('{').key("id").num(i).key("cents").num(owed[i]).close('}');
        j.close(']');
        j.key("splitUnknown").num(unk).key("unsplit").num(uns);
      }
      j.close('}');
    }
    j.close(']');

    j.key("unknownTotal").num(L->unknownTotal);
    // segments for the timeline, newest first: the recent ones + older ones still "Unknown"
    j.key("segs").open('[');
    for (int i = L->recentN - 1; i >= 0; i--) segJson(j, L->recent[i], *L);
    uint32_t oldest = L->recentN ? L->recent[0].seq : UINT32_MAX;
    for (int i = L->unknownN - 1; i >= 0; i--)
      if (L->unknownSegs[i].seq < oldest) segJson(j, L->unknownSegs[i], *L);
    j.close(']');
    j.key("enroll").insert(enroll);
    j.close('}');
    WebResp r;
    r.body = j.s;
    return r;
  }

  // tank = the tank the segment counts to (deleted refuels merged), km = 0 if unknown
  static void segJson(Json& j, const Segment& s, const Ledger& L) {
    j.open('{');
    j.key("seq").num(s.seq).key("trip").num(s.trip).key("tank").num(L.effTank(s.tank)).key("people").num(s.people);
    j.key("ul").num(s.fuelUl).key("km").num(s.odoEnd >= s.odoStart && s.odoStart ? s.odoEnd - s.odoStart : 0);
    j.key("odo").num(s.odoStart).key("min").num((s.durationS + 30) / 60).key("open").boolean(!s.endReason);
    j.close('}');
  }

  WebResp pay(const char* body) {
    std::string tank, amount, by;
    uint32_t k, cents, who;
    if (!formValue(body, "tank", tank) || !parseUint(tank, k) || k == 0 || k > app_.trips.tank())
      return error(400, "nieznane tankowanie");
    if (!formValue(body, "amount", amount) || !parseCents(amount.c_str(), cents))
      return error(400, "kwota, np. 251,37");
    if (!formValue(body, "by", by) || !parseUint(by, who) || !app_.people.active((int)who)) {
      if (cents) return error(400, "kto płacił?");
      who = kNobody;
    }
    Record r = makeRecord(REC_PAYMENT);
    r.u.pay.tank = k;
    r.u.pay.amountCents = cents;
    r.u.pay.paidBy = (uint8_t)who;
    return append(REC_PAYMENT, r) ? ok() : error(500, "błąd zapisu");
  }

  WebResp assign(const char* body) {
    std::string seq, people;
    uint32_t sq, mask;
    if (!formValue(body, "seq", seq) || !parseUint(seq, sq) || sq == 0) return error(400, "nieznany odcinek");
    if (!formValue(body, "people", people) || !parseUint(people, mask)) return error(400, "kto jechał?");
    for (int i = 0; i < kMaxPeople; i++)
      if ((mask >> i & 1) && !app_.people.active(i)) return error(400, "nieznana osoba");
    Record r = makeRecord(REC_ASSIGN);
    r.u.asg.seq = sq;
    r.u.asg.people = mask;
    return append(REC_ASSIGN, r) ? ok() : error(500, "błąd zapisu");
  }

  WebResp unrefuel(const char* body) {
    std::string tank, del;
    uint32_t k, d;
    if (!formValue(body, "tank", tank) || !parseUint(tank, k) || k == 0 || k > app_.trips.tank())
      return error(400, "nieznane tankowanie");
    if (!formValue(body, "deleted", del) || !parseUint(del, d) || d > 1) return error(400, "usunąć czy przywrócić?");
    Record r = makeRecord(REC_UNREFUEL);
    r.u.unref.tank = k;
    r.u.unref.deleted = (uint8_t)d;
    return append(REC_UNREFUEL, r) ? ok() : error(500, "błąd zapisu");
  }

  WebResp refuel(const char* body) {
    std::string amount, by;
    uint32_t cents = 0, who = kNobody;
    if (formValue(body, "amount", amount) && !amount.empty()) {     // optional payment with it
      if (!parseCents(amount.c_str(), cents)) return error(400, "kwota, np. 251,37");
      if (cents && (!formValue(body, "by", by) || !parseUint(by, who) || !app_.people.active((int)who)))
        return error(400, "kto płacił?");
    }
    if (!app_.trips.manualRefuel()) return error(409, "silnik pracuje - najpierw go wyłącz");
    if (!cents) return ok();
    Record r = makeRecord(REC_PAYMENT);
    r.u.pay.tank = app_.trips.tank();
    r.u.pay.amountCents = cents;
    r.u.pay.paidBy = (uint8_t)who;
    return append(REC_PAYMENT, r) ? ok() : error(500, "błąd zapisu");
  }

  WebResp share(const char* body) {
    std::string tank, people;
    uint32_t k, mask;
    if (!formValue(body, "tank", tank) || !parseUint(tank, k) || k == 0 || k > app_.trips.tank())
      return error(400, "nieznane tankowanie");
    if (!formValue(body, "people", people) || !parseUint(people, mask)) return error(400, "między kogo?");
    for (int i = 0; i < kMaxPeople; i++)
      if ((mask >> i & 1) && !app_.people.used(i)) return error(400, "nieznana osoba");
    Record r = makeRecord(REC_SHARE);
    r.u.shr.tank = k;
    r.u.shr.people = mask;
    return append(REC_SHARE, r) ? ok() : error(500, "błąd zapisu");
  }

  WebResp reg(const char* body) {
    std::string name;
    if (!formValue(body, "name", name)) return error(400, "imię?");
    while (!name.empty() && name.back() == ' ') name.pop_back();
    while (!name.empty() && name.front() == ' ') name.erase(0, 1);
    if (name.empty() || name.size() > 31) return error(400, "imię: 1-31 znaków");
    for (int i = 0; i < kMaxPeople; i++)
      if (app_.people.active(i) && name == app_.people.slot[i].name) return error(409, "to imię jest już zajęte");
    int id = app_.people.firstFree();
    if (id < 0) return error(409, "brak wolnych miejsc (max 32 osoby)");
    if (!hooks_.startEnroll(id, name.c_str())) return error(503, "Bluetooth zajęty - spróbuj za chwilę");
    return ok();
  }

  WebResp forget(const char* body) {
    std::string ids;
    uint32_t id;
    if (!formValue(body, "id", ids) || !parseUint(ids, id) || !app_.people.active((int)id))
      return error(400, "nieznana osoba");
    app_.people.retire((int)id);
    return hooks_.savePeople() ? ok() : error(500, "błąd zapisu");
  }
};
