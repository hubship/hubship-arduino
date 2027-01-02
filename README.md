# HubShip (Arduino)

[日本語](README.ja.md)

Connects a board with an ESP32 to your own [HubShip](https://github.com/HubShip/HubShip). You write what to send and what to do when something arrives. The library does the rest.

```cpp
#include <WiFi.h>
#include <HubShip.h>

HubShip hub;

void setup() {
  // … join the Wi-Fi …
  hub.onSettings([](JsonObjectConst s) { /* look at s["light"] and do as it says */ });
  hub.onCommand("beep", [](JsonObjectConst args) { /* do it */ return true; });
  hub.begin("https://<address>/<connection>");
}

void loop() {
  hub.loop();
  // whenever you want to send: hub.send("climate", record);
}
```

Examples: [sending a value](examples/Basic/Basic.ino), [a light moved from the screen and with a button](examples/Control/Control.ino), [a board that sleeps](examples/Battery/Battery.ino). Everything else is in the guide: [Connect a board](https://github.com/HubShip/HubShip/blob/main/docs/guide/board.md), [The library](https://github.com/HubShip/HubShip/blob/main/docs/guide/library.md).

## What it takes care of

- Connects, receives a URL of its own, and keeps it over a power cut and a deep sleep. When refused, it connects again and sends what was refused once more.
- While there is no connection, holds records in memory, each with the time at which it was measured. When memory is full, the oldest go (`hub.dropped()` says how many).
- Tries again after longer and longer pauses.
- Tells HubShip which Commands the sketch receives. Say with `hub.controls(…)` which settings can be moved, and the screen shows switches and sliders.
- Hands over the settings always as a whole, and carries out a Command once, even if it arrives twice or restarts the board.
- Checks the certificate of the other side, with the root certificates of the ESP32 core.
- Takes a new program from HubShip. If it does not reach HubShip within 5 minutes, or crashes before that, the board goes back to the program before.

## Good to know

- The talking is done by a task of its own, so `hub.loop()` returns at once even when the network is slow. What receives is called from `hub.loop()` and `hub.sync()`.
- `hub.onLog(f)` tells what the library is doing, in words. The URLs are never in them.
- `hub.version("1.0.0")` before `begin()` shows a version on the page of the device. A program that came from HubShip shows the version it was given there.
- A secure connection needs about 50 KB of free memory. Records are given up before that runs short.
- A new program needs a partition scheme with two places for a program, as most have.
- Any program with this library is on trial when it came over the air, also when something else, such as ArduinoOTA, put it there. To give it more than 5 minutes, write `extern "C" uint32_t hubShipTrialSeconds() { return 600; }` in the sketch.

It needs [ArduinoJson](https://arduinojson.org/) 7 and version 3 of the ESP32 core.

## Tests

They run on a real board with [pytest-embedded-arduino-cli](https://github.com/tanakamasayuki/pytest-embedded-arduino-cli), against a stand-in that speaks the [protocol](https://github.com/HubShip/HubShip/blob/main/docs/guide/protocol.md) and can misbehave on purpose (`test/stand-in.mjs` of [HubShip](https://github.com/HubShip/HubShip); place that repository next to this one as `hubship`, or say where it is with the environment variable `HUBSHIP`).

```sh
cd tests
cp .env.example .env    # and fill it in
uv run --env-file .env pytest device --profile esp32 -s
```

`ONLY="refused away"` runs just these parts. With `TEST_CONNECT_URL`, a connection URL of a HubShip on Cloudflare, it also connects over the internet. With `TEST_CONSOLE_FILE`, a file with the console URL of one that asks for no login, it also hands out a program from there.
