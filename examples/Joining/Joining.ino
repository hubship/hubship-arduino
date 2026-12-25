// Many devices, one program. Every one of them carries the same joining address (from the screen: "let many join by
// themselves"). At its first start each asks once for a key of its own, and keeps it in the board's settings memory.
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <HubShip.h>

const char *WIFI_NAME = "your-wifi";
const char *WIFI_PASSWORD = "your-password";
const char *HUB = "your-address.example";
const char *JOINING = "https://your-address.example/<the joining key>";

NetworkClientSecure net;
HubShipDevice device(net);
Preferences settings;
char key[100], address[240];

void setup() {
  Serial.begin(115200);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN); // several access points with one name: the strongest, not the first one found
  WiFi.begin(WIFI_NAME, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) delay(200);
  net.useBuiltinCACertBundle();

  settings.begin("hub");
  if (!settings.getString("key", key, sizeof key)) {
    char chip[17];
    snprintf(chip, sizeof chip, "%012llx", ESP.getEfuseMac()); // stays the same for this very board
    while (!device.join(JOINING, chip, key, sizeof key)) { Serial.println(device.problem()); delay(60000); }
    settings.putString("key", key);
  }
  snprintf(address, sizeof address, "wss://%s/%s", HUB, key);
  device.onMeasure([] { device.measured("temp", temperatureRead()); });
  device.begin(address); // if a person still has to say yes, it is let in as soon as they have
}

void loop() { device.loop(); }
