// The library under test, on a real board or on this machine. The test says what to do, one line at a time:
//   begin <address>          start the device (wss:// or ws:// stays connected; https:// or http:// visits);
//                            said again, it starts over with the new address
//   long <address>           the same, with a store that keeps twelve digits of a value
//   join <address> <chip>    ask for a key of its own, and start with it
//   measured <name> <value>  a value
//   fill <n>                 n times of measuring, half a second apart
//   event <type>             something that happened, sent at once when connected
//   visit                    one visit (now and then)
//   sleep <seconds>          deep sleep; what is kept goes on after it (on this machine: only a new HubShipDevice)
//   behind <name>            this device is a relay now, and this one is behind it
//   side <name> <line>       measured, fill, event, or state <key> <text>, for the one behind it
// Until a device is started, it says ADDRESS? every second.
#include <HubShip.h>
#include <WiFi.h>
#if defined(ARDUINO_ARCH_ESP32)
#include <NetworkClientSecure.h>
#include <esp_sleep.h>
static NetworkClientSecure tls;
#else
#define RTC_DATA_ATTR
#endif

RTC_DATA_ATTR static HubShipKeep<40, 2> kept;
static HubShipKeepLong<20, 2> keptLong;
static bool wide;
RTC_DATA_ATTR static char address[260];
static WiFiClient plain;
static HubShipDevice *device;
static struct { char name[16]; HubShipSide *side; } behind[16];
static int sides;
static Client *net; // the one it speaks through
static bool cut;    // has the line been cut once, in the middle of a file?
static char line[400];
static size_t have;
static bool wasOpen;
static const char *said = "";

static uint32_t crc32(uint32_t crc, const uint8_t *data, size_t n) {
  for (crc = ~crc; n--; data++) {
    crc ^= *data;
    for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
  }
  return ~crc;
}

static bool make(const char *to) {
  if (device) { // start over
    delete device;
    while (sides) delete behind[--sides].side;
    device = nullptr;
    plain.stop();
    wasOpen = false;
    said = "";
  }
  bool secure = !strncmp(to, "wss://", 6) || !strncmp(to, "https://", 8);
#if defined(ARDUINO_ARCH_ESP32)
  tls.stop();
  if (secure) {
    tls.useBuiltinCACertBundle();
    device = new HubShipDevice(tls);
    net = &tls;
  }
#endif
  if (!device) { device = new HubShipDevice(plain); net = &plain; }
  return secure;
}

static void start(const char *to) {
  make(to);
  cut = false;
  if (wide) device->remember(keptLong); else device->remember(kept);
  device->onDesired([](const char *json) {
    Serial.printf("DESIRED %s\n", json);
    if (HubShipJson::find(json, "led")) device->state("led", HubShipJson::boolean(json, "led"));
  });
  device->onCommand("open", [](const char *args) -> const char * {
    Serial.printf("OPEN %s sec=%d\n", args, (int)HubShipJson::number(args, "sec", -1));
    return "opened";
  });
  device->onShow([](const char *json) { // {"guests":[["door 1",3],["door 2",1]]}
    char label[40];
    const char *board = HubShipJson::find(json, "guests");
    for (int i = 0; const char *row = HubShipJson::item(board, i); i++)
      if (HubShipJson::textAt(HubShipJson::item(row, 0), label, sizeof label)) Serial.printf("SHOW %s %g\n", label, atof(HubShipJson::item(row, 1)));
  });
  device->onFile("image", [](const HubShipPart &p) {
    static uint32_t crc, parts;
    if (!p.at) crc = parts = 0;
    if (!cut && p.at > 40000) { cut = true; net->stop(); Serial.println("CUT"); } // the line drops in the middle: it goes on where it was
    crc = crc32(crc, p.data, p.size);
    parts++;
    if (p.last()) Serial.printf("FILE %s of=%lu crc=%08lx parts=%lu\n", p.file, (unsigned long)p.of, (unsigned long)crc, (unsigned long)parts);
    return true;
  });
  device->onFile("sound", [](const HubShipPart &p) {
    Serial.printf("NO ROOM at=%lu\n", (unsigned long)p.at);
    return false;
  });
  device->state("fw", "2");
  Serial.printf("BEGIN %d\n", (int)device->begin(to));
}

static void obeySide(HubShipSide &side, char *text) {
  char *a = strchr(text, ' '), *b = nullptr;
  if (a) { *a++ = 0; if ((b = strchr(a, ' '))) *b++ = 0; }
  bool ok = false;
  if (!strcmp(text, "measured") && b) ok = side.measured(a, atof(b));
  else if (!strcmp(text, "state") && b) ok = side.state(a, b);
  else if (!strcmp(text, "event") && a) ok = side.event(a);
  else if (!strcmp(text, "fill") && a) for (int i = 0; i < atoi(a); i++) ok = side.measured("temp", 100 + i) && side.measured("hum", i);
  Serial.printf("SIDE %d held=%u\n", (int)ok, side.waiting());
}

