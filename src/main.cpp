// Fuel splitter - firmware skeleton.
// env:car    -> frames come from K-CAN via TWAI + TJA1055T
// env:replay -> frames come over USB serial from tools/replay.py (candump log), no car needed
#include <Arduino.h>
#include <cstdarg>
#include "carcore.h"

void devLog(const char* fmt, ...) {
  char b[200];
  va_list a;
  va_start(a, fmt);
  vsnprintf(b, sizeof b, fmt, a);
  va_end(a);
  Serial.print(b);
}

CarDecoder car(devLog);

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

bool sourceNext(Frame& f) {
  twai_message_t m;
  if (twai_receive(&m, 0) != ESP_OK) return false;
  f.t_us = esp_timer_get_time();
  f.id = m.identifier;
  f.len = m.data_length_code > 8 ? 8 : m.data_length_code;
  memcpy(f.data, m.data, 8);
  return true;
}

#else  // REPLAY

bool sourceBegin() { return true; }

bool sourceNext(Frame& f) {
  static char buf[128];
  static size_t n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      buf[n] = 0;
      n = 0;
      if (parseCandump(buf, f)) return true;
    } else if (c != '\r') {
      if (n < sizeof(buf) - 1) buf[n++] = c;
      else n = 0;                       // overlong line: drop it
    }
  }
  return false;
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
  if (!sourceBegin()) Serial.println("# ERROR: frame source failed to start");
}

void loop() {
  Frame f;
  int budget = 64;                      // handle a batch, then let other tasks run
  while (budget-- && sourceNext(f)) car.handle(f);
  delay(1);
}
