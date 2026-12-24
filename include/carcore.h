// carcore.h - car-independent core: frame parsing + K-CAN decoding for BMW E87.
// No Arduino dependencies, so the same code runs on the ESP32 and on a PC (host test).
#pragma once
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cctype>

struct Frame {
  uint64_t t_us;     // timestamp in microseconds (log time in replay, esp_timer in the car)
  uint32_t id;
  uint8_t  len;
  uint8_t  data[8];
};

// Parse one candump log line, e.g. "(12.345678) can0 1D0#36390CC1938D3DC0".
// Returns false for comments (# ...), status lines and garbage.
inline bool parseCandump(const char* s, Frame& f) {
  const char* p = strchr(s, '(');
  if (!p) return false;
  char* e;
  unsigned long sec = strtoul(p + 1, &e, 10);
  if (*e != '.') return false;
  unsigned long us = strtoul(e + 1, &e, 10);
  if (*e != ')') return false;
  p = strstr(e, "can0 ");
  if (!p) return false;
  p += 5;
  f.id = strtoul(p, &e, 16);
  if (*e != '#') return false;
  p = e + 1;
  f.len = 0;
  while (f.len < 8 && isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1])) {
    char h[3] = {p[0], p[1], 0};
    f.data[f.len++] = (uint8_t)strtoul(h, nullptr, 16);
    p += 2;
  }
  f.t_us = (uint64_t)sec * 1000000ULL + us;
  return true;
}

// Presence line (synthetic logs / replay only - stands in for the BLE layer until it exists):
// "(12.345678) presence 3" = bitmask of registered people in the car, hex.
inline bool parsePresence(const char* s, uint64_t& t_us, uint32_t& mask) {
  const char* p = strchr(s, '(');
  if (!p) return false;
  char* e;
  unsigned long sec = strtoul(p + 1, &e, 10);
  if (*e != '.') return false;
  unsigned long us = strtoul(e + 1, &e, 10);
  if (*e != ')') return false;
  p = strstr(e, " presence ");
  if (!p) return false;
  mask = (uint32_t)strtoul(p + 10, &e, 16);
  if (e == p + 10) return false;
  t_us = (uint64_t)sec * 1000000ULL + us;
  return true;
}

typedef void (*LogFn)(const char* fmt, ...);

struct CarState {
  // 0x130 terminal status (CAS)
  bool     terminalValid = false;
  uint8_t  terminal = 0;
  // 0x0AA engine
  bool     rpmValid = false;
  float    rpm = 0;
  // 0x1D0 engine data
  int      coolantC = 0;
  bool     fuelInit = false;
  uint16_t fuelLast = 0;
  uint64_t fuelTotalUl = 0;      // accumulated since boot (assumed µl - to be calibrated)
  uint64_t fuelRunStartUl = 0;   // value of fuelTotalUl when the engine last started
  bool     running = false;
  // 0x330 KOMBI
  bool     kombiValid = false;
  uint32_t odoRaw = 0;           // odometer in km (bytes 0-2 LE, matches dashboard)
  uint8_t  tankL = 0;
  uint16_t rangeKm = 0;
  uint8_t  tankAtStop = 0;       // tank level when the engine last stopped (refuel detection)
  bool     tankFromFlash = false;   // tankAtStop comes from before the last power-off (setTankBefore)
  uint64_t kombiFirstT = 0;      // first 0x330 since boot
  uint32_t refuelCount = 0;      // refuels detected since boot
  uint8_t  refuelFromL = 0, refuelToL = 0;   // last refuel
  // housekeeping
  uint64_t lastT = 0;
  uint64_t lastPrintT = 0;
};

class CarDecoder {
 public:
  explicit CarDecoder(LogFn log) : log_(log) {}
  CarState st;

  static const char* terminalName(uint8_t v) {
    switch (v) {
      case 0x00: return "off / key out";
      case 0x40: return "key in";
      case 0x41: return "KL R (radio)";
      case 0x45: return "KL15 ignition";
      case 0x55: return "cranking";
      default:   return "?";
    }
  }

  double fuelLitres() const { return st.fuelTotalUl / 1e6; }

  // Tank level stored before the power went off (0 = unknown). 0x330 comes only every ~10 s, so
  // after a refuel with the power off the first level may arrive with the engine already running:
  // for kBootTankUs after the first 0x330 a jump against this level counts then too.
  static constexpr uint64_t kBootTankUs = 60000000ULL;
  void setTankBefore(uint8_t litres) {
    st.tankAtStop = litres;
    st.tankFromFlash = litres != 0;
  }

