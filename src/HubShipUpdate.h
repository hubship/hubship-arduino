// The program of an ESP32, from the hub. To the hub it is a file like any other: it is given to one board, a group or
// all by saying what they should be like, { "program": "x…" }, and which boards have it is seen in their State.
//
//   #include <HubShip.h>
//   #include <HubShipUpdate.h>                      // in the sketch only, once: it answers a question of the board's core
//   HubShipUpdate update(device);                   // or update(device, "pump-program"): every kind of board its own key
//
//   void setup() { …; update.begin(); device.begin("wss://<address>/<key>"); }
//   void loop() { device.loop(); update.loop(); }
//
// The board fetches the program next to the one that runs, checks it, says what it still has to say, and starts it.
// A new program is on trial: only when the hub has answered it, it stays. If it stops before that, or the hub does not
// answer it in time, the board goes back to the program before, tells ("program-failed"), and does not try the same one
// again. To have it tried once more, take back what was said, and say it again. A board that sleeps must not do so while
// busy() is true: visit again.
//
// It needs a partition scheme with two places for a program (the usual ones of the ESP32 have them), and a program
// that is made for this very chip and board: the board turns away a program for another chip, but not one for another
// device with the same chip. Give each kind its own key.
#pragma once
#if !defined(ARDUINO_ARCH_ESP32)
#error "HubShipUpdate is for the ESP32"
#endif
#include "HubShip.h"
#include <Preferences.h>
#include <Update.h>
#include <esp_ota_ops.h>

RTC_DATA_ATTR static char hubShipProgram[34]; // which program this is; worked out once, and still known after a sleep

// Without this the core keeps a new program as soon as it starts, whether it works or not.
extern "C" bool verifyRollbackLater() { return true; }

class HubShipUpdate {
public:
  explicit HubShipUpdate(HubShipDevice &device, const char *key = "program", uint32_t patience = 300) : _device(device), _key(key), _patience(patience) { me() = this; }

  /** Before device.begin(). Works out which program this is, which takes a moment: it is read from beginning to end. */
  void begin() {
    char tried[34] = "";
    if (!hubShipProgram[0]) snprintf(hubShipProgram, sizeof hubShipProgram, "x%s", ESP.getSketchMD5().c_str());
    esp_ota_img_states_t state;
    _trial = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
    _kept.begin("hub-update");
    _kept.getString("tried", tried, sizeof tried);
    _kept.getString("failed", _failed, sizeof _failed);
    if (tried[0] && !_trial) { // it was started, and this is not it: the board has gone back
      if (strcmp(tried, hubShipProgram)) {
        strcpy(_failed, tried);
        _kept.putString("failed", _failed);
        tell("it did not work");
      }
      _kept.remove("tried");
    }
    _device.state(_key, hubShipProgram);
    _device.onFile(_key, [](const HubShipPart &p) { return me()->take(p); });
    _since = millis();
  }

  /** After device.loop(), or after device.visit(). */
  void loop() {
    if (_trial && _device.heard()) {
      esp_ota_mark_app_valid_cancel_rollback();
      _kept.remove("tried");
      _trial = false;
    }
    if (_failed[0] && _device.heard() && strcmp(_device.file(_key), _failed)) { // it is told something else by now
      _failed[0] = 0;
      _kept.remove("failed");
    }
    if (_trial && millis() - _since > _patience * 1000) esp_ota_mark_app_invalid_rollback_and_reboot(); // does not come back
    if (_ready && (_device.settled() || millis() - _since > 20000)) ESP.restart();
  }

  bool busy() const { return _trial || _ready; }
  const char *id() const { return hubShipProgram; }

private:
  HubShipDevice &_device;
  const char *_key;
  uint32_t _patience, _since = 0;
  char _failed[34] = "";
  bool _trial = false, _ready = false;
  Preferences _kept;
  static HubShipUpdate *&me() { static HubShipUpdate *one = nullptr; return one; } // there is one program

  bool take(const HubShipPart &p) {
    if (!p.at) {
      if (!strcmp(p.file, _failed)) return false; // tried before
      Update.abort();                             // another one may not have been through
      if (!Update.begin(p.of)) return refuse(p.file);
      Update.setMD5(p.file + 1);
    }
    if (Update.write((uint8_t *)p.data, p.size) != p.size) return refuse(p.file);
    if (!p.last()) return true;
    if (!Update.end()) return refuse(p.file); // checks that it is whole, and a program for this chip
    _kept.putString("tried", p.file);
    _ready = true;
    _since = millis();
    return false; // it is here, but it does not run yet: only the new program says so
  }
  bool refuse(const char *file) {
    strcpy(_failed, file);
    tell(Update.errorString());
    Update.abort();
    return false;
  }
  void tell(const char *why) {
    char data[104];
    snprintf(data, sizeof data, "{\"program\":\"%s\",\"why\":\"%.40s\"}", _failed, why);
    _device.event("program-failed", data);
    _device.flush(); // people wait for this: not at the next beat, but now
  }
};
