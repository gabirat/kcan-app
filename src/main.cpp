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
//   !api PATH [BODY]    call the web API over serial (GET, or POST with a form body)
//   !wifi               hotspot state + password     !wifi pass NEW  change the password
//   !trace [S] [all]    list all advertisers heard for S s (scan on); all = log every advert
//   !bonds [RPA]        stored BLE bonds (raw IRKs)  !adopt ID RPA NAME  person from a stored bond
//   !scan on|off        live BLE scanning (replay)   !dump        stored trips
//   !log on|off         stream every K-CAN frame as candump (car; tools/car_log.py records it)
//   !wipe               delete stored trips          !stats       link / timing stats
#include <Arduino.h>
#include <BLE.h>
#include <LittleFS.h>
#include <Network.h>
#include "esp_netif.h"
#include "esp_event.h"
#include <cstdarg>
#include "app.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include "esp_timer.h"
#include "esp_gap_ble_api.h"
#include "esp_gap_bt_api.h"
#include "tripstore_file.h"
#include "web_page_gz.h"
#include "webapi.h"

// Failed allocations (diagnostics): recorded by ESP-IDF's hook, printed from the loop.
volatile uint32_t allocFails = 0, allocFailSize = 0, allocFailCaps = 0;
char allocFailTask[16] = "";
void onAllocFail(size_t size, uint32_t caps, const char*) {
  allocFails++;
  allocFailSize = size;
  allocFailCaps = caps;
  const char* t = pcTaskGetName(nullptr);
  strncpy(allocFailTask, t ? t : "?", sizeof allocFailTask - 1);
}

// Usable (byte-addressable) heap. ESP.getFreeHeap() also counts IRAM that only takes 32-bit
// data, ~20 KB that malloc() for strings, packets and buffers can never use.
inline uint32_t heap8() { return heap_caps_get_free_size(MALLOC_CAP_8BIT); }
inline uint32_t block8() { return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); }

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

bool rawLog = false;                         // !log on: candump of every frame over USB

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

bool webClients();
bool webBusy();
bool webActive();
bool scanQuiet = false;                     // scanning with a low duty cycle (phone on the hotspot)

// The scan is started here through ESP-IDF, not BLEScan::start(): the library always disables
// the controller's duplicate filter, so every advert of every device around (hundreds per
// second in a city) became a heap allocation in the Bluetooth task, and when the heap ran low
// under Wi-Fi load the library aborted the device (2x, 2026-12-20). With the filter each address
// is reported once per scan; the scan is restarted every kScanCycleMs, so a phone still gives a
// sighting every few seconds. The library still parses the results and calls onAdvert.
constexpr uint32_t kScanCycleMs = 5000;

