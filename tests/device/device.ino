// The library under test, on a real board. The test says what to do, one line at a time:
//   begin <url> <id> <hurry>   as new: this connection from now on, also after a restart
//   send <channel> <n>         a record {"temp": n}
//   fill <channel> <n>         n records
//   change <name> <text>, report <json>, controls <json>, sync, sleep <seconds>, restart, slowest, forget
// Without a connection it says ADDRESS? every second. The test makes "another program" out of this one by changing the
// two words below in the finished file: which program it is, and its manner (good; crash: stops at once; mute: runs,
// but never connects).
#include <HubShip.h>
#include <Preferences.h>
#include <WiFi.h>

static volatile const char which[] = "WHICH:one  ", manner[] = "MANNER:good ";
extern "C" uint32_t hubShipTrialSeconds() { return 20; } // a test does not wait for five minutes

static HubShip hub;
static Preferences kept;
static String url, id;
static char line[400];
static size_t have;
static uint32_t slowest;
static bool begun;

/** What stands behind the colon, read when it runs: the compiler must not know it. */
static String word(volatile const char *from) {
  String to;
  while (*from++ != ':') {}
  while (*from && *from != ' ') to += (char)*from++;
  return to;
}
static void record(const char *channel, int n) {
  JsonDocument r;
  r["temp"] = n;
  hub.send(channel, r);
}
static void syncNow() {
  const uint32_t t = millis();
  const bool ok = hub.sync();
  Serial.printf("SYNC %d in %lu ms\n", (int)ok, (unsigned long)(millis() - t));
}
static void start() {
  const String w = word(which), m = word(manner);
  Serial.printf("PROGRAM %s %s\n", w.c_str(), m.c_str());
  Serial.flush();
  if (m == "crash") abort();
  hub.onLog([](const char *words) { Serial.printf("LOG %s\n", words); });
  hub.onSettings([](JsonObjectConst s) { Serial.print("SETTINGS "); serializeJson(s, Serial); Serial.println(); });
  hub.onCommand("beep", [](JsonObjectConst args) { Serial.printf("BEEP %d\n", (int)args["n"]); return true; });
  hub.onCommand("no", [](JsonObjectConst) { return false; });
  hub.onCommand("restart", [](JsonObjectConst) { Serial.println("RESTARTING"); Serial.flush(); ESP.restart(); return true; });
  hub.hurry(kept.getUInt("hurry", 1));
  if (m != "mute") hub.begin(url.c_str(), id.c_str());
  begun = true;
}

static void obey(char *text) {
  char *a = strchr(text, ' '), *b = nullptr, *c = nullptr;
  if (a) { *a++ = 0; if ((b = strchr(a, ' '))) *b++ = 0; }
  if (!strcmp(text, "begin") && b) {
    if ((c = strchr(b, ' '))) *c++ = 0;
    Preferences old;
    old.begin("hubship");
    old.clear();
    old.end();
    kept.putString("url", a);
    kept.putString("id", b);
    kept.putUInt("hurry", c ? atoi(c) : 1);
    Serial.println("AS NEW");
    Serial.flush();
    ESP.restart();
  }
  if (!strcmp(text, "forget")) { kept.clear(); Serial.println("FORGOTTEN"); }
  if (!strcmp(text, "restart")) ESP.restart();
  if (!strcmp(text, "send") && b) { record(a, atoi(b)); Serial.printf("SENT %s\n", b); }
  if (!strcmp(text, "fill") && b) { for (int i = 0; i < atoi(b); i++) record(a, i); Serial.printf("FILLED held=%u dropped=%lu free=%lu\n", hub.held(), (unsigned long)hub.dropped(), (unsigned long)ESP.getFreeHeap()); }
  if (!strcmp(text, "change") && b) { hub.change(a, (const char *)b); Serial.println("CHANGED"); }
  if (!strcmp(text, "report") && a) { if (b) b[-1] = ' '; JsonDocument d; deserializeJson(d, a); hub.report(d); Serial.println("REPORTED"); }
  if (!strcmp(text, "controls") && a) { if (b) b[-1] = ' '; JsonDocument d; deserializeJson(d, a); hub.controls(d); Serial.println("CONTROLS"); }
  if (!strcmp(text, "sync")) syncNow();
  if (!strcmp(text, "slowest")) { Serial.printf("SLOWEST %lu us, free=%lu least=%lu stack=%u\n", (unsigned long)slowest, (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMinFreeHeap(), (unsigned)uxTaskGetStackHighWaterMark(xTaskGetHandle("hubship"))); slowest = 0; }
  if (!strcmp(text, "sleep") && a) { Serial.println("SLEEP"); Serial.flush(); esp_deep_sleep(atoi(a) * 1000000ULL); }
}

void setup() {
  Serial.begin(115200);
  kept.begin("test");
  url = kept.getString("url", "");
  id = kept.getString("id", "");
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN); // several access points with one name: the strongest, not the first one found
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  if (!url.length()) return;
  for (int i = 0; i < 100 && WiFi.status() != WL_CONNECTED; i++) delay(100);
  start();
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) { // as in docs/guide/battery.md: send, sync
    Serial.println("AWAKE");
    record("sleeper", 7);
    syncNow();
  }
}

void loop() {
  static uint32_t asked;
  if (!begun && millis() - asked >= 1000) { asked = millis(); Serial.println("ADDRESS?"); }
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c != '\n') { if (have + 1 < sizeof line) line[have++] = c; continue; }
    line[have] = 0;
    have = 0;
    obey(line);
  }
  if (begun) {
    const uint32_t t = micros();
    hub.loop();
    slowest = std::max<uint32_t>(slowest, micros() - t);
  }
  delay(1);
}
