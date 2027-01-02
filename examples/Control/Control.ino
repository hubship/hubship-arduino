// A light that is moved from the screen and with the button on the board. The page of the device shows a switch for the
// light and a button that makes it blink.
#include <WiFi.h>
#include <HubShip.h>

const char *WIFI_SSID = "your-ssid";
const char *WIFI_PASSWORD = "your-password";
const char *CONNECT_URL = "https://<address>/<connection>";

HubShip hub;
bool light = false;

// ---- What changes with the board ----
const int LIGHT_PIN = 2, BUTTON_PIN = 0;
void showLight(bool on) { digitalWrite(LIGHT_PIN, on); }
bool buttonPressed() { // true only at the moment it is pressed
  static bool was = false;
  static uint32_t at = 0;
  const bool is = digitalRead(BUTTON_PIN) == LOW;
  if (is == was || millis() - at < 50) return false;
  was = is;
  at = millis();
  return is;
}

// ---- From here on, the same for every board ----
void tell() { // what it is really like, not what was asked for
  JsonDocument state;
  state["light"] = light ? "on" : "off";
  hub.report(state);
}

void setup() {
  pinMode(LIGHT_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  hub.onSettings([](JsonObjectConst s) { // the settings always arrive as a whole
    light = s["light"] == "on";
    showLight(light);
    tell();
  });
  hub.onCommand("blink", [](JsonObjectConst args) { // once, even if it arrives twice
    for (int i = 0; i < 6; i++) { showLight(i % 2 ? light : !light); delay(150); }
    return true;
  });
  JsonDocument what; // the screen shows a switch for it. A Command is a button there by itself
  what["settings"]["light"]["type"] = "switch";
  hub.controls(what);
  hub.begin(CONNECT_URL); // first write what receives, then begin
}

void loop() {
  hub.loop();
  if (buttonPressed()) {
    light = !light;
    showLight(light);
    hub.change("light", light ? "on" : "off"); // it was changed on the board
    tell();
  }
}
