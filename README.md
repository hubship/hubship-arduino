# HubShip (Arduino)

[日本語](README.ja.md)

The device's side of the agreement with [HubShip](https://github.com/hubship/hubship), as a library for Arduino. It is written for the ESP32.

- It uses no other library. All it needs is a `Client` that speaks TLS (`NetworkClientSecure` on an ESP32). WebSocket, HTTP and reading JSON are inside [src/HubShip.cpp](src/HubShip.cpp).
- For root certificates it uses the bundle in the ESP32 core (`net.useBuiltinCACertBundle()`). There is nothing to paste in, and nothing to replace when it expires.
- There are two roads. `wss://…` stays connected (what is said arrives within a second). `https://…` sends now and then (for devices that sleep).
- **It does not let go of values and Events until HubShip answers "written" and "heard".** Even if the line is cut or HubShip is installed anew, nothing is lost as long as there is room in the store. A device that sleeps keeps the store where sleep does not erase it (`RTC_DATA_ATTR HubShipKeep<200, 2> kept;`).
- Numbers keep 7 digits (4 bytes each). For long numbers, such as the total of an electricity meter, `HubShipKeepLong<200, 2> kept;` keeps up to 12 (8 bytes each, so nearly half as many fit into the same memory).
- The clock need not be set. It sends "how many seconds ago".
- Once it is running, it takes no more memory (it does not use `String`).
- It can receive files from HubShip, such as pictures for a screen (`device.onFile("image", …)`). If the line is cut, it goes on from where it was.
- **It can be a relay.** It talks for devices that cannot connect to the internet directly, together (`HubShipSide c1; device.behind("c1", c1);`). The devices behind it have values, Events, State and Commands, too, and are used with the same calls as `device`. What does not fit into one message goes into the next. It takes about 3 KB of memory for each device behind it.
- **It can receive its own program from HubShip, too** (ESP32. [src/HubShipUpdate.h](src/HubShipUpdate.h)). A new program is accepted for good only once it could talk with HubShip. If it does not work, the device goes back to the earlier program by itself.

How to use it is at the beginning of [src/HubShip.h](src/HubShip.h) and in the examples: [staying connected](examples/Connected/Connected.ino), [a device that sleeps](examples/Sleeping/Sleeping.ino), [many devices that join by themselves](examples/Joining/Joining.ino), [receiving a program](examples/Updating/Updating.ino), [a relay](examples/Relay/Relay.ino).

## The signal

When several Wi-Fi access points have the same name, an ESP32 connects not to the strongest but to the first one it finds. Connected to a distant one, it can send small values, but large files such as programs stop halfway (on real hardware, -41 dBm became -80 dBm after a restart, and receiving no longer went on). With `WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);` before `WiFi.begin()`, it looks at all of them first and chooses the strongest. Connecting takes longer that way, so it is not in the example for devices that sleep on a battery.

## Tests

`tests/` runs with pytest ([pytest-embedded-arduino-cli](https://github.com/tanakamasayuki/pytest-embedded-arduino-cli)). pytest fetches the core, writes to the board and locks the equipment. The tests start the other side themselves (`test/stage.mjs` of [hubship](https://github.com/hubship/hubship). Place it next to this one as `hubship`, or say where it is with the environment variable `HUBSHIP`).

```sh
cd tests
uv run pytest device                                    # on your computer (host-arduino-core). No equipment needed
uv run --env-file .env pytest device --profile esp32    # a real board. The other side is on this computer (over the local network, without TLS)
uv run --env-file .env pytest update --profile esp32    # a real board only. Replacing the program, and coming back from one that does not work
TEST_STAGE=account uv run --env-file .env pytest device --profile esp32   # a real board and your own Cloudflare account (TLS)
```

Make `.env` from a copy of [tests/.env.example](tests/.env.example). `TEST_STAGE=account` installs one Worker in the account you are signed in to, and removes it at the end.

## Not there yet

- Handing files to devices behind a relay (`onFile` is only for the device that has the line). The JavaScript and Python libraries have it.
- Checks on boards other than the ESP32.
- A message larger than `HUBSHIP_BUFFER` (2048 bytes if nothing is set) is thrown away. A relay then puts fewer devices into one message and asks again.
