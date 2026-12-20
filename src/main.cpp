// Fuel splitter - firmware.
// env:car    -> frames come from K-CAN via TWAI + TJA1055T; BLE scans for registered phones
//               while the key is in (or a trip is open).
// env:replay -> lines come over USB serial from tools/replay.py (candump log), no car needed:
//               "(t) can0 ID#DATA" frame, "(t) presence MASK" / "(t) ble ADDR RSSI" stand-ins
//               for who is in the car. replay.py appends " *XXXX" (low 16 bits of CRC-32 of
//               the line): bytes lost on the UART (flash writes stall its ISR) drop the line
//               instead of garbling a timestamp; re-delivered (duplicate) lines are dropped by
//               their timestamp. Live BLE scanning is off unless "!scan on".
//
// Serial commands (both envs, one per line):
//   !pair [id] [name]   enrollment: advertise as a BLE keyboard "FuelSplit" for 120 s; pair the
//                       phone in its Bluetooth settings, its IRK is stored, then "forget" it there
//   !people             registered phones            !forget ID   remove one
//   !person ID IRK NAME register by IRK (RAM only, for replay tests)
//   !name ADDR          ask a phone for its name (Classic BT)   !poll log|quiet  print poll results
//   !trace [S] [all]    list all advertisers heard for S s (scan on); all = log every advert
//   !bonds [RPA]        stored BLE bonds (raw IRKs)  !adopt ID RPA NAME  person from a stored bond
//   !scan on|off        live BLE scanning (replay)   !dump        stored trips
//   !wipe               delete stored trips          !stats       link / timing stats
#include <Arduino.h>
#include <BLE.h>
#include <LittleFS.h>
#include <cstdarg>
#include "app.h"
#include "esp_timer.h"
#include "esp_gap_ble_api.h"
#include "esp_gap_bt_api.h"
#include "tripstore_file.h"

void devLog(const char* fmt, ...) {
  char b[200];
  va_list a;
  va_start(a, fmt);
  vsnprintf(b, sizeof b, fmt, a);
  va_end(a);
  Serial.print(b);
}

FileTripStore store("/littlefs");          // LittleFS on the "spiffs" partition
PeopleFile peopleFile("/littlefs");
FuelApp app(store, devLog);

uint32_t slowUpdates = 0, maxUpdateUs = 0;   // app.frame() > 2 ms = flash write stall
uint64_t lastFrameWallUs = 0;                // esp_timer when the last frame was handled

void onFrame(const Frame& f) {
  uint32_t t0 = micros();
  app.frame(f);
  uint32_t dt = micros() - t0;
  if (dt > 2000) slowUpdates++;
  if (dt > maxUpdateUs) maxUpdateUs = dt;
  lastFrameWallUs = esp_timer_get_time();
}

// Clock for live BLE sightings in the frames' time base: in the car frames carry esp_timer
// time; in replay the log clock, extrapolated in real time since the last frame.
uint64_t clockNow() {
#ifdef REPLAY
  if (!lastFrameWallUs) return esp_timer_get_time();
  return app.now() + (esp_timer_get_time() - lastFrameWallUs);
#else
  return esp_timer_get_time();
#endif
}

// ---------------- BLE: scanning ----------------
struct Adv { uint8_t addr[6]; int8_t rssi; };
QueueHandle_t advQ;
bool bleOk = false, scanning = false;
uint32_t scanStartMs = 0, advDropped = 0, advSeen = 0;
#ifdef REPLAY
bool liveScan = false;
#else
bool liveScan = true;
#endif

void onAdvert(const BLEAdvertisedDevice& dev) {      // BT task: copy and queue only
  Adv a;
  BTAddress addr = dev.getAddress();                 // keep it alive: data() points into it
  for (int i = 0; i < 6; i++) a.addr[i] = addr.data()[5 - i];   // LSB-first -> MSB-first
  a.rssi = dev.getRSSI();
  if (xQueueSend(advQ, &a, 0) != pdTRUE) advDropped++;
}

