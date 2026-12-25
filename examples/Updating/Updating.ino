// A device that takes its own program from the hub, so that it need not be fetched back to be changed.
// Write this to the board once, over USB. From then on: change it, export the .bin (Sketch > Export Compiled Binary),
// put the .ino.bin on the screen ("Act" > "Files") and give it to this device as "program".
// A new program stays only if it reaches the hub. If not, the board goes back to this one by itself.
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <HubShip.h>
#include <HubShipUpdate.h>

const char *WIFI_NAME = "your-wifi";
const char *WIFI_PASSWORD = "your-password";
const char *ADDRESS = "wss://<your address>/<this device's key>"; // from the screen, when you add the device

NetworkClientSecure net;
HubShipDevice device(net);
HubShipUpdate update(device); // another kind of device gets another key: update(device, "pump-program")

void setup() {
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN); // several access points with one name: the strongest, not the first one found
  WiFi.begin(WIFI_NAME, WIFI_PASSWORD);
  for (int i = 0; WiFi.status() != WL_CONNECTED && i < 100; i++) delay(100); // not for ever: a new program is on trial
  net.useBuiltinCACertBundle();
  device.onMeasure([] { device.measured("temp", temperatureRead()); });
  device.state("fw", "1.0"); // for people; which program it is, the hub knows by itself
  update.begin();
  device.begin(ADDRESS);
}

void loop() {
  device.loop();
  update.loop();
}
