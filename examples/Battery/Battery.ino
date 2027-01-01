// Measures, sends, sleeps. The setting "interval" (seconds) on the page of the device says for how long.
#include <WiFi.h>
#include <HubShip.h>

const char *WIFI_SSID = "your-ssid";
const char *WIFI_PASSWORD = "your-password";
const char *CONNECT_URL = "https://<address>/<connection>";

HubShip hub;
RTC_DATA_ATTR uint32_t interval = 600; // kept during sleep

// ---- What changes with the board ----
float readTemp() { return temperatureRead(); } // of the chip itself. If it cannot be read, return NAN

// ---- From here on, the same for every board ----
void setup() {
  const float temp = readTemp(); // measure before joining the Wi-Fi
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);

  hub.onSettings([](JsonObjectConst s) { interval = s["interval"] | 600; });
  hub.begin(CONNECT_URL);
  if (!isnan(temp)) {
    JsonDocument record;
    record["temp"] = temp;
    hub.send("climate", record);
  }
  hub.sync(); // send, and wait until the answer has been taken in
  esp_deep_sleep(interval * 1000000ULL);
}

void loop() {}