void scanSet(bool on) {
  if (!bleOk || on == scanning) return;
  BLEScan scan = BLE.getScan();
  if (on) {
    scan.clearResults();
    scanning = (bool)scan.start(0);
    scanStartMs = millis();
  } else {
    scan.stop();
    scanning = false;
  }
}

// ---------------- BLE: enrollment (phone pairs with a "keyboard", we keep its IRK) ----------------
// Phones only pair with useful devices from their Bluetooth settings; a HID keyboard is one that
// Android and iOS both accept without an app. Pairing hands over the phone's IRK (identity key),
// which resolves its rotating private addresses later. The bond itself is deleted right away.
static const uint8_t kReportMap[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01,   // Generic Desktop, Keyboard, report 1
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
    0xC0};

bool enrollReady = false;
int enrollId = -1;
char enrollName[32];
uint32_t enrollUntilMs = 0;
BLEServer server;
volatile bool authEvent = false, authOk = false;
volatile uint16_t authHandle = 0;
BTAddress authAddr, authIdAddr;

void enrollSetup() {
  BLESecurity sec = BLE.getSecurity();
  sec.setAuthenticationMode(true, false, true);              // bonding, no MITM, LE Secure Conn.
  sec.setIOCapability(BLEIOCapability::NoInputNoOutput);     // "Just Works"
  sec.setInitiatorKeys(BLESecurity::KeyDist::EncKey | BLESecurity::KeyDist::IdKey);
  sec.setResponderKeys(BLESecurity::KeyDist::EncKey | BLESecurity::KeyDist::IdKey);
  sec.onAuthenticationComplete([](const BLEConnInfo& conn, bool success) {
    authAddr = conn.getAddress();
    authIdAddr = conn.getIdAddress();
    authHandle = conn.getHandle();
    authOk = success;
    authEvent = true;
  });
  server = BLE.createServer();
  server.onConnect([](BLEServer&, const BLEConnInfo& c) {
    devLog("# enroll: phone connected %s\n", c.getAddress().toString().c_str());
  });
  BLEHIDDevice hid(server);
  hid.manufacturer("kcan_app");
  hid.pnp(0x02, 0x05AC, 0x820A, 0x0210);
  hid.hidInfo(0x00, 0x01);
  hid.reportMap(kReportMap, sizeof(kReportMap));
  hid.inputReport(1);
  server.start();
  enrollReady = true;
}

void enrollStart(int id, const char* name) {
  if (!bleOk) { devLog("# enroll: BLE not running\n"); return; }
  if (id < 0) id = app.people.firstFree();
  if (id < 0 || id >= kMaxPeople) { devLog("# enroll: no free slot\n"); return; }
  scanSet(false);
  if (!enrollReady) enrollSetup();
  enrollId = id;
  snprintf(enrollName, sizeof enrollName, "%s", name && *name ? name : "phone");
  BLEAdvertising adv = BLE.getAdvertising();
  adv.setAppearance(BLE_APPEARANCE_HID_KEYBOARD);
  adv.addServiceUUID(BLEUUID((uint16_t)0x1812));
  adv.setName("FuelSplit");
  adv.setScanResponse(true);
  adv.start();
  enrollUntilMs = millis() + 120000;
  devLog("# enroll: person %d '%s' - pair \"FuelSplit\" in the phone's Bluetooth settings (120 s)\n",
         enrollId, enrollName);
}

void enrollStop(const char* why) {
  BLE.getAdvertising().stop();
  devLog("# enroll: stopped (%s)\n", why);
  enrollId = -1;
}

static void addrMsb(const BTAddress& a, uint8_t out[6]) {
  for (int i = 0; i < 6; i++) out[i] = a.data()[5 - i];
}