static void obey(char *text) {
  char *rest = strchr(text, ' '), *second = nullptr;
  if (rest) { *rest++ = 0; if ((second = strchr(rest, ' '))) *second++ = 0; }
  if ((!strcmp(text, "begin") || !strcmp(text, "long")) && rest) {
    wide = text[0] == 'l';
    memset((void *)&kept, 0, sizeof kept); // as new
    snprintf(address, sizeof address, "%s", rest);
    start(address);
    device->event("boot", "{\"why\":\"power\"}");
    return;
  }
  if (!strcmp(text, "join") && second) {
    char key[100];
    make(rest);
    bool ok = device->join(rest, second, key, sizeof key);
    Serial.printf("JOIN %d %s\n", (int)ok, device->problem());
    if (ok) { memset((void *)&kept, 0, sizeof kept); snprintf(address, sizeof address, "%.*s/%s", (int)(strrchr(rest, '/') - rest), rest, key); start(address); }
    return;
  }
  if (!device) return;
  if (!strcmp(text, "measured") && second) Serial.printf("MEASURED %d\n", (int)device->measured(rest, atof(second)));
  else if (!strcmp(text, "fill") && rest) {
    int n = atoi(rest);
    for (int i = 0; i < n; i++) { device->measured("temp", 100 + i); device->measured("hum", i); if (i + 1 < n) delay(120); }
    Serial.printf("FILLED %u lost=%lu\n", device->waiting(), (unsigned long)(wide ? keptLong.store.lost : kept.store.lost));
  } else if (!strcmp(text, "event") && rest) {
    Serial.printf("EVENT %d\n", (int)device->event(rest));
    device->flush();
  } else if (!strcmp(text, "behind") && rest && sides < 16) {
    auto &b = behind[sides++];
    snprintf(b.name, sizeof b.name, "%s", rest);
    b.side = new HubShipSide();
    b.side->onCommand("open", [](const char *args) -> const char * { Serial.printf("SIDE OPEN %s\n", args); return "opened"; });
    b.side->onDesired([](const char *json) { if (HubShipJson::find(json, "led")) Serial.printf("SIDE LED %d\n", (int)HubShipJson::boolean(json, "led")); });
    Serial.printf("BEHIND %d\n", (int)device->behind(b.name, *b.side));
  } else if (!strcmp(text, "side") && second) {
    for (int i = 0; i < sides; i++) if (!strcmp(behind[i].name, rest)) { obeySide(*behind[i].side, second); break; }
  } else if (!strcmp(text, "visit")) {
    bool ok = device->visit();
    Serial.printf("VISIT %d every=%u wait=%u held=%u %s\n", (int)ok, (unsigned)device->every(), (unsigned)device->wait(), device->waiting(), device->problem());
  } else if (!strcmp(text, "sleep") && rest) {
    uint32_t s = strtoul(rest, nullptr, 10);
    Serial.printf("SLEEP %lu\n", (unsigned long)s);
    Serial.flush();
#if defined(ARDUINO_ARCH_ESP32)
    esp_sleep_enable_timer_wakeup((uint64_t)s * 1000000ULL);
    esp_deep_sleep_start(); // from here it starts again at setup(), with only the RTC memory
#else
    delay(s * 1000);
    Serial.println("AWAKE");
    start(address);
#endif
  }
}

void setup() {
  Serial.begin(115200);
#if defined(ARDUINO_ARCH_ESP32)
  bool awake = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
#if defined(ARDUINO_ARCH_ESP32)
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN); // several access points with one name: the strongest, not the first one found
#endif
  for (;;) {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    for (int i = 0; i < 200 && WiFi.status() != WL_CONNECTED; i++) delay(50);
    if (WiFi.status() == WL_CONNECTED) break;
    Serial.printf("NET not connected (%d), again\n", (int)WiFi.status());
    WiFi.disconnect(true);
    delay(500);
  }
  if (awake && address[0]) { Serial.println("AWAKE"); start(address); }
#endif
}

void loop() {
  static uint32_t asked;
  if (!device && millis() - asked >= 1000) { asked = millis(); Serial.println("ADDRESS?"); }
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c != '\n') { if (have + 1 < sizeof line) line[have++] = c; continue; }
    line[have] = 0;
    have = 0;
    if (line[0]) obey(line);
  }
  if (device) {
    device->loop();
    if (device->connected() != wasOpen) { wasOpen = device->connected(); Serial.printf("LINE %d code=%u\n", (int)wasOpen, (unsigned)device->closed()); }
    if (device->problem() != said) { said = device->problem(); if (*said) Serial.printf("PROBLEM %s\n", said); }
  }
  delay(1);
}
