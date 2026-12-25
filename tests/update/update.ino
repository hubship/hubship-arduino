// A board that takes its program from the hub, on a real board only. The test makes "another program" out of this one
// by changing the two words below in the finished file, and gives it to the hub:
//   one, two, …            which program this is
//   good, crash, mute      it works; it stops at once; it runs, but never reaches the hub
// The test says:
//   begin <address>        as new: this address from now on, also after a restart
//   restart                a restart, as if the power had been away
#include <HubShip.h>
#include <HubShipUpdate.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WiFi.h>

static volatile const char which[] = "WHICH:one  ", manner[] = "MANNER:good ";

static NetworkClientSecure tls;
static WiFiClient plain;
static HubShipDevice *device;
static HubShipUpdate *update;
static Preferences kept;
static char address[260], line[300];
static size_t have;

/** What stands behind the colon, read when it runs: the compiler must not know it. */
static const char *word(volatile const char *from, char *to) {
  while (*from++ != ':') {}
  char *at = to;
  while (*from && *from != ' ') *at++ = *from++;
  *at = 0;
  return to;
}

static void start() {
  char w[8], m[8];
  word(which, w);
  word(manner, m);
  bool secure = !strncmp(address, "wss://", 6);
  if (secure) tls.useBuiltinCACertBundle();
  device = new HubShipDevice(secure ? (Client &)tls : (Client &)plain);
  update = new HubShipUpdate(*device, "program", 15); // seconds a new program has: a test does not wait for five minutes
  device->state("which", w);
  update->begin();
  Serial.printf("PROGRAM %s %s %s trial=%d\n", w, m, update->id(), (int)update->busy());
  Serial.flush();
  if (!strcmp(m, "crash")) abort();
  if (strcmp(m, "mute")) device->begin(address);
}

void setup() {
  Serial.begin(115200);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN); // several access points with one name: the strongest, not the first one found
  for (;;) {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    for (int i = 0; i < 200 && WiFi.status() != WL_CONNECTED; i++) delay(50);
    if (WiFi.status() == WL_CONNECTED) break;
    Serial.printf("NET not connected (%d), again\n", (int)WiFi.status());
    WiFi.disconnect(true);
    delay(500);
  }
  kept.begin("test");
  kept.getString("address", address, sizeof address);
  // The test writes this sketch to the first place; from the second one it runs only if the hub sent it.
  bool sent = esp_ota_get_running_partition()->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0;
  if (address[0] && (sent || kept.getBool("going"))) start();
}

void loop() {
  static uint32_t asked;
  static bool wasOpen;
  if (!device && millis() - asked >= 1000) { asked = millis(); Serial.println("ADDRESS?"); }
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c != '\n') { if (have + 1 < sizeof line) line[have++] = c; continue; }
    line[have] = 0;
    have = 0;
    if (!strncmp(line, "begin ", 6)) {
      Preferences old;
      old.begin("hub-update");
      old.clear();
      old.end();
      snprintf(address, sizeof address, "%s", line + 6);
      kept.putString("address", address);
      kept.putBool("going", true);
      start();
    }
    if (!strcmp(line, "restart")) ESP.restart();
    if (!strcmp(line, "forget")) { kept.clear(); Serial.println("FORGOTTEN"); }
  }
  if (device) {
    device->loop();
    update->loop();
    if (device->connected() != wasOpen) { wasOpen = device->connected(); Serial.printf("LINE %d code=%u rssi=%d %s\n", (int)wasOpen, (unsigned)device->closed(), (int)WiFi.RSSI(), device->problem()); }
  }
  delay(1);
}