// IRK of a bonded phone, read from Bluedroid's bond list directly: BLE.getPeerIRK() compares
// addresses including their type and builds bonded ones as Public, so a phone with a random
// address never matches (Arduino-ESP32 4.0). Picks the bond whose IRK resolves conn (MSB-first
// RPA), trying both byte orders; else the only bond with an IRK, unverified.
struct BondIrk { esp_bd_addr_t bdAddr; uint8_t irk[16]; uint8_t idAddr[6]; uint8_t idType; const char* how; };

bool findBondIrk(const uint8_t conn[6], BondIrk& out, bool print) {
  int num = esp_ble_get_bond_device_num();
  if (num <= 0) { if (print) devLog("# no bonds stored\n"); return false; }
  esp_ble_bond_dev_t* list = new esp_ble_bond_dev_t[num];
  bool found = false;
  int withIrk = 0;
  if (esp_ble_get_bond_device_list(&num, list) == ESP_OK) {
    for (int i = 0; i < num && !found; i++) {
      const esp_ble_bond_dev_t& d = list[i];
      bool hasPid = d.bond_key.key_mask & ESP_LE_KEY_PID;
      uint8_t raw[16], rev[16];
      memcpy(raw, d.bond_key.pid_key.irk, 16);
      for (int k = 0; k < 16; k++) rev[k] = raw[15 - k];
      if (print) {
        char h[33];
        for (int k = 0; k < 16; k++) snprintf(h + 2 * k, 3, "%02x", raw[k]);
        devLog("BOND %d addr %02x:%02x:%02x:%02x:%02x:%02x keys 0x%02x irk(raw) %s id %02x:%02x:%02x:%02x:%02x:%02x type %d\n",
               i, d.bd_addr[0], d.bd_addr[1], d.bd_addr[2], d.bd_addr[3], d.bd_addr[4], d.bd_addr[5],
               d.bond_key.key_mask, hasPid ? h : "-", d.bond_key.pid_key.static_addr[0],
               d.bond_key.pid_key.static_addr[1], d.bond_key.pid_key.static_addr[2],
               d.bond_key.pid_key.static_addr[3], d.bond_key.pid_key.static_addr[4],
               d.bond_key.pid_key.static_addr[5], d.bond_key.pid_key.addr_type);
      }
      if (!hasPid) continue;
      withIrk++;
      const char* how = nullptr;
      if (conn && rpaMatches(rev, conn)) { memcpy(out.irk, rev, 16); how = "verified, Bluedroid stores LSB-first"; }
      else if (conn && rpaMatches(raw, conn)) { memcpy(out.irk, raw, 16); how = "verified, Bluedroid stores MSB-first"; }
      else if (!found) { memcpy(out.irk, rev, 16); how = nullptr; }
      memcpy(out.bdAddr, d.bd_addr, 6);
      memcpy(out.idAddr, d.bond_key.pid_key.static_addr, 6);
      out.idType = d.bond_key.pid_key.addr_type & 1;
      if (how) { out.how = how; found = true; }
    }
  }
  delete[] list;
  if (!found && withIrk == 1) {
    out.how = conn && isRpa(conn) ? "MISMATCH - IRK does not resolve the connection address"
                                  : "UNVERIFIED (no RPA to check), assumed LSB-first";
    return true;
  }
  return found;
}

// Register person id from a stored bond; conn = an RPA the phone used (MSB-first) or nullptr.
bool enrollFromBond(int id, const char* name, const uint8_t conn[6]) {
  BondIrk b;
  if (!findBondIrk(conn, b, false)) { devLog("# enroll: no bond with an IRK found\n"); return false; }
  app.people.add(id, b.irk, name, b.idAddr, b.idType);
  bool saved = peopleFile.save(app.people);
  char hex[33];
  for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", b.irk[i]);
  devLog("ENROLLED person %d '%s' irk=%s: %s%s\n", id, name, hex, b.how, saved ? "" : " (NOT SAVED)");
  esp_ble_remove_bond_device(b.bdAddr);
  devLog("# enroll: bond deleted - now remove \"FuelSplit\" from the phone's Bluetooth devices\n");
  return true;
}

