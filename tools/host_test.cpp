// Run the whole pipeline (FuelApp: decoder, trips, BLE presence) on a log file on the PC.
//   g++ -std=c++17 -O2 -Iinclude tools/host_test.cpp -o host_test && ./host_test logs/session1.log
//
// Options:
//   --store DIR     keep trips in DIR (FileTripStore, same code as on the ESP32); default: in memory
//   --keep          don't wipe DIR first (continue after a simulated power loss)
//   --start-at S    ignore frames before log time S (ESP32 booting mid-drive)
//   --stop-at S     stop at log time S without closing anything (simulated power loss)
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "app.h"
#include "tripstore_file.h"

void hostLog(const char* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  vprintf(fmt, a);
  va_end(a);
}

class MemTripStore : public TripStore {
 public:
  std::vector<Record> log;
  Record open;
  bool hasOpen = false;
  bool append(const Record& r) override { log.push_back(r); return true; }
  void forEach(RecordFn fn, void* ctx) override { for (auto& r : log) fn(r, ctx); }
  bool saveOpen(const Record& r) override { open = r; hasOpen = true; return true; }
  bool loadOpen(Record& r) override { r = open; return hasOpen; }
  void clearOpen() override { hasOpen = false; }
  void wipe() override { log.clear(); hasOpen = false; }
};

struct Totals {
  uint64_t perPerson[64][kMaxPeople] = {};   // [tank][person]
  uint64_t unknown[64] = {};
  uint32_t maxTank = 0;
};

static void addRecord(const Record& r, void* ctx) {
  Totals* t = static_cast<Totals*>(ctx);
  if (r.type != REC_SEGMENT) return;
  uint32_t tank = r.u.seg.tank < 64 ? r.u.seg.tank : 63;
  if (tank > t->maxTank) t->maxTank = tank;
  addShares(r.u.seg, t->perPerson[tank], t->unknown[tank]);
}

int main(int argc, char** argv) {
  const char* path = nullptr;
  const char* dir = nullptr;
  bool keep = false;
  double startAt = -1, stopAt = -1;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "--store" && i + 1 < argc) dir = argv[++i];
    else if (a == "--keep") keep = true;
    else if (a == "--start-at" && i + 1 < argc) startAt = atof(argv[++i]);
    else if (a == "--stop-at" && i + 1 < argc) stopAt = atof(argv[++i]);
    else path = argv[i];
  }
  if (!path) {
    fprintf(stderr, "usage: host_test <candump.log> [--store DIR [--keep]] [--start-at S] [--stop-at S]\n");
    return 1;
  }
  FILE* fp = fopen(path, "rb");
  if (!fp) { perror("open"); return 1; }

  MemTripStore mem;
  FileTripStore* file = dir ? new FileTripStore(dir) : nullptr;
  TripStore& store = file ? static_cast<TripStore&>(*file) : mem;
  if (file && !file->pathOk()) { fprintf(stderr, "store path too long: %s\n", dir); return 1; }
  if (!keep) store.wipe();

  FuelApp app(store, hostLog);
  app.begin();
  CarDecoder& car = app.car;
  TripTracker& trips = app.trips;

  char line[512];
  Frame f;
  uint64_t pt;
  uint32_t mask;
  uint8_t addr[6];
  int8_t rssi;
  long n = 0;
  bool powerLoss = false;
  bool carryPresence = false;           // --start-at: BLE would re-detect who is in the car
  uint32_t carriedMask = 0;
  while (fgets(line, sizeof line, fp)) {
    if (parseCandump(line, f)) {
      if (startAt >= 0 && f.t_us < startAt * 1e6) continue;
      if (stopAt >= 0 && f.t_us >= stopAt * 1e6) { powerLoss = true; break; }
      if (carryPresence) { trips.setPresence(carriedMask, f.t_us); carryPresence = false; }
      app.frame(f);
      n++;
    } else if (parsePresence(line, pt, mask)) {
      if (startAt >= 0 && pt < startAt * 1e6) { carriedMask = mask; carryPresence = true; continue; }
      if (stopAt >= 0 && pt >= stopAt * 1e6) { powerLoss = true; break; }
      app.presenceLine(mask, pt);
    } else if (parseBle(line, pt, addr, rssi)) {
      if (startAt >= 0 && pt < startAt * 1e6) continue;
      if (stopAt >= 0 && pt >= stopAt * 1e6) { powerLoss = true; break; }
      app.ble(addr, rssi, pt);
    } else if (!strncmp(line, "# PERSON ", 9)) {
      int id = parsePersonLine(line, app.people);
      if (id >= 0) printf("registered person %d: %s\n", id, app.people.slot[id].name);
    }
  }
  fclose(fp);
  if (powerLoss) {
    printf("POWER LOSS simulated at %.1f s (trip open: %d)\n", stopAt, trips.tripOpen());
    return 0;
  }
  car.printStatus();
  printf("frames: %ld, fuel total: %.4f L\n", n, car.fuelLitres());
  if (trips.tripOpen()) printf("trip still open at end of log\n");

  Totals tot;
  store.forEach(&addRecord, &tot);
  for (uint32_t k = 0; k <= tot.maxTank; k++) {
    for (int i = 0; i < kMaxPeople; i++)
      if (tot.perPerson[k][i]) printf("SHARE tank %u person %d: %.6f L\n", k, i, tot.perPerson[k][i] / 1e6);
    if (tot.unknown[k]) printf("SHARE tank %u unknown: %.6f L\n", k, tot.unknown[k] / 1e6);
  }
  delete file;
  return 0;
}
