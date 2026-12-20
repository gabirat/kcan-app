// Fuel splitter - firmware skeleton.
// env:car    -> frames come from K-CAN via TWAI + TJA1055T
// env:replay -> lines come over USB serial from tools/replay.py (candump log), no car needed:
//               "(t) can0 ID#DATA" frame, "(t) presence MASK" stand-in for BLE,
//               "!wipe" delete stored trips, "!dump" print stored records, "!stats" link stats.
//               replay.py appends " *XXXX" (low 16 bits of CRC-32 of the line): bytes lost on the
//               UART (flash writes stall its ISR) drop the line instead of garbling a timestamp;
//               re-delivered (duplicate) lines are dropped by their timestamp.
#include <Arduino.h>
#include <LittleFS.h>
#include <cstdarg>
#include "carcore.h"
#include "trips.h"
#include "tripstore_file.h"

void devLog(const char* fmt, ...) {
  char b[200];
  va_list a;
  va_start(a, fmt);
  vsnprintf(b, sizeof b, fmt, a);
  va_end(a);
  Serial.print(b);
}

CarDecoder car(devLog);
FileTripStore store("/littlefs");          // LittleFS on the "spiffs" partition
TripTracker trips(store, devLog);

uint32_t slowUpdates = 0, maxUpdateUs = 0;   // trips.update() > 2 ms = flash write stall

void onFrame(const Frame& f) {
  car.handle(f);
  uint32_t t0 = micros();
  trips.update(car.st);
  uint32_t dt = micros() - t0;
  if (dt > 2000) slowUpdates++;
  if (dt > maxUpdateUs) maxUpdateUs = dt;
}

// ---------------- Frame sources ----------------
#ifndef REPLAY
#include "driver/twai.h"
#include "esp_timer.h"

constexpr gpio_num_t PIN_TX = GPIO_NUM_17;
constexpr gpio_num_t PIN_RX = GPIO_NUM_16;
constexpr int PIN_STB = 18, PIN_EN = 19, PIN_ERR = 21;

bool sourceBegin() {
  pinMode(PIN_STB, OUTPUT);
  pinMode(PIN_EN, OUTPUT);
  pinMode(PIN_ERR, INPUT);
  digitalWrite(PIN_STB, HIGH);   // TJA1055 normal mode
  digitalWrite(PIN_EN, HIGH);
  delay(10);
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(PIN_TX, PIN_RX, TWAI_MODE_LISTEN_ONLY);
  g.rx_queue_len = 256;
  twai_timing_config_t t = TWAI_TIMING_CONFIG_100KBITS();
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  return twai_driver_install(&g, &t, &f) == ESP_OK && twai_start() == ESP_OK;
}

// Handle one frame; false when the queue is empty.
bool sourcePoll() {
  twai_message_t m;
  if (twai_receive(&m, 0) != ESP_OK) return false;
  Frame f;
  f.t_us = esp_timer_get_time();
  f.id = m.identifier;
  f.len = m.data_length_code > 8 ? 8 : m.data_length_code;
  memcpy(f.data, m.data, 8);
  onFrame(f);
  return true;
}

#else  // REPLAY

// Replay link diagnostics: lost bytes show up as merged / garbled lines.
struct ReplayStats {
  uint32_t lines, frames, presence, bad, crcFail, backwards;
  volatile uint32_t fifoOvf, bufFull, otherErr;
  uint64_t lastT;
} rs;

void onRxError(hardwareSerial_error_t e) {
  if (e == UART_FIFO_OVF_ERROR) rs.fifoOvf++;           // ISR too late (e.g. flash write)
  else if (e == UART_BUFFER_FULL_ERROR) rs.bufFull++;   // loop() too slow
  else rs.otherErr++;
}

void printStats() {
  devLog("# stats lines=%lu frames=%lu presence=%lu bad=%lu crcFail=%lu backwards=%lu fifoOvf=%lu "
         "bufFull=%lu otherErr=%lu slowUpdates=%lu maxUpdate=%lu us\n",
         (unsigned long)rs.lines, (unsigned long)rs.frames, (unsigned long)rs.presence,
         (unsigned long)rs.bad, (unsigned long)rs.crcFail, (unsigned long)rs.backwards, (unsigned long)rs.fifoOvf,
         (unsigned long)rs.bufFull, (unsigned long)rs.otherErr, (unsigned long)slowUpdates,
         (unsigned long)maxUpdateUs);
}

bool sourceBegin() {
  Serial.onReceiveError(onRxError);
  return true;
}

