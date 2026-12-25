// A device on a battery: it wakes every minute to measure, and only every ten minutes does it turn on Wi-Fi to tell.
// What it should be like, and Commands, reach it when it comes next, not at once.
// When it cannot get through, it keeps what it measured and tells it the next time, each value with its own time.
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <HubShip.h>

const char *WIFI_NAME = "your-wifi";
const char *WIFI_PASSWORD = "your-password";
const char *ADDRESS = "https://<your address>/<this device's key>"; // https, not wss
const uint32_t MEASURE_EVERY = 60;

// What outlives the sleep: up to 240 times of measuring (four hours without a network), one value each.
RTC_DATA_ATTR HubShipKeep<240, 1> kept;
RTC_DATA_ATTR uint32_t left = 0; // how many times to measure before telling

NetworkClientSecure net;
HubShipDevice device(net);

void sleepFor(uint32_t seconds) {
  esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);
  esp_deep_sleep_start(); // from here it starts again at setup()
}

void setup() {
  device.remember(kept);
  device.measured("temp", temperatureRead());
  if (left) { left--; sleepFor(MEASURE_EVERY); } // most of the time: no radio

  WiFi.begin(WIFI_NAME, WIFI_PASSWORD);
  for (int i = 0; WiFi.status() != WL_CONNECTED && i < 100; i++) delay(100);
  uint32_t away = 600;
  if (WiFi.status() == WL_CONNECTED) {
    net.useBuiltinCACertBundle();
    device.onCommand("hello", [](const char *) -> const char * { return "I am here"; });
    device.state("fw", "1.0");
    device.begin(ADDRESS);
    device.visit();
    away = device.wait(); // the pace the hub set; longer when it asks to stay away
  }
  left = away > MEASURE_EVERY ? away / MEASURE_EVERY - 1 : 0;
  sleepFor(MEASURE_EVERY);
}

void loop() {}