void scanSet(bool on) {
  if (!bleOk || on == scanning) return;
  if (on) {
    // Wi-Fi and Bluetooth share one radio: with a phone on the hotspot scan only 10 % of the
    // time (else 50 %), or web pages take tens of seconds to load.
    scanQuiet = webClients();
    esp_ble_scan_params_t p = {};
    p.scan_type = BLE_SCAN_TYPE_PASSIVE;                // phones never notice us
    p.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
    p.scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL;
    p.scan_interval = scanQuiet ? 480 : 160;            // 0.625 ms units: 300 / 100 ms
    p.scan_window = scanQuiet ? 48 : 80;                // 30 / 50 ms
    p.scan_duplicate = BLE_SCAN_DUPLICATE_ENABLE;
    BLE.getScan().clearResults();
    scanning = esp_ble_gap_set_scan_params(&p) == ESP_OK && esp_ble_gap_start_scanning(0) == ESP_OK;
    scanStartMs = millis();
  } else {
    esp_ble_gap_stop_scanning();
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
BLEConnInfo enrollConn;                     // phone connected during enrollment ...
volatile bool enrollConnNew = false;        // ... not asked for security yet
uint32_t enrollConnMs = 0;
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
    enrollConn = c;
    enrollConnMs = millis();
    enrollConnNew = true;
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

// Enrollment state for the web page: waiting -> done / failed (shown for 2 min, then idle).
enum EnrollState { EN_IDLE, EN_WAITING, EN_DONE, EN_FAILED };
EnrollState enrollState = EN_IDLE;
const char* enrollError = "";
uint32_t enrollShownUntilMs = 0;

void enrollResult(EnrollState st, const char* err) {
  enrollState = st;
  enrollError = err;
  enrollShownUntilMs = millis() + 120000;
}

bool enrollStart(int id, const char* name) {
  if (!bleOk) { devLog("# enroll: BLE not running\n"); return false; }
  if (enrollId >= 0) { devLog("# enroll: already running\n"); return false; }
  if (id < 0) id = app.people.firstFree();
  if (id < 0 || id >= kMaxPeople) { devLog("# enroll: no free slot\n"); return false; }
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
  enrollState = EN_WAITING;
  enrollError = "";
  return true;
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
  if (!findBondIrk(conn, b, false)) {
    devLog("# enroll: no bond with an IRK found\n");
    enrollResult(EN_FAILED, "telefon nie przekazał klucza - usuń FuelSplit z Bluetooth i spróbuj ponownie");
    return false;
  }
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
  if (!authOk) { devLog("# enroll: pairing failed - try again\n"); enrollError = "parowanie nieudane - spróbuj ponownie"; return; }
  if (enrollId < 0) { devLog("# enroll: pairing outside enrollment ignored\n"); return; }
  uint8_t conn[6];
  addrMsb(authAddr, conn);
  devLog("# enroll: paired with %s\n", authAddr.toString().c_str());
  bool ok = enrollFromBond(enrollId, enrollName, conn);
  server.disconnect(authHandle);
  if (ok) {
    enrollResult(EN_DONE, "");
    enrollStop("done");
  } else {
    enrollStop("failed");
  }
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
  scan.setFilterDuplicates(false);          // the controller filters (scanSet), the library passes all on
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

uint32_t lowHeapPauses = 0;
bool detecting = false;                     // looking for phones (scan + name requests) ...
uint32_t detectingSinceMs = 0;              // ... since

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
  // Android pairs on its own when it connects to a keyboard; iOS only connects and waits for the
  // peripheral to ask (Security Request) - ask 1 s after the connection if nothing happened.
  if (enrollConnNew && millis() - enrollConnMs > 1000) {
    enrollConnNew = false;
    if (enrollId >= 0 && !enrollConn.isEncrypted()) {
      BTStatus st = BLE.getSecurity().startSecurity(enrollConn);
      devLog("# enroll: asked the phone to pair (%s)\n", st ? "ok" : "failed");
    }
  }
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
    if ((int32_t)(millis() - enrollUntilMs) > 0) {
      enrollResult(EN_FAILED, "czas minął - spróbuj jeszcze raz");
      enrollStop("timeout");
    }
    return;                                 // no scanning while enrolling
  }
#ifdef REPLAY
  bool want = liveScan;
#else
  // also while someone has the web page open: they can see their phone being detected
  bool want = liveScan && (app.scanWanted() || webClients());
#endif
  // The BLE library aborts the whole device if it cannot allocate an advert: pause scanning
  // while the heap is low (a phone on the hotspot takes ~10 KB, more in bursts).
  static bool lowHeap = false;
  uint32_t freeHeap = heap8();
  if (!lowHeap && freeHeap < 10240) { lowHeap = true; lowHeapPauses++; devLog("# low heap (%lu): BLE scan paused\n", (unsigned long)freeHeap); }
  else if (lowHeap && freeHeap > 16384) { lowHeap = false; devLog("# heap ok (%lu): BLE scan resumed\n", (unsigned long)freeHeap); }
  if (lowHeap) want = false;
  if (want && !detecting) detectingSinceMs = millis();
  detecting = want;
  if (scanning && millis() - scanStartMs > kScanCycleMs) scanSet(false);   // new cycle: duplicates reported again
  static uint32_t lastClear = 0;
  if (scanning && millis() - lastClear > 2000) {    // the library keeps every advertiser: free them
    lastClear = millis();
    BLE.getScan().clearResults();
  }
  if (scanning && scanQuiet != webClients()) scanSet(false);   // restart with the other duty cycle
  scanSet(want);
  if (want && !nameBusy && !webBusy()) {    // ask the next due phone for its name (Classic BT)
    int i = app.pollNext(clockNow());
    if (i >= 0 && nameRequest(app.people.slot[i].idAddr)) { pollPerson = i; pollAsked[i]++; }
  }
  static uint32_t lastUpd = 0;
  if (liveScan && millis() - lastUpd > 1000) {   // time out absent phones even without frames
    lastUpd = millis();
    // While the page is in use, Wi-Fi takes the shared radio: name requests to a phone lying next
    // to the ESP32 time out and adverts are missed, and people went absent (2026-12-20). Nobody
    // goes absent then; the absence clock restarts when the page is closed.
    if (lowHeap || webActive()) app.presence.hold(clockNow());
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

// ---------------- Wi-Fi hotspot + web page (captive portal) ----------------
// Open "FuelSplit" (WPA2, password in /littlefs/wifi.txt, generated at first boot, "!wifi" shows
// it); every DNS name points at the ESP32, so phones pop the page up as a captive portal.
// In the car the hotspot runs while the key is in or a trip is open, and 10 min after.
class EspHooks : public WebHooks {
 public:
  bool startEnroll(int id, const char* name) override { return enrollStart(id, name); }
  std::string enrollStatus() override {
    if ((enrollState == EN_DONE || enrollState == EN_FAILED) && (int32_t)(millis() - enrollShownUntilMs) > 0)
      enrollState = EN_IDLE;
    static const char* names[] = {"idle", "waiting", "done", "failed"};
    Json j;
    j.open('{').key("state").str(names[enrollState]).key("name").str(enrollName);
    j.key("left").num(enrollState == EN_WAITING ? ((int32_t)(enrollUntilMs - millis()) + 999) / 1000 : 0);
    j.key("error").str(enrollError).close('}');
    return j.s;
  }
  bool savePeople() override { return peopleFile.save(app.people); }
  // A state response needs ~2 KB for the ledger + ~2-4 KB of JSON.
  bool scanning() override { return detecting; }
  uint32_t scanningForS() override { return detecting ? (millis() - detectingSinceMs) / 1000 : 0; }
  bool memoryOk() override { return block8() > 6144 && heap8() > 10240; }
} hooks;

WebApi api(app, store, hooks);
// Captive-portal DNS: every name -> 192.168.4.1. A plain non-blocking socket polled from the
// loop, no allocations (Arduino's DNSServer runs on AsyncUDP: its own task + packet queues, ~6 KB
// of the scarce heap, and one of the allocations that failed with a phone connected).
int dnsSock = -1;

void dnsStart() {
  dnsSock = socket(AF_INET, SOCK_DGRAM, 0);
  if (dnsSock < 0) return;
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(53);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(dnsSock, (sockaddr*)&a, sizeof a) < 0) { close(dnsSock); dnsSock = -1; return; }
  fcntl(dnsSock, F_SETFL, O_NONBLOCK);
}

void dnsStop() {
  if (dnsSock >= 0) close(dnsSock);
  dnsSock = -1;
}

void dnsPoll() {
  static uint8_t b[512];
  for (int n = 0; n < 4 && dnsSock >= 0; n++) {      // a few queries per loop
    sockaddr_in from;
    socklen_t fl = sizeof from;
    int len = recvfrom(dnsSock, b, sizeof b - 16, 0, (sockaddr*)&from, &fl);
    if (len < 12) return;
    if ((b[2] & 0x80) || b[4] != 0 || b[5] != 1) continue;         // only queries with one question
    int q = 12;                                                      // skip the name
    while (q < len && b[q]) q += b[q] + 1;
    if (q + 5 > len) continue;
    uint16_t qtype = b[q + 1] << 8 | b[q + 2];
    int end = q + 5;                                                 // after QTYPE + QCLASS
    b[2] = 0x84 | (b[2] & 0x01);                                     // response, authoritative, RD copied
    b[3] = 0x80;                                                     // RA, no error
    b[6] = 0; b[7] = qtype == 1 ? 1 : 0;                             // answer only A queries
    b[8] = b[9] = b[10] = b[11] = 0;
    if (qtype == 1) {
      const uint8_t ans[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1};
      memcpy(b + end, ans, sizeof ans);
      end += sizeof ans;
    }
    sendto(dnsSock, b, end, 0, (sockaddr*)&from, fl);
  }
}
bool apOn = false;
uint32_t apWantedMs = 0, webRequests = 0, webMaxMs = 0, webOom = 0, webRefused = 0;
char wifiPass[64] = "";
const char* kWifiFile = "/littlefs/wifi.txt";
const char* kSsid = "FuelSplit";

bool wifiSavePass(const char* pass) {
  FILE* f = fopen(kWifiFile, "w");
  if (!f) return false;
  bool ok = fputs(pass, f) >= 0;
  return (fclose(f) == 0) && ok;
}

void wifiLoadPass() {
  FILE* f = fopen(kWifiFile, "r");
  if (f) {
    if (!fgets(wifiPass, sizeof wifiPass, f)) wifiPass[0] = 0;
    fclose(f);
    wifiPass[strcspn(wifiPass, "\r\n")] = 0;
  }
  if (strlen(wifiPass) < 8) {                        // first boot: random, easy to type
    static const char abc[] = "abcdefghjkmnpqrstuvwxyz23456789";
    for (int i = 0; i < 10; i++) wifiPass[i] = abc[esp_random() % (sizeof abc - 1)];
    wifiPass[10] = 0;
    wifiSavePass(wifiPass);
  }
}

// Tiny HTTP server: up to 3 connections served side by side, never blocking on one of them.
// (Arduino's WebServer serves one connection at a time and waits up to 5 s for an idle one;
// phones open several in advance - Chrome preconnects, captive-portal checks - so requests
// queued up for tens of seconds and their buffers used up the heap.)
NetworkServer http(80);
struct HttpConn {
  NetworkClient c;
  std::string req;
  uint32_t t0 = 0;
  bool used = false;
};
constexpr int kConns = 3;
HttpConn conns[kConns];
constexpr size_t kMaxRequest = 2048;

static const char* httpReason(int status) {
  switch (status) {
    case 200: return "OK";
    case 302: return "Found";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 503: return "Service Unavailable";
    default:  return "Error";
  }
}

static void httpSend(NetworkClient& c, int status, const char* type, const char* body, size_t len,
                     const char* extra = "") {
  char h[256];
  int n = snprintf(h, sizeof h,
                   "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-store\r\n"
                   "Connection: close\r\n%s\r\n", status, httpReason(status), type, (unsigned)len, extra);
  c.write((const uint8_t*)h, n);
  for (size_t off = 0; off < len;) {
    size_t w = c.write((const uint8_t*)body + off, std::min<size_t>(len - off, 1436));
    if (!w) break;
    off += w;
  }
}

static size_t httpContentLength(const std::string& q, size_t headerEnd) {
  for (size_t i = q.find("\r\n"); i != std::string::npos && i < headerEnd; i = q.find("\r\n", i + 2)) {
    if (!strncasecmp(q.c_str() + i + 2, "Content-Length:", 15)) return strtoul(q.c_str() + i + 17, nullptr, 10);
  }
  return 0;
}

// The API never takes the device down: an exception (out of memory) becomes a 503.
WebResp apiCall(const char* method, const char* path, const char* body) {
  const char* what = "?";
  try {
    return api.handle(method, path, body);
  } catch (const std::exception& e) {
    what = e.what();
  } catch (...) {
  }
  webOom++;
  devLog("# api %s %s: exception %s (heap %lu, largest block %lu)\n", method, path, what,
         (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxAllocHeap());
  WebResp r;
  r.status = 503;
  r.body = "{\"ok\":false,\"error\":\"brak pamięci - spróbuj za chwilę\"}";
  return r;
}

static void httpHandle(HttpConn& k, size_t headerEnd) {
  uint32_t t0 = millis();
  char method[8] = {0}, path[96] = {0};
  sscanf(k.req.c_str(), "%7s %95s", method, path);
  if (char* q = strchr(path, '?')) *q = 0;
  if (!strcmp(path, "/") && !strcmp(method, "GET")) {
    httpSend(k.c, 200, "text/html; charset=utf-8", (const char*)kWebPageGz, kWebPageGzLen,
             "Content-Encoding: gzip\r\n");
  } else if (!strncmp(path, "/api/", 5)) {
    WebResp r = apiCall(method, path, k.req.c_str() + headerEnd + 4);
    httpSend(k.c, r.status, r.type, r.body.data(), r.body.size());
    webRequests++;
  } else {                                             // captive portal: everything else -> the page
    httpSend(k.c, 302, "text/plain", "", 0, "Location: http://192.168.4.1/\r\n");
  }
  uint32_t dt = millis() - t0;
  if (dt > webMaxMs) webMaxMs = dt;
}

uint32_t lastHttpMs = 0;
bool webBusy() {                                     // page being loaded: keep the radio for Wi-Fi
  // 1 s covers the requests of one page load; the page then polls every 8 s, which leaves ~7 s
  // for a name request (up to 5.1 s). With 2 s / 5 s a phone on the page was not detected for
  // 7 minutes (2026-12-20).
  if (millis() - lastHttpMs < 1000) return true;
  for (HttpConn& k : conns)
    if (k.used) return true;
  return false;
}

bool webActive() { return webBusy() || millis() - lastHttpMs < 20000; }   // page open (polls every 8 s)

static void httpClose(HttpConn& k) {
  lastHttpMs = millis();
  k.c.stop();
  std::string().swap(k.req);                         // give the memory back
  k.used = false;
}

void httpPoll() {
  NetworkClient nc = http.accept();
  if (nc && heap8() < 12288) {                       // no memory for another connection
    nc.stop();
    webRefused++;
  } else if (nc) {
    int slot = -1;
    for (int i = 0; i < kConns; i++)
      if (!conns[i].used) { slot = i; break; }
    if (slot < 0) {                                  // all busy: drop the oldest (an idle preconnect)
      slot = 0;
      for (int i = 1; i < kConns; i++)
        if ((int32_t)(conns[i].t0 - conns[slot].t0) < 0) slot = i;
      httpClose(conns[slot]);
    }
    HttpConn& k = conns[slot];
    k.c = nc;
    k.c.setNoDelay(true);
    k.req.reserve(512);
    k.t0 = millis();
    k.used = true;
  }
  for (HttpConn& k : conns) {
    if (!k.used) continue;
    int n = k.c.available();
    while (n > 0 && k.req.size() < kMaxRequest) {
      char b[256];
      int r = k.c.read((uint8_t*)b, std::min(n, (int)sizeof b));
      if (r <= 0) break;
      k.req.append(b, r);
      n -= r;
    }
    size_t he = k.req.find("\r\n\r\n");
    if (he != std::string::npos && k.req.size() >= he + 4 + httpContentLength(k.req, he)) {
      httpHandle(k, he);
      httpClose(k);
    } else if (k.req.size() >= kMaxRequest || millis() - k.t0 > 4000 || (!n && !k.c.connected())) {
      httpClose(k);                                   // too big, too slow or gone
    }
  }
}

// The hotspot straight on ESP-IDF, not Arduino's WiFi class: Arduino inits the driver with 32
// dynamic RX + 32 dynamic TX buffers (~1.6 KB each) and gives no way to change that (a second
// esp_wifi_init() fails in IDF 6.1). A page load took the 8-bit heap from ~27 KB to ~8 KB, the API
// ran out of memory and BLE scanning paused (2026-12-20). One page + a 1 KB JSON every 4 s needs far
// less: same counts as Arduino's Matter library (IDF: rx_ba_win <= dynamic_rx and <= 2 * static_rx).
static esp_netif_t* apNetif = nullptr;
static uint32_t apFailMs = 0;

static bool apFail(const char* what, esp_err_t err) {
  devLog("# ERROR: Wi-Fi hotspot failed (%s: %s)\n", what, esp_err_to_name(err));
  esp_wifi_stop();
  esp_wifi_deinit();
  if (apNetif) { esp_netif_destroy_default_wifi(apNetif); apNetif = nullptr; }
  apFailMs = millis();
  return false;
}

bool apStart() {
  if (apFailMs && millis() - apFailMs < 30000) return false;   // no tight retry loop
  static bool netInit = false;
  if (!netInit) {
    esp_netif_init();
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return apFail("event loop", e);
    netInit = true;
  }
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  cfg.static_rx_buf_num = 4;
  cfg.dynamic_rx_buf_num = 8;
  cfg.tx_buf_type = 1;                               // dynamic TX
  cfg.static_tx_buf_num = 0;
  cfg.dynamic_tx_buf_num = 8;
  if (cfg.cache_tx_buf_num < 4) cfg.cache_tx_buf_num = 4;
  cfg.rx_ba_win = 6;
  cfg.nvs_enable = 0;                                // nothing Wi-Fi related in NVS
  esp_err_t err = esp_wifi_init(&cfg);
  if (err != ESP_OK) return apFail("init", err);
  apNetif = esp_netif_create_default_wifi_ap();      // 192.168.4.1 with a DHCP server
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  if ((err = esp_wifi_set_mode(WIFI_MODE_AP)) != ESP_OK) return apFail("mode", err);
  wifi_config_t wc = {};
  strncpy((char*)wc.ap.ssid, kSsid, sizeof wc.ap.ssid);
  wc.ap.ssid_len = strlen(kSsid);
  strncpy((char*)wc.ap.password, wifiPass, sizeof wc.ap.password - 1);
  wc.ap.channel = 1;
  wc.ap.authmode = WIFI_AUTH_WPA2_PSK;
  wc.ap.max_connection = 3;                          // max 3 phones at once: each costs heap
  if ((err = esp_wifi_set_config(WIFI_IF_AP, &wc)) != ESP_OK) return apFail("config", err);
  if ((err = esp_wifi_start()) != ESP_OK) return apFail("start", err);
  apFailMs = 0;
  dnsStart();
  http.begin();
  http.setNoDelay(true);
  apOn = true;
  devLog("# Wi-Fi hotspot on: %s, page http://192.168.4.1/\n", kSsid);
  return true;
}

void apStop() {
  for (HttpConn& k : conns)
    if (k.used) httpClose(k);
  http.end();
  dnsStop();
  esp_wifi_stop();
  esp_wifi_deinit();
  if (apNetif) { esp_netif_destroy_default_wifi(apNetif); apNetif = nullptr; }
  apOn = false;
  devLog("# Wi-Fi hotspot off (uptime %lu min)\n", (unsigned long)(millis() / 60000));
}

static int apStations() {
  wifi_sta_list_t l;
  return apOn && esp_wifi_ap_get_sta_list(&l) == ESP_OK ? l.num : 0;
}

bool webClients() {                                 // a phone is connected to the hotspot
  static uint32_t lastMs = 0;
  static bool any = false;
  if (millis() - lastMs > 2000) {
    lastMs = millis();
    any = apStations() > 0;
  }
  return any;
}

void wifiPoll() {
#ifdef REPLAY
  bool want = true;
#else
  // 10 min after the key is out / after boot; up to 30 min while a phone is connected
  uint32_t idle = millis() - apWantedMs;
  if (app.scanWanted()) apWantedMs = millis(), idle = 0;
  bool want = idle < 10 * 60000UL || (webClients() && idle < 30 * 60000UL);
#endif
  if (want && !apOn) apStart();
  else if (!want && apOn) apStop();
  if (apOn) {
    dnsPoll();
    httpPoll();
  }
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
  } else if (!strcmp(s, "!wifi")) {
    devLog("# Wi-Fi %s: %s, password %s, %d phones connected, %lu requests, slowest %lu ms, heap %lu free "
           "(min %lu, largest block %lu; 8-bit %u, largest %u), out-of-memory %lu, refused %lu, BLE pauses %lu\n", apOn ? "on" : "off", kSsid, wifiPass, apStations(),
           (unsigned long)webRequests, (unsigned long)webMaxMs, (unsigned long)ESP.getFreeHeap(),
           (unsigned long)ESP.getMinFreeHeap(), (unsigned long)ESP.getMaxAllocHeap(),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
           (unsigned long)webOom,
           (unsigned long)webRefused, (unsigned long)lowHeapPauses);
  } else if (!strncmp(s, "!api ", 5)) {               // "!api /api/state [body]": test without Wi-Fi
    char path[64] = {0};
    const char* body = "";
    sscanf(s + 5, "%63s", path);
    const char* sp = strchr(s + 5, ' ');
    if (sp) body = sp + 1;
    uint32_t t0 = millis(), h0 = ESP.getFreeHeap();
    WebResp r = apiCall(*body ? "POST" : "GET", path, body);
    devLog("# api %s -> %d, %u bytes in %lu ms, heap %lu -> %lu (min ever %lu)\n", path, r.status,
           (unsigned)r.body.size(), (unsigned long)(millis() - t0), (unsigned long)h0,
           (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMinFreeHeap());
    if (r.body.size() < 400) devLog("# %s\n", r.body.c_str());
  } else if (!strncmp(s, "!wifi pass ", 11)) {
    const char* np = s + 11;
    if (strlen(np) < 8 || strlen(np) > 63) { devLog("# password: 8-63 characters\n"); return; }
    snprintf(wifiPass, sizeof wifiPass, "%s", np);
    devLog("# Wi-Fi password %s\n", wifiSavePass(wifiPass) ? "saved" : "NOT SAVED");
    if (apOn) { apStop(); apStart(); }
  } else if (!strcmp(s, "!log on") || !strcmp(s, "!log off")) {
    rawLog = s[6] == 'n';
    devLog("# frame log %s\n", rawLog ? "on" : "off");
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
  g.rx_queue_len = 64;                     // drained every loop (~1 ms); 256 cost ~5 KB of scarce heap
  twai_timing_config_t t = TWAI_TIMING_CONFIG_100KBITS();
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  return twai_driver_install(&g, &t, &f) == ESP_OK && twai_start() == ESP_OK;
}

// candump line; also "(t) presence MASK" when it changes, so the log can be replayed as is.
// ~150 frames/s x 35 B = 5 KB/s of the 92 KB/s link.
void logFrame(const Frame& f) {
  static uint32_t shownMask = 0;
  unsigned long sec = f.t_us / 1000000ULL, us = f.t_us % 1000000ULL;
  char b[64];
  int n = snprintf(b, sizeof b, "(%lu.%06lu) can0 %03lX#", sec, us, (unsigned long)f.id);
  for (int i = 0; i < f.len; i++) n += snprintf(b + n, sizeof b - n, "%02X", f.data[i]);
  b[n++] = '\n';
  Serial.write((const uint8_t*)b, n);
  if (app.presentMask() != shownMask) {
    shownMask = app.presentMask();
    devLog("(%lu.%06lu) presence %lX\n", sec, us, (unsigned long)shownMask);
  }
}

bool canPoll() {                         // one frame; false when the queue is empty
  twai_message_t m;
  if (twai_receive(&m, 0) != ESP_OK) return false;
  Frame f;
  f.t_us = esp_timer_get_time();
  f.id = m.identifier;
  f.len = m.data_length_code > 8 ? 8 : m.data_length_code;
  memcpy(f.data, m.data, 8);
  if (rawLog) logFrame(f);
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
  {
    static const char* why[] = {"unknown", "power on", "external", "software", "PANIC (crash - core dump in flash)",
                                "interrupt watchdog", "task watchdog", "watchdog", "deep sleep", "brownout", "SDIO"};
    int r = (int)esp_reset_reason();
    devLog("# reset reason: %s\n", r >= 0 && r <= 10 ? why[r] : "?");
    heap_caps_register_failed_alloc_callback(onAllocFail);
  }
  if (!LittleFS.begin(true)) Serial.println("# ERROR: LittleFS mount failed - trips not stored");
  peopleFile.load(app.people);
  app.begin();                          // recovers a segment checkpointed before a power loss
  bleBegin();
  devLog("# %d phone(s) registered\n", app.people.count());
  wifiLoadPass();
  devLog("# Wi-Fi: %s, password %s\n", kSsid, wifiPass);
  apWantedMs = millis();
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
  wifiPoll();
  static uint32_t allocFailsShown = 0;
  if (allocFails != allocFailsShown) {
    allocFailsShown = allocFails;
    devLog("# ALLOC FAILED: %lu bytes (caps 0x%lx) in task %s - %lu so far; 8-bit heap %u free, largest %u\n",
           (unsigned long)allocFailSize, (unsigned long)allocFailCaps, allocFailTask, (unsigned long)allocFails,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  }
  delay(1);
}
