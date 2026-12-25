// A device that stays connected: it hears within a second what it should be like.
// Fill in the three lines below, and call nothing else: the library keeps the line up by itself.
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <HubShip.h>

const char *WIFI_NAME = "your-wifi";
const char *WIFI_PASSWORD = "your-password";
const char *ADDRESS = "wss://<your address>/<this device's key>"; // from the screen, when you add the device

#ifndef LED_BUILTIN
#define LED_BUILTIN 2
#endif

NetworkClientSecure net;
HubShipDevice device(net);

void setup() {
  Serial.begin(115200);
  pinMode(LED_BUILTIN, OUTPUT);
  pinMode(0, INPUT_PULLUP); // the BOOT button on most boards
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN); // several access points with one name: the strongest, not the first one found
  WiFi.begin(WIFI_NAME, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) delay(200);
  net.useBuiltinCACertBundle(); // the root certificates that come with the core: nothing to paste, nothing to renew

  // Asked for once every time the hub wants to hear from this device. The hub sets the pace.
  device.onMeasure([] {
    device.measured("temp", temperatureRead());
    device.measured("rssi", WiFi.RSSI());
  });
  // What this device should be like. It arrives after connecting, and whenever it changes.
  device.onDesired([](const char *json) {
    char led[8] = "";
    HubShipJson::text(json, "led", led, sizeof led);
    bool on = !strcmp(led, "on");
    digitalWrite(LED_BUILTIN, on);
    device.state("led", on ? "on" : "off"); // say what it is now
  });
  // One instruction. It is carried out once, even if the line drops and the hub sends it again.
  device.onCommand("blink", [](const char *args) -> const char * {
    int times = (int)HubShipJson::number(args, "times", 3);
    for (int i = 0; i < times && i < 20; i++) {
      digitalWrite(LED_BUILTIN, HIGH); delay(150);
      digitalWrite(LED_BUILTIN, LOW); delay(150);
    }
    return "blinked";
  });
  device.state("fw", "1.0");
  device.state("led", "off");
  device.event("boot");
  device.begin(ADDRESS);
}

void loop() {
  device.loop();

  static bool was = HIGH;
  bool button = digitalRead(0);
  if (was == HIGH && button == LOW) {
    device.event("press");
    device.flush(); // do not wait for the pace
  }
  was = button;

  static const char *said = "";
  if (device.problem() != said) { said = device.problem(); if (*said) Serial.println(said); }
}
