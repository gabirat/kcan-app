// web_host.cpp - serve the ESP32 web page on the PC (POSIX sockets: Linux / WSL), fed by a log.
// The same FuelApp + WebApi + page as on the ESP32, so the UI can be developed and tested in a
// browser without the car or the hotspot.
//
//   g++ -std=c++17 -O2 -Iinclude tools/web_host.cpp -o web_host
//   ./web_host logs/synthetic/refuel.log [--port 8080] [--store DIR] [--stop-at S]
//   -> http://localhost:8080
//
// --stop-at S stops reading the log at S seconds (a trip can be open, "live").
// Enrollment is simulated: "Zarejestruj" adds the person 5 s later with a made-up key.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <string>
#include "app.h"
#include "tripstore_file.h"
#include "tripstore_mem.h"
#include "web_page.h"
#include "webapi.h"

static void quietLog(const char*, ...) {}
static void hostLog(const char* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  vprintf(fmt, a);
  va_end(a);
}

class FakeHooks : public WebHooks {
 public:
  explicit FakeHooks(FuelApp& app) : app_(app) {}
  bool startEnroll(int id, const char* name) override {
    if (id_ >= 0) return false;
    id_ = id;
    name_ = name;
    until_ = time(nullptr) + 5;
    state_ = "waiting";
    return true;
  }
  std::string enrollStatus() override {
    if (id_ >= 0 && time(nullptr) >= until_) {        // "paired"
      uint8_t irk[16];
      for (int i = 0; i < 16; i++) irk[i] = (uint8_t)rand();
      uint8_t addr[6] = {0x08, 0x02, 0x3c, 0x00, 0x00, (uint8_t)id_};
      app_.people.add(id_, irk, name_.c_str(), addr, 0);
      state_ = "done";
      id_ = -1;
    }
    Json j;
    j.open('{').key("state").str(state_.c_str()).key("name").str(name_.c_str());
    j.key("left").num(id_ >= 0 ? (int64_t)(until_ - time(nullptr)) : 0).close('}');
    return j.s;
  }
  bool savePeople() override { return true; }

 private:
  FuelApp& app_;
  int id_ = -1;
  std::string name_, state_ = "idle";
  time_t until_ = 0;
};

static void sendAll(int fd, const std::string& s) {
  size_t off = 0;
  while (off < s.size()) {
    ssize_t n = write(fd, s.data() + off, s.size() - off);
    if (n <= 0) return;
    off += (size_t)n;
  }
}

static void respond(int fd, int status, const char* type, const std::string& body, const char* location = nullptr) {
  const char* reason = status == 200 ? "OK" : status == 302 ? "Found" : status == 404 ? "Not Found" : "Error";
  std::string h = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\nContent-Type: " + type +
                  "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nCache-Control: no-store\r\nConnection: close\r\n";
  if (location) h += std::string("Location: ") + location + "\r\n";
  sendAll(fd, h + "\r\n" + body);
}

int main(int argc, char** argv) {
  const char* path = nullptr;
  const char* dir = nullptr;
  int port = 8080;
  double stopAt = -1;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "--port" && i + 1 < argc) port = atoi(argv[++i]);
    else if (a == "--store" && i + 1 < argc) dir = argv[++i];
    else if (a == "--stop-at" && i + 1 < argc) stopAt = atof(argv[++i]);
    else path = argv[i];
  }
  MemTripStore mem;
  FileTripStore* file = dir ? new FileTripStore(dir) : nullptr;
  TripStore& store = file ? static_cast<TripStore&>(*file) : mem;
  if (!file) store.wipe();
  FuelApp app(store, quietLog);
  app.begin();
  if (path) {
    FILE* fp = fopen(path, "rb");
    if (!fp) { perror(path); return 1; }
    char line[512];
    Frame f;
    uint64_t t;
    uint32_t mask;
    uint8_t addr[6];
    int8_t rssi;
    while (fgets(line, sizeof line, fp)) {
      if (parseCandump(line, f)) {
        if (stopAt >= 0 && f.t_us >= stopAt * 1e6) break;
        app.frame(f);
      } else if (parsePresence(line, t, mask)) {
        app.presenceLine(mask, t);
      } else if (parseBle(line, t, addr, rssi)) {
        app.ble(addr, rssi, t);
      } else if (!strncmp(line, "# PERSON ", 9)) {
        parsePersonLine(line, app.people);
      }
    }
    fclose(fp);
  }
  // synthetic presence-line logs have no registered people: name the bits that occur
  static const char* kNames[] = {"Ala", "Bartek", "Celina", "Darek", "Ewa"};
  for (int i = 0; i < 5; i++)
    if (!app.people.used(i)) {
      uint8_t irk[16] = {(uint8_t)(i + 1)};
      app.people.add(i, irk, kNames[i]);
    }
  hostLog("log loaded: trip open %d, tank %u\n", app.trips.tripOpen(), (unsigned)app.trips.tank());

  FakeHooks hooks(app);
  WebApi api(app, store, hooks);
  int srv = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)port);
  sa.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(srv, (sockaddr*)&sa, sizeof sa) || listen(srv, 8)) { perror("bind"); return 1; }
  hostLog("serving on http://localhost:%d\n", port);
  for (;;) {
    int fd = accept(srv, nullptr, nullptr);
    if (fd < 0) continue;
    std::string req;
    char buf[4096];
    size_t hdrEnd = std::string::npos, need = 0;
    while (true) {
      ssize_t n = read(fd, buf, sizeof buf);
      if (n <= 0) break;
      req.append(buf, (size_t)n);
      if (hdrEnd == std::string::npos && (hdrEnd = req.find("\r\n\r\n")) != std::string::npos) {
        size_t cl = req.find("Content-Length:");
        if (cl == std::string::npos) cl = req.find("content-length:");
        need = hdrEnd + 4 + (cl != std::string::npos && cl < hdrEnd ? (size_t)atoi(req.c_str() + cl + 15) : 0);
      }
      if (hdrEnd != std::string::npos && req.size() >= need) break;
    }
    char method[8] = {0}, target[512] = {0};
    sscanf(req.c_str(), "%7s %511s", method, target);
    std::string body = hdrEnd != std::string::npos ? req.substr(hdrEnd + 4) : "";
    char* q = strchr(target, '?');
    if (q) *q = 0;
    if (!strcmp(target, "/")) {
      respond(fd, 200, "text/html; charset=utf-8", kWebPage);
    } else if (!strncmp(target, "/api/", 5)) {
      WebResp r = api.handle(method, target, body.c_str());
      respond(fd, r.status, r.type, r.body);
      if (strcmp(target, "/api/state")) hostLog("%s %s %s -> %d %s\n", method, target, body.c_str(), r.status, r.body.c_str());
    } else {
      respond(fd, 302, "text/plain", "", "/");          // captive-portal style
    }
    close(fd);
  }
}