void enrollFinish() {
  authEvent = false;
  if (!authOk) { devLog("# enroll: pairing failed - try again\n"); return; }
  if (enrollId < 0) { devLog("# enroll: pairing outside enrollment ignored\n"); return; }
  uint8_t conn[6];
  addrMsb(authAddr, conn);
  devLog("# enroll: paired with %s\n", authAddr.toString().c_str());
  bool ok = enrollFromBond(enrollId, enrollName, conn);
  server.disconnect(authHandle);
  if (ok) enrollStop("done");
}

// ---------------- Classic BT: ask a phone for its name (it answers while Bluetooth is on) ----------------
volatile bool nameEvt = false;
volatile uint8_t nameStat = 0;
uint8_t nameBda[6];
char nameStr[64];
uint32_t nameStartMs = 0;
bool nameBusy = false;
int pollPerson = -1;                  // person asked by the poller (-1 = manual !name)
bool pollLog = false;                 // "!poll log": print every poll result
uint32_t pollAsked[kMaxPeople], pollAnswered[kMaxPeople], lastAnswerMs[kMaxPeople];

void gapBtCb(esp_bt_gap_cb_event_t ev, esp_bt_gap_cb_param_t* p) {   // BT task
  if (ev != ESP_BT_GAP_READ_REMOTE_NAME_EVT) return;
  nameStat = p->read_rmt_name.stat;
  memcpy(nameBda, p->read_rmt_name.bda, 6);
  snprintf(nameStr, sizeof nameStr, "%s", (const char*)p->read_rmt_name.rmt_name);
  nameEvt = true;
}

bool nameRequest(const uint8_t addr[6]) {           // MSB-first
  if (nameBusy) return false;
  esp_bd_addr_t bda;
  memcpy(bda, addr, 6);
  nameBusy = esp_bt_gap_read_remote_name(bda) == ESP_OK;
  nameStartMs = millis();
  return nameBusy;
}

void bleBegin() {
  advQ = xQueueCreate(64, sizeof(Adv));
  BTStatus st = BLE.begin("FuelSplit");
  if (!st) { devLog("# ERROR: BLE init failed\n"); return; }
  BLEScan scan = BLE.getScan();
  scan.setActiveScan(false);                // passive: phones never notice us
  scan.setInterval(100);
  scan.setWindow(90);
  scan.setFilterDuplicates(false);          // every advert counts as a sighting
  scan.onResult(onAdvert);
  esp_bt_gap_register_callback(gapBtCb);
  esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);   // classic: invisible
  bleOk = true;
}

// "!trace S": list every advertiser heard for S seconds (diagnostics: is a phone advertising?).
struct Heard { uint8_t addr[6]; uint16_t n; int8_t best; int8_t person; };
Heard heard[64];
int heardN = 0;
uint32_t traceUntilMs = 0;
bool tracing = false, traceAll = false;

void traceAdv(const Adv& a, int person) {
  if (person >= 0 || traceAll)
    devLog("SEEN %7.1fs person %d %02x:%02x:%02x:%02x:%02x:%02x %d dBm\n", esp_timer_get_time() / 1e6, person,
           a.addr[0], a.addr[1], a.addr[2], a.addr[3], a.addr[4], a.addr[5], a.rssi);
  for (int i = 0; i < heardN; i++)
    if (!memcmp(heard[i].addr, a.addr, 6)) {
      heard[i].n++;
      if (a.rssi > heard[i].best) heard[i].best = a.rssi;
      return;
    }
  if (heardN < 64) heard[heardN++] = {{a.addr[0], a.addr[1], a.addr[2], a.addr[3], a.addr[4], a.addr[5]}, 1, a.rssi, (int8_t)person};
}

