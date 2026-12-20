// K-CAN logger: ESP32 + BSS138 shifter + TJA1055T (normal mode), TWAI listen-only, 100 kbps
// platformio.ini: monitor_speed = 921600, monitor_filters = log2file
// Output: candump log format, e.g.  (12.345678) can0 130#45420FFF
// Starts logging on boot, no keypress needed.
// Any key typed in the serial monitor inserts a marker line:  # MARK <key> t=...
// Every 5 s a status comment line:  # STATUS ...
// Onboard LED (GPIO2) toggles every 50 frames -> blinking = frames arriving.
#include <Arduino.h>
#include "driver/twai.h"
#include "esp_timer.h"

constexpr gpio_num_t PIN_TX = GPIO_NUM_17; // -> TJA1055 TXD (never driven in listen-only)
constexpr gpio_num_t PIN_RX = GPIO_NUM_16; // <- TJA1055 RXD
constexpr int PIN_ERR = 21;                // <- TJA1055 ERR
constexpr int PIN_STB = 18;                // -> TJA1055 STB
constexpr int PIN_EN  = 19;                // -> TJA1055 EN
constexpr int PIN_LED = 2;

uint32_t frames = 0;

void printTime(uint64_t t) {
  Serial.printf("%lu.%06lu", (unsigned long)(t / 1000000), (unsigned long)(t % 1000000));
}

void setup() {
  Serial.setTxBufferSize(16384);   // must be called before begin()
  Serial.begin(921600);
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_ERR, INPUT);
  pinMode(PIN_STB, OUTPUT);
  pinMode(PIN_EN, OUTPUT);
  digitalWrite(PIN_STB, HIGH);     // TJA1055 normal mode (STB=H, EN=H).
  digitalWrite(PIN_EN, HIGH);      // Listen-only transceiver mode never received in the car.
                                   // Still safe: TWAI is in listen-only mode and never drives TX.
  delay(10);

  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(PIN_TX, PIN_RX, TWAI_MODE_LISTEN_ONLY);
  g.rx_queue_len = 512;
  twai_timing_config_t t = TWAI_TIMING_CONFIG_100KBITS();
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();

  delay(200);
  if (twai_driver_install(&g, &t, &f) != ESP_OK || twai_start() != ESP_OK) {
    Serial.println("# ERROR: TWAI start failed");
    while (true) { digitalWrite(PIN_LED, !digitalRead(PIN_LED)); delay(100); }  // fast blink = error
  }
  Serial.println("# K-CAN logger, listen-only, 100 kbps, candump format");
}

void loop() {
  static uint32_t lastStatus = 0;
  twai_message_t m;

  while (twai_receive(&m, 0) == ESP_OK) {
    uint64_t t = esp_timer_get_time();
    char line[64];
    int n = snprintf(line, sizeof line, "(%lu.%06lu) can0 ",
                     (unsigned long)(t / 1000000), (unsigned long)(t % 1000000));
    n += snprintf(line + n, sizeof line - n, m.extd ? "%08lX#" : "%03lX#", (unsigned long)m.identifier);
    if (m.rtr) {
      line[n++] = 'R';
    } else {
      for (int i = 0; i < m.data_length_code && i < 8; i++)
        n += snprintf(line + n, sizeof line - n, "%02X", m.data[i]);
    }
    line[n++] = '\n';
    Serial.write((const uint8_t *)line, n);
    if (++frames % 50 == 0) digitalWrite(PIN_LED, !digitalRead(PIN_LED));
  }

  // Markers typed in the serial monitor
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') continue;
    Serial.print("# MARK ");
    Serial.print(c);
    Serial.print(" t=");
    printTime(esp_timer_get_time());
    Serial.println();
  }

  // Status every 5 s (watch rx_missed: must stay 0)
  if (millis() - lastStatus > 5000) {
    lastStatus = millis();
    twai_status_info_t s;
    twai_get_status_info(&s);
    Serial.print("# STATUS t=");
    printTime(esp_timer_get_time());
    Serial.printf(" frames=%lu REC=%lu busErr=%lu rxMissed=%lu rxOverrun=%lu ERR_pin=%d\n",
                  (unsigned long)frames, (unsigned long)s.rx_error_counter,
                  (unsigned long)s.bus_error_count, (unsigned long)s.rx_missed_count,
                  (unsigned long)s.rx_overrun_count, digitalRead(PIN_ERR));
  }
}