  void handle(const Frame& f) {
    if (st.lastT && f.t_us + 1000000ULL < st.lastT) {   // time jumped back >1 s: replay restarted
      st = CarState();
      log_("# time went backwards -> state reset (replay restarted)\n");
    }
    st.lastT = f.t_us;

    switch (f.id) {
      case 0x130:
        if (f.len >= 1) {
          uint8_t v = f.data[0];
          if (!st.terminalValid || v != st.terminal)
            log_("[%7.1fs] terminal %02X -> %02X (%s)\n", f.t_us / 1e6, st.terminal, v, terminalName(v));
          st.terminal = v;
          st.terminalValid = true;
        }
        break;

      case 0x0AA:
        if (f.len >= 6) {
          uint16_t r = f.data[4] | (f.data[5] << 8);
          st.rpmValid = (r != 0xFFFF);
          st.rpm = st.rpmValid ? r / 4.0f : 0;
          updateRunning(f);
        }
        break;

      case 0x1D0:
        if (f.len >= 6) {
          st.coolantC = (int)f.data[0] - 48;
          uint16_t v = f.data[4] | (f.data[5] << 8);
          if (!st.fuelInit) {
            st.fuelLast = v;
            st.fuelInit = true;
          } else {
            uint16_t d = (uint16_t)(v - st.fuelLast);      // modulo 65536 = handles wrap
            if (v == 0 && !st.running) {
              // DME resets the counter ~6 s after engine off: not consumption
            } else if (d < 32768) {
              st.fuelTotalUl += d;
            }
            st.fuelLast = v;
          }
        }
        break;

      case 0x330:
        if (f.len >= 8) {
          st.odoRaw  = f.data[0] | (f.data[1] << 8) | ((uint32_t)f.data[2] << 16);
          st.tankL   = f.data[3];
          st.rangeKm = (f.data[6] | (f.data[7] << 8)) >> 4;
          if (!st.kombiValid) {
            if (!st.tankFromFlash) st.tankAtStop = st.tankL;
            st.kombiFirstT = f.t_us;
          }
          st.kombiValid = true;
          if (f.t_us > st.kombiFirstT + kBootTankUs) st.tankFromFlash = false;
          // Refuel: tank clearly higher than when the engine stopped, engine off (or just booted)
          if ((!st.running || st.tankFromFlash) && st.tankAtStop && st.tankL >= st.tankAtStop + 5) {
            log_("[%7.1fs] REFUEL detected: %u L -> %u L (+%u L)\n", f.t_us / 1e6,
                 st.tankAtStop, st.tankL, st.tankL - st.tankAtStop);
            st.refuelCount++;
            st.refuelFromL = st.tankAtStop;
            st.refuelToL = st.tankL;
            st.tankAtStop = st.tankL;
            st.tankFromFlash = false;
          }
        }
        break;
    }

    if (f.t_us >= st.lastPrintT + 5000000ULL) {   // status every 5 s of log time
      st.lastPrintT = f.t_us;
      printStatus();
    }
  }

  void printStatus() {
    log_("[%7.1fs] term=%02X rpm=%4.0f run=%d coolant=%dC fuel=%.4f L tank=%u L range=%u km odo=%lu\n",
         st.lastT / 1e6, st.terminal, st.rpm, st.running, st.coolantC, fuelLitres(),
         st.tankL, st.rangeKm, (unsigned long)st.odoRaw);
  }

 private:
  LogFn log_;

  void updateRunning(const Frame& f) {
    bool now = st.rpmValid && st.rpm > 300;
    if (now && !st.running) {
      st.fuelRunStartUl = st.fuelTotalUl;
      log_("[%7.1fs] ENGINE STARTED\n", f.t_us / 1e6);
    } else if (!now && st.running) {
      log_("[%7.1fs] ENGINE STOPPED - this run: %.4f L\n", f.t_us / 1e6,
           (st.fuelTotalUl - st.fuelRunStartUl) / 1e6);
      if (st.kombiValid) {               // else keep the level from before the power-off
        st.tankAtStop = st.tankL;
        st.tankFromFlash = false;
      }
    }
    st.running = now;
  }
};
