// The library of HubShip for boards with an ESP32. It connects the board to your own HubShip: sends records, and
// receives settings and Commands.
//
//   #include <WiFi.h>
//   #include <HubShip.h>
//   HubShip hub;
//
//   void setup() {
//     … join the Wi-Fi …
//     hub.onSettings([](JsonObjectConst s) { … });                       // always all of them: replace what you had
//     hub.onCommand("beep", [](JsonObjectConst args) { return true; });  // once, even if it arrives twice
//     hub.begin("https://<address>/<connection>");                       // first say what receives, then begin
//   }
//   void loop() { hub.loop(); }                                          // again and again. It returns at once
//
//   JsonDocument record; record["temp"] = 23.5;
//   hub.send("climate", record);      // held in memory, with its time, until HubShip has it
//   hub.change("light", "off");       // it was changed on the board: only what changed
//   hub.report(state);                // this is how it is now: all of it
//   hub.controls(what);               // what can be moved, for the console: {"settings":{"light":{"type":"switch"}}}
//   hub.sync();                       // instead of loop(), for a board that sleeps: true once all is sent and received
//
// The talking is done by a task of its own, so a slow network never holds up your program. What receives is called
// from hub.loop() and hub.sync(), one thing after the other. See docs/guide/library.md of HubShip.
#pragma once
#if !defined(ARDUINO_ARCH_ESP32)
#error "HubShip is for boards with an ESP32"
#endif
#include <Arduino.h>
#include <ArduinoJson.h>
#include <NetworkClientSecure.h>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

// The name this library gives itself. Without one, Cloudflare may turn a program away (its error 1010).
#define HUBSHIP_NAME "HubShip-arduino/0.0.0"

class HubShip {
public:
  using Settings = std::function<void(JsonObjectConst)>;
  using Command = std::function<bool(JsonObjectConst)>; // true: it worked, false: it failed
  using Log = std::function<void(const char *)>;

  HubShip() = default;
  HubShip(const HubShip &) = delete;
  HubShip &operator=(const HubShip &) = delete;

  void onSettings(Settings fn) { _onSettings = fn; }
  void onCommand(const char *name, Command fn) { _handlers.push_back({name, fn}); describe(); }
  void onLog(Log fn) { _onLog = fn; } // what happens, in words. The URLs are never in them

  // Shown on the page of the device. Before begin(). A program that came from HubShip keeps the version it has there.
  void model(const char *name) { _model = name; }
  void version(const char *name) { _version = name; }

  // url: the connection URL. id: the identifier; the MAC address if nothing is said.
  void begin(const char *url, const char *id = nullptr);
  void loop();
  // Sends what there is, and takes in what there is for this board. False if that did not work, or took too long.
  bool sync(uint32_t timeoutMs = 30000);

  bool send(const char *channel, const JsonDocument &record);
  template <typename T> void change(const char *name, const T &value) {
    std::lock_guard<std::recursive_mutex> lock(_lock);
    _change[name] = value;
    changed();
  }
  void report(const JsonDocument &state);
  // What can be moved, and how: the console shows it as switches, sliders and buttons. Every Command that is received here
  // (onCommand) is a button by itself; named here as well, it gets values to fill in, or none at all with null.
  void controls(const JsonDocument &what);

  bool connected() const { return _ready; } // the line is open, and HubShip has answered on it
  size_t held() const { return _records.size(); } // records HubShip does not have yet
  uint32_t dropped() const { return _dropped; } // records given up: no more memory, or HubShip said that they are none

  void hurry(uint16_t times) { _hurry = times; } // for tests: everything that waits waits so many times shorter

private:
  struct Record { std::string channel, data; int64_t at, time; }; // at: measured when, in ms since the start. time: since 1970, 0: not given yet
  struct Ending { uint32_t id; bool ok; };
  struct Coming { uint32_t id; std::string name, args; int64_t expires; };
  struct Handler { std::string name; Command fn; };
  enum Trouble : uint8_t { NONE, NETWORK, REFUSED, AN_HOUR };

  mutable std::recursive_mutex _lock; // for everything both sides touch
  TaskHandle_t _task = nullptr;
  Settings _onSettings;
  Log _onLog;
  std::vector<Handler> _handlers;
  std::string _url, _id, _model, _version, _own, _program; // _program: the version HubShip gave this program
  uint16_t _hurry = 1;

  std::deque<Record> _records;
  std::vector<std::pair<std::string, int64_t>> _stamped; // the last time given, for each channel
  std::vector<Ending> _done;
  JsonDocument _change;
  std::string _report, _reported, _sentChange;
  JsonDocument _controls;
  std::string _can; // what can be moved, as text. _canSum: its sum (0: nothing), _told: that of what HubShip was told (1: something, but not on this URL)
  uint32_t _canSum = 0, _told = 0, _sentSum = 0;
  size_t _sentRecords = 0, _sentDone = 0;
  bool _sentState = false, _sentCan = false, _flying = false;
  uint32_t _n = 0, _dropped = 0;
  int64_t _flyingAt = 0, _ahead = 0; // _ahead: the clock of HubShip, less ours
  bool _clock = false;

  std::string _settings, _given;
  bool _fresh = false, _had = false; // settings are waiting for loop(); some were handed over before
  std::deque<Coming> _inbox;
  std::deque<std::string> _words;
  volatile bool _ready = false, _working = false, _short = false, _hurried = false, _restart = false;
  volatile uint32_t _failed = 0;
  int64_t _ownSince = 0;
  uint32_t _refused = 0, _failures = 0;

  NetworkClientSecure _tls;
  NetworkClient _plain;
  NetworkClient *_line = nullptr;
  std::string _in, _text;
  std::string _newVersion, _newUrl, _badVersion;
  int64_t _newNext = 0;
  uint32_t _newTries = 0;
  bool _trial = false;

  void say(const char *format, ...) __attribute__((format(printf, 2, 3)));
  void poke() { if (_task) xTaskNotifyGive(_task); }
  void changed();
  void describe();
  void over(JsonDocument &settings);
  bool room();
  bool idle();
  bool fetching();
  bool pending();
  void work();
  void run();
  void wait(int64_t ms);
  NetworkClient &clientFor(const std::string &url);
  Trouble ask(const std::string &url, const std::string *body, JsonDocument &answer);
  Trouble connect();
  bool line(Trouble &why);
  bool openLine();
  bool readLine(bool &any);
  bool frame(uint8_t kind, const std::string &data);
  std::string compose();
  bool answered(JsonObjectConst m);
  void take(JsonObjectConst m);
  void startProgram();
  void keepProgram();
  void fetchProgram();
  bool install();
};
