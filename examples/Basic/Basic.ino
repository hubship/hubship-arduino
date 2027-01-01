// Sends a value every minute. Write your Wi-Fi and the connection URL (from "Connections" in the console) here.
#include <WiFi.h>
#include <HubShip.h>

const char *WIFI_SSID = "your-ssid";
const char *WIFI_PASSWORD = "your-password";
const char *CONNECT_URL = "https://<address>/<connection>";

HubShip hub;

// ---- What changes with the board ----
float readTemp() { return temperatureRead(); } // of the chip itself. If it cannot be read, return NAN

// ---- From here on, the same for every board ----
void setup() {
  Serial.begin(115200);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  hub.onLog([](const char *words) { Serial.println(words); });
  hub.begin(CONNECT_URL);
}

void loop() {
  hub.loop(); // call it again and again. It returns at once

  static uint32_t last = 0;
  if (last == 0 || millis() - last >= 60000) {
    last = millis();
    const float temp = readTemp();
    if (!isnan(temp)) {
      JsonDocument record;
      record["temp"] = temp;
      hub.send("climate", record);
    }
  }
}