static void dumpRecord(const Record& r, void*) {
  if (r.type == REC_SEGMENT)
    devLog("DUMP segment #%lu trip %lu people=0x%lx tank %lu: %.6f L, odo %lu-%lu, %lu s (%s)\n",
           (unsigned long)r.u.seg.seq, (unsigned long)r.u.seg.trip, (unsigned long)r.u.seg.people,
           (unsigned long)r.u.seg.tank, r.u.seg.fuelUl / 1e6, (unsigned long)r.u.seg.odoStart,
           (unsigned long)r.u.seg.odoEnd, (unsigned long)r.u.seg.durationS, segEndName(r.u.seg.endReason));
  else
    devLog("DUMP refuel tank #%lu: %u -> %u L at %lu km\n", (unsigned long)r.u.ref.tank,
           r.u.ref.fromL, r.u.ref.toL, (unsigned long)r.u.ref.odo);
}

// Strip and verify the " *XXXX" checksum. Required for data lines "(t) ..." - a line cut short
// by lost bytes would lose it; "!commands" typed by hand need none.
bool checkLine(char* s) {
  char* star = strrchr(s, '*');
  if (!star || star == s || star[-1] != ' ') return s[0] != '(';
  char* e;
  unsigned long want = strtoul(star + 1, &e, 16);
  size_t len = star - 1 - s;
  if (e != star + 5 || *e || (crc32(s, len) & 0xFFFF) != want) return false;
  s[len] = 0;
  return true;
}

void handleLine(char* s) {
  Frame f;
  uint64_t t;
  uint32_t mask;
  rs.lines++;
  if (!checkLine(s)) { rs.crcFail++; return; }
  if (parseCandump(s, f)) {
    // After a UART FIFO overflow the ESP32 can deliver the last ~128 bytes again: exact
    // duplicate lines with valid CRC. Logs are monotonic, so drop anything not newer.
    if (f.t_us <= rs.lastT) { rs.backwards++; return; }
    rs.frames++;
    rs.lastT = f.t_us;
    onFrame(f);
  } else if (parsePresence(s, t, mask)) {
    rs.presence++;
    trips.setPresence(mask, t);
  } else if (!strcmp(s, "!wipe")) {
    store.wipe();
    car = CarDecoder(devLog);
    trips.begin();
    memset((void*)&rs, 0, sizeof rs);
    slowUpdates = maxUpdateUs = 0;
    Serial.println("# store wiped");
  } else if (!strcmp(s, "!dump")) {
    store.forEach(&dumpRecord, nullptr);
    printStats();
    Serial.println("# dump end");
  } else if (!strcmp(s, "!stats")) {
    printStats();
  } else if (s[0] && s[0] != '#') {
    rs.bad++;
  }
}

bool sourcePoll() {                    // one line per call; reads the UART in chunks
  static char buf[128];
  static size_t n = 0;
  static uint8_t chunk[512];
  static size_t clen = 0, cpos = 0;
  for (;;) {
    if (cpos >= clen) {
      int avail = Serial.available();
      if (avail <= 0) return false;
      clen = Serial.read(chunk, avail < (int)sizeof chunk ? avail : sizeof chunk);
      cpos = 0;
    }
    while (cpos < clen) {
      char c = chunk[cpos++];
      if (c == '\n') {
        buf[n] = 0;
        bool full = n == sizeof(buf) - 1;
        n = 0;
        if (full) { rs.bad++; return true; }   // overlong line: drop it
        handleLine(buf);
        return true;
      } else if (c != '\r' && n < sizeof(buf) - 1) {
        buf[n++] = c;
      }
    }
  }
}
#endif

// ---------------- main ----------------
void setup() {
#ifdef REPLAY
  Serial.setRxBufferSize(8192);         // must be before begin()
#endif
  Serial.begin(921600);
  delay(200);
#ifdef REPLAY
  Serial.println("# fuel splitter - REPLAY mode, waiting for frames from replay.py");
#else
  Serial.println("# fuel splitter - CAR mode (K-CAN, listen-only)");
#endif
  if (!LittleFS.begin(true)) Serial.println("# ERROR: LittleFS mount failed - trips not stored");
  trips.begin();                        // recovers a segment checkpointed before a power loss
  if (!sourceBegin()) Serial.println("# ERROR: frame source failed to start");
}

void loop() {
  int budget = 64;                      // handle a batch, then let other tasks run
  while (budget-- && sourcePoll()) {}
  delay(1);
}
