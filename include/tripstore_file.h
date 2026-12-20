// tripstore_file.h - TripStore on plain stdio files. Arduino-free:
//   ESP32: LittleFS.begin() mounts the "spiffs" partition at /littlefs, then FileTripStore("/littlefs")
//   PC:    any directory
// trips.bin = append-only log of 48-byte records, open.bin = checkpoint of the open segment.
// A torn append (power loss mid-write) is skipped on read: the reader resynchronises on the
// next valid magic + CRC, so later records stay readable.
#pragma once
#include <cstdio>
#include "trips.h"

class FileTripStore : public TripStore {
 public:
  explicit FileTripStore(const char* dir) {
    ok_ = snprintf(log_, sizeof log_, "%s/trips.bin", dir) < (int)sizeof log_ &&
          snprintf(open_, sizeof open_, "%s/open.bin", dir) < (int)sizeof open_ &&
          snprintf(tmp_, sizeof tmp_, "%s/open.tmp", dir) < (int)sizeof tmp_;
  }
  bool pathOk() const { return ok_; }   // false: dir too long, nothing would be stored

  bool append(const Record& r) override {
    if (!ok_) return false;
    FILE* f = fopen(log_, "ab");
    if (!f) return false;
    bool ok = fwrite(&r, sizeof r, 1, f) == 1;
    return (fclose(f) == 0) && ok;
  }

  void forEach(RecordFn fn, void* ctx) override {
    if (!ok_) return;
    FILE* f = fopen(log_, "rb");
    if (!f) return;
    struct Closer {                    // closes the file even if fn throws (out of memory)
      FILE* f;
      ~Closer() { fclose(f); }
    } closer{f};
    Record r;
    long pos = 0;
    while (fseek(f, pos, SEEK_SET) == 0 && fread(&r, sizeof r, 1, f) == 1) {
      if (recordValid(r)) {
        fn(r, ctx);
        pos += sizeof r;
      } else {
        pos += 1;                      // torn / corrupt record: resync byte by byte
      }
    }
  }

  bool saveOpen(const Record& r) override {
    if (!ok_) return false;
    FILE* f = fopen(tmp_, "wb");
    if (!f) return false;
    bool ok = fwrite(&r, sizeof r, 1, f) == 1;
    ok = (fclose(f) == 0) && ok;
    if (!ok) return false;
    if (rename(tmp_, open_) == 0) return true;   // atomic replace (POSIX, LittleFS)
    remove(open_);                               // platforms where rename won't overwrite
    return rename(tmp_, open_) == 0;
  }

  bool loadOpen(Record& r) override {
    if (!ok_) return false;
    FILE* f = fopen(open_, "rb");
    if (!f) return false;
    bool ok = fread(&r, sizeof r, 1, f) == 1 && recordValid(r);
    fclose(f);
    return ok;
  }

  void clearOpen() override { if (ok_) remove(open_); }

  void wipe() override {
    if (!ok_) return;
    remove(log_);
    remove(open_);
    remove(tmp_);
  }

 private:
  bool ok_ = false;
  char log_[192], open_[192], tmp_[192];
};