void traceReport() {
  tracing = false;
  for (int i = 0; i < heardN; i++) {
    const Heard& h = heard[i];
    const char* kind = (h.addr[0] >> 6) == 1 ? "RPA" : (h.addr[0] >> 6) == 3 ? "static" : (h.addr[0] >> 6) == 0 ? "non-resolv" : "public?";
    devLog("HEARD %02x:%02x:%02x:%02x:%02x:%02x %-10s n=%3u best %4d dBm%s\n", h.addr[0], h.addr[1], h.addr[2],
           h.addr[3], h.addr[4], h.addr[5], kind, h.n, h.best,
           h.person >= 0 ? (String(" -> person ") + h.person).c_str() : "");
  }
  devLog("# trace end: %d advertisers\n", heardN);
}

void blePoll() {
  if (!bleOk) return;
  Adv a;
  while (xQueueReceive(advQ, &a, 0) == pdTRUE) {
    advSeen++;
    app.ble(a.addr, a.rssi, clockNow());
    if (tracing) traceAdv(a, app.people.resolve(a.addr));
  }
  if (tracing && (int32_t)(millis() - traceUntilMs) > 0) traceReport();
  if (authEvent) enrollFinish();
  bool timedOut = nameBusy && millis() - nameStartMs > 12000;   // callback lost: count as a miss
  if (nameEvt || timedOut) {
    bool ok = nameEvt && nameStat == ESP_BT_STATUS_SUCCESS;
    nameEvt = false;
    nameBusy = false;
    if (pollPerson >= 0) {
      int i = pollPerson;
      pollPerson = -1;
      if (ok) { pollAnswered[i]++; lastAnswerMs[i] = millis(); }
      app.pollResult(i, ok, clockNow());
      if (pollLog)
        devLog("POLL person %d %s in %lu ms\n", i, ok ? "answered" : "no answer", (unsigned long)(millis() - nameStartMs));
    } else devLog("NAME %02x:%02x:%02x:%02x:%02x:%02x %s in %lu ms '%s'\n", nameBda[0], nameBda[1], nameBda[2],
           nameBda[3], nameBda[4], nameBda[5], nameStat == ESP_BT_STATUS_SUCCESS ? "answered" : "no answer",
           (unsigned long)(millis() - nameStartMs), nameStat == ESP_BT_STATUS_SUCCESS ? nameStr : "");
  }
  if (enrollId >= 0) {
    if ((int32_t)(millis() - enrollUntilMs) > 0) enrollStop("timeout");
    return;                                 // no scanning while enrolling
  }
#ifdef REPLAY
  bool want = liveScan;
#else
  bool want = liveScan && app.scanWanted();
#endif
  if (scanning && millis() - scanStartMs > 60000) scanSet(false);   // restart: keeps result list short
  scanSet(want);
  if (want && !nameBusy) {                  // ask the next due phone for its name (Classic BT)
    int i = app.pollNext(clockNow());
    if (i >= 0 && nameRequest(app.people.slot[i].idAddr)) { pollPerson = i; pollAsked[i]++; }
  }
  static uint32_t lastUpd = 0;
  if (liveScan && millis() - lastUpd > 1000) {   // time out absent phones even without frames
    lastUpd = millis();
    app.presence.update(clockNow());
  }
}

void listPeople() {
  for (int i = 0; i < kMaxPeople; i++) {
    if (!app.people.used(i)) continue;
    char hex[33];
    for (int k = 0; k < 16; k++) snprintf(hex + 2 * k, 3, "%02x", app.people.slot[i].irk[k]);
    const uint8_t* id = app.people.slot[i].idAddr;
    devLog("PERSON %d %s %s id %02x:%02x:%02x:%02x:%02x:%02x%s, polls %lu answered %lu%s\n", i, hex,
           app.people.slot[i].name, id[0], id[1], id[2], id[3], id[4], id[5],
           PhonePoller::pollable(app.people, i) ? "" : " (not pollable)", (unsigned long)pollAsked[i],
           (unsigned long)pollAnswered[i], (app.presence.mask() >> i & 1) ? " (present)" : "");
  }
  devLog("# %d registered, present 0x%lx, adverts %lu (queue full %lu), scanning %d\n",
         app.people.count(), (unsigned long)app.presence.mask(), (unsigned long)advSeen,
         (unsigned long)advDropped, scanning);
}

