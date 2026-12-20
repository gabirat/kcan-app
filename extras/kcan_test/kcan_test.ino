// K-CAN bench + car test for ESP32 + BSS138 shifter + TJA1055T
// Arduino-ESP32 core (2.x or 3.x). Serial 115200.
// Commands:  s = self-test (transceiver Normal, TWAI NO_ACK, sends + receives own frames)
//            l = listen-only (transceiver Listen-only, TWAI LISTEN_ONLY, 100 kbps) -> use in car
//            x = stop + put TJA1055 to sleep
#include <Arduino.h>
#include "driver/twai.h"

// ESP32 pins (LV side of the shifter)
constexpr gpio_num_t PIN_TX = GPIO_NUM_17; // -> TJA1055 TXD (pin 2)
constexpr gpio_num_t PIN_RX = GPIO_NUM_16; // <- TJA1055 RXD (pin 3)
constexpr int PIN_ERR = 21;                // <- TJA1055 ERR (pin 4), active LOW
constexpr int PIN_STB = 18;                // -> TJA1055 STB (pin 5), active LOW
constexpr int PIN_EN  = 19;                // -> TJA1055 EN  (pin 6)

enum Mode { OFF, SELFTEST, LISTEN };
Mode mode = OFF;

uint32_t rxCount = 0, txOk = 0, txFail = 0;

// ---- ID table for listen mode ----
struct IdStat { uint32_t id; uint32_t count; uint8_t dlc; uint8_t data[8]; };
IdStat ids[160];
int idCount = 0;

void recordFrame(const twai_message_t &m) {
  for (int i = 0; i < idCount; i++) {
    if (ids[i].id == m.identifier) {
      ids[i].count++; ids[i].dlc = m.data_length_code;
      memcpy(ids[i].data, m.data, 8);
      return;
    }
  }
  if (idCount < (int)(sizeof(ids) / sizeof(ids[0]))) {
    IdStat &s = ids[idCount++];
    s.id = m.identifier; s.count = 1; s.dlc = m.data_length_code;
    memcpy(s.data, m.data, 8);
  }
}

void printTable() {
  // simple insertion sort by ID
  for (int i = 1; i < idCount; i++) {
    IdStat k = ids[i]; int j = i - 1;
    while (j >= 0 && ids[j].id > k.id) { ids[j + 1] = ids[j]; j--; }
    ids[j + 1] = k;
  }
  Serial.println(F("\n---- ID    count  data ----"));
  for (int i = 0; i < idCount; i++) {
    Serial.printf("%03lX %8lu  ", (unsigned long)ids[i].id, (unsigned long)ids[i].count);
    for (int b = 0; b < ids[i].dlc; b++) Serial.printf("%02X ", ids[i].data[b]);
    Serial.println();
  }
}

// ---- transceiver + controller control ----
void setTransceiver(bool stb, bool en) {
  digitalWrite(PIN_STB, stb);
  digitalWrite(PIN_EN, en);
  delay(2);
}

bool startTwai(twai_mode_t m) {
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(PIN_TX, PIN_RX, m);
  g.rx_queue_len = 64;
  twai_timing_config_t t = TWAI_TIMING_CONFIG_100KBITS();
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&g, &t, &f) != ESP_OK) { Serial.println(F("driver install failed")); return false; }
  if (twai_start() != ESP_OK) { Serial.println(F("twai start failed")); return false; }
  return true;
}

void stopAll() {
  if (mode != OFF) { twai_stop(); twai_driver_uninstall(); }
  mode = OFF;
}

void enterSelfTest() {
  stopAll();
  setTransceiver(HIGH, HIGH);                 // Normal mode
  rxCount = txOk = txFail = 0;
  if (startTwai(TWAI_MODE_NO_ACK)) { mode = SELFTEST; Serial.println(F("SELF-TEST started")); }
}

void enterListen() {
  stopAll();
  setTransceiver(HIGH, LOW);                  // Power-on / listen-only mode (TX disabled)
  rxCount = 0; idCount = 0;
  if (startTwai(TWAI_MODE_LISTEN_ONLY)) { mode = LISTEN; Serial.println(F("LISTEN-ONLY started")); }
}

void enterSleep() {
  stopAll();
  setTransceiver(LOW, HIGH);                  // go-to-sleep command
  delay(1);
  setTransceiver(LOW, LOW);                   // sleep
  Serial.println(F("Stopped, TJA1055 sleeping"));
}

void printStatus() {
  twai_status_info_t s;
  const char *st = "OFF";
  if (mode != OFF && twai_get_status_info(&s) == ESP_OK) {
    const char *names[] = {"STOPPED", "RUNNING", "BUS_OFF", "RECOVERING"};
    st = names[s.state];
    Serial.printf("[%s] rx=%lu txOk=%lu txFail=%lu TEC=%lu REC=%lu busErr=%lu rxMissed=%lu ERR_pin=%s\n",
                  st, (unsigned long)rxCount, (unsigned long)txOk, (unsigned long)txFail,
                  (unsigned long)s.tx_error_counter, (unsigned long)s.rx_error_counter,
                  (unsigned long)s.bus_error_count, (unsigned long)s.rx_missed_count,
                  digitalRead(PIN_ERR) ? "HIGH(ok)" : "LOW(fault/flag)");
  } else {
    Serial.printf("[OFF] ERR_pin=%s\n", digitalRead(PIN_ERR) ? "HIGH" : "LOW");
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_STB, OUTPUT);
  pinMode(PIN_EN, OUTPUT);
  pinMode(PIN_ERR, INPUT);
  setTransceiver(HIGH, LOW);                  // safe default: listen-only, never transmits
  delay(500);
  Serial.println(F("\nK-CAN test. s = self-test, l = listen-only, x = sleep"));
}

void loop() {
  static uint32_t lastTx = 0, lastStatus = 0, lastTable = 0;
  static uint8_t counter = 0;

  if (Serial.available()) {
    char c = Serial.read();
    if (c == 's') enterSelfTest();
    else if (c == 'l') enterListen();
    else if (c == 'x') enterSleep();
  }

  // Self-test: send one frame every 250 ms and ask for self-reception
  if (mode == SELFTEST && millis() - lastTx > 250) {
    lastTx = millis();
    twai_message_t m = {};
    m.identifier = 0x123;
    m.data_length_code = 4;
    m.self = 1;                               // receive own frame back via the bus
    m.data[0] = 0xDE; m.data[1] = 0xAD; m.data[2] = 0xBE; m.data[3] = counter++;
    if (twai_transmit(&m, 0) == ESP_OK) txOk++; else txFail++;
  }

  // Drain RX queue
  twai_message_t rx;
  while (mode != OFF && twai_receive(&rx, 0) == ESP_OK) {
    rxCount++;
    if (mode == SELFTEST) {
      Serial.printf("RX %03lX [%d] %02X %02X %02X %02X\n", (unsigned long)rx.identifier,
                    rx.data_length_code, rx.data[0], rx.data[1], rx.data[2], rx.data[3]);
    } else {
      recordFrame(rx);
    }
  }

  if (millis() - lastStatus > 1000) { lastStatus = millis(); printStatus(); }
  if (mode == LISTEN && millis() - lastTable > 3000) { lastTable = millis(); printTable(); }
}
