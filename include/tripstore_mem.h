// tripstore_mem.h - TripStore in RAM (PC tools and tests).
#pragma once
#include <vector>
#include "trips.h"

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