// ---------------- stored trips ----------------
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

// ---------------- serial lines (replay data + commands) ----------------
struct LinkStats {
  uint32_t lines, frames, presence, ble, bad, crcFail, backwards;
  volatile uint32_t fifoOvf, bufFull, otherErr;
  uint64_t lastT;
} rs;

void onRxError(hardwareSerial_error_t e) {
  if (e == UART_FIFO_OVF_ERROR) rs.fifoOvf++;           // ISR too late (e.g. flash write)
  else if (e == UART_BUFFER_FULL_ERROR) rs.bufFull++;   // loop() too slow
  else rs.otherErr++;
}

void printStats() {
  devLog("# stats lines=%lu frames=%lu presence=%lu ble=%lu bad=%lu crcFail=%lu backwards=%lu "
         "fifoOvf=%lu bufFull=%lu otherErr=%lu slowUpdates=%lu maxUpdate=%lu us\n",
         (unsigned long)rs.lines, (unsigned long)rs.frames, (unsigned long)rs.presence,
         (unsigned long)rs.ble, (unsigned long)rs.bad, (unsigned long)rs.crcFail,
         (unsigned long)rs.backwards, (unsigned long)rs.fifoOvf, (unsigned long)rs.bufFull,
         (unsigned long)rs.otherErr, (unsigned long)slowUpdates, (unsigned long)maxUpdateUs);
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

// Replayed data lines must be monotonic: after a UART FIFO overflow the ESP32 can deliver the
// last ~128 bytes again (exact duplicates with a valid CRC) - drop anything not newer.
bool newer(uint64_t t) {
  if (t <= rs.lastT) { rs.backwards++; return false; }
  rs.lastT = t;
  return true;
}

void handleCommand(char* s) {
  if (!strcmp(s, "!wipe")) {
    store.wipe();
    app.resetCar();
    app.begin();
    memset((void*)&rs, 0, sizeof rs);
    slowUpdates = maxUpdateUs = 0;
    lastFrameWallUs = 0;
    Serial.println("# store wiped");
  } else if (!strcmp(s, "!dump")) {
    store.forEach(&dumpRecord, nullptr);
    printStats();
    Serial.println("# dump end");
  } else if (!strcmp(s, "!stats")) {
    printStats();
  } else if (!strcmp(s, "!people")) {
    listPeople();
  } else if (!strncmp(s, "!forget ", 8)) {
    app.people.remove(atoi(s + 8));
    peopleFile.save(app.people);
    listPeople();
  } else if (!strncmp(s, "!person ", 8)) {
    int id = parsePersonLine(s, app.people);
    if (id >= 0) devLog("# person %d '%s' registered (RAM only)\n", id, app.people.slot[id].name);
    else devLog("# bad !person line\n");
  } else if (!strncmp(s, "!pair", 5)) {
    char* p = s + 5;
    int id = -1;
    while (*p == ' ') p++;
    if (isdigit((unsigned char)*p)) id = strtol(p, &p, 10);
    while (*p == ' ') p++;
    enrollStart(id, p);
  } else if (!strncmp(s, "!bonds", 6)) {
    uint8_t rpa[6];
    BondIrk b;
    bool haveRpa = parseHex(s + 6 + strspn(s + 6, " "), rpa, 6);
    if (findBondIrk(haveRpa ? rpa : nullptr, b, true) && haveRpa) devLog("# -> %s\n", b.how);
  } else if (!strcmp(s, "!poll log") || !strcmp(s, "!poll quiet")) {
    pollLog = s[6] == 'l';
  } else if (!strncmp(s, "!name ", 6)) {
    uint8_t a[6];
    if (!parseHex(s + 6, a, 6)) devLog("# usage: !name AA:BB:CC:DD:EE:FF\n");
    else if (!nameRequest(a)) devLog("# name request failed (busy?)\n");
  } else if (!strncmp(s, "!adopt ", 7)) {          // !adopt ID RPA NAME: person from a stored bond
    char* p = s + 7;
    int id = strtol(p, &p, 10);
    while (*p == ' ') p++;
    uint8_t rpa[6];
    char addr[18] = {0};
    strncpy(addr, p, 17);
    if (id < 0 || id >= kMaxPeople || !parseHex(addr, rpa, 6)) { devLog("# usage: !adopt ID AA:BB:CC:DD:EE:FF NAME\n"); return; }
    p += strcspn(p, " ");
    while (*p == ' ') p++;
    enrollFromBond(id, *p ? p : "phone", rpa);
  } else if (!strncmp(s, "!trace", 6)) {
    int sec = atoi(s + 6);
    heardN = 0;
    tracing = true;
    traceAll = strstr(s, "all") != nullptr;
    liveScan = true;
    traceUntilMs = millis() + 1000u * (sec > 0 ? sec : 20);
    devLog("# tracing adverts for %d s\n", sec > 0 ? sec : 20);
  } else if (!strcmp(s, "!scan on") || !strcmp(s, "!scan off")) {
    liveScan = s[7] == 'n';
    devLog("# live scan %s\n", liveScan ? "on" : "off");
  } else {
    devLog("# unknown command: %s\n", s);
  }
}

void handleLine(char* s) {
  rs.lines++;
  if (!checkLine(s)) { rs.crcFail++; return; }
  Frame f;
  uint64_t t;
  uint32_t mask;
  uint8_t addr[6];
  int8_t rssi;
  if (parseCandump(s, f)) {
#ifdef REPLAY
    if (!newer(f.t_us)) return;
    rs.frames++;
    onFrame(f);
#endif
  } else if (parsePresence(s, t, mask)) {
    rs.presence++;
    app.presenceLine(mask, t);
  } else if (parseBle(s, t, addr, rssi)) {
#ifdef REPLAY
    if (!newer(t)) return;
    rs.ble++;
    app.ble(addr, rssi, t);
#endif
  } else if (s[0] == '!') {
    handleCommand(s);
  } else if (s[0] && s[0] != '#') {
    rs.bad++;
  }
}

// One line per call; reads the UART in chunks.
bool serialPoll() {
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

// ---------------- K-CAN (car) ----------------
#ifndef REPLAY
#include "driver/twai.h"

constexpr gpio_num_t PIN_TX = GPIO_NUM_17;
constexpr gpio_num_t PIN_RX = GPIO_NUM_16;
constexpr int PIN_STB = 18, PIN_EN = 19, PIN_ERR = 21;

bool canBegin() {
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

bool canPoll() {                         // one frame; false when the queue is empty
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
#endif

// ---------------- main ----------------
void setup() {
#ifdef REPLAY
  Serial.setRxBufferSize(8192);         // must be before begin()
#endif
  Serial.begin(921600);
  Serial.onReceiveError(onRxError);
  delay(200);
#ifdef REPLAY
  Serial.println("# fuel splitter - REPLAY mode, waiting for frames from replay.py");
#else
  Serial.println("# fuel splitter - CAR mode (K-CAN, listen-only)");
#endif
  if (!LittleFS.begin(true)) Serial.println("# ERROR: LittleFS mount failed - trips not stored");
  peopleFile.load(app.people);
  app.begin();                          // recovers a segment checkpointed before a power loss
  bleBegin();
  devLog("# %d phone(s) registered\n", app.people.count());
#ifndef REPLAY
  if (!canBegin()) Serial.println("# ERROR: K-CAN (TWAI) failed to start");
#endif
}

void loop() {
  int budget = 64;                      // handle a batch, then let other tasks run
#ifndef REPLAY
  while (budget-- && canPoll()) {}
  budget = 8;
#endif
  while (budget-- && serialPoll()) {}
  blePoll();
  delay(1);
}
