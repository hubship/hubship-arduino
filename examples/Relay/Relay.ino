// A relay: it speaks for devices that cannot reach the Internet themselves. They reach this one by a wire or by a
// radio module on the serial port, each with lines like
//
//   shed temp 5.2          shed is the name of the device, temp what it measured
//
// and are told in the same way what they should be like:   shed led on
//
// A name that is heard for the first time is listed at the hub, and what it says is taken after a person has said yes.
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <HubShip.h>

const char *WIFI_NAME = "your-wifi";
const char *WIFI_PASSWORD = "your-password";
const char *ADDRESS = "wss://<your address>/<this device's key>"; // from the screen, when you add the relay
const int RX_PIN = 16, TX_PIN = 17;
const int MOST = 8; // devices behind this one: about 3 KB each

NetworkClientSecure net;
HubShipDevice device(net);
HubShipSide side[MOST];
char names[MOST][24];
int sides = 0;

// The one with this name; a new one if there is room.
int find(const char *name) {
  for (int i = 0; i < sides; i++) if (!strcmp(names[i], name)) return i;
  if (sides == MOST || strlen(name) >= sizeof names[0]) return -1;
  strcpy(names[sides], name);
  return device.behind(names[sides], side[sides]) ? sides++ : -1;
}

void heard(char *line) {
  char *name = strtok(line, " "), *key = strtok(nullptr, " "), *value = strtok(nullptr, " ");
  if (!value) return;
  int i = find(name);
  if (i >= 0) side[i].measured(key, atof(value));
}

// What they should be like comes with the answers to this relay. The radio may lose a line: it is said again each time.
template <int I> void tell(const char *json) {
  char led[8];
  if (HubShipJson::text(json, "led", led, sizeof led)) Serial2.printf("%s led %s\n", names[I], led);
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(9600, SERIAL_8N1, RX_PIN, TX_PIN);
  side[0].onDesired(tell<0>); side[1].onDesired(tell<1>); side[2].onDesired(tell<2>); side[3].onDesired(tell<3>);
  side[4].onDesired(tell<4>); side[5].onDesired(tell<5>); side[6].onDesired(tell<6>); side[7].onDesired(tell<7>);

  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN); // several access points with one name: the strongest, not the first one found
  WiFi.begin(WIFI_NAME, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) delay(200);
  net.useBuiltinCACertBundle();
  device.state("fw", "1.0");
  device.begin(ADDRESS);
}

void loop() {
  device.loop();

  static char line[80];
  static size_t have = 0;
  while (Serial2.available()) {
    char c = (char)Serial2.read();
    if (c == '\n') { line[have] = 0; have = 0; heard(line); }
    else if (c != '\r' && have + 1 < sizeof line) line[have++] = c;
  }

  static const char *said = "";
  if (device.problem() != said) { said = device.problem(); if (*said) Serial.println(said); }
}
