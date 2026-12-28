// A device's side of the conversation, for Arduino boards with a 32-bit processor (written for the ESP32).
// It needs a Client that speaks TLS (on the ESP32: NetworkClientSecure) and no other library: the WebSocket,
// the HTTP and the little JSON reading it needs are all in HubShip.cpp.
//
//   NetworkClientSecure net;
//   HubShipDevice device(net);
//
//   net.useBuiltinCACertBundle();                        // the root certificates that come with the board's core
//   device.onMeasure([] { device.measured("temp", readTemp()); });   // asked for once every "every" seconds
//   device.onDesired([](const char *json) { … });        // what this device should be like
//   device.onCommand("open", [](const char *args) -> const char * { …; return "ok"; });   // carried out once
//   device.onShow([](const char *json) { … });           // what to show: {"name":[["label",value],…]}
//   device.onFile("image", [](const HubShipPart &p) { …; return true; });   // a file it should have, part by part
//   device.state("door", "closed");                      // what the device is like now
//   device.event("press");                               // something that happened
//   device.begin("wss://<address>/<key>");               // or https://… to visit now and then
//
//   HubShipSide c1; device.behind("c1", c1);                 // a relay: c1 has no line of its own, and speaks through this one
//
//   void loop() { device.loop(); }                       // connected: call it often
//   if (device.visit()) { … }                            // now and then: one visit, then sleep
//
// Nothing is let go of before the hub has said that it is safe: a value until it is written down ("kept"), an event
// until the message with it was answered. So a line that drops, or a hub that is replaced, loses nothing, as long as
// there is room. A device that sleeps keeps all this where sleep does not erase it:
//
//   RTC_DATA_ATTR HubShipKeep<200, 2> kept;                  // up to 200 times of measuring, 2 values each
//   device.remember(kept);                               // before begin()
//
// No clock has to be set: everything goes out with "how many seconds ago". The hub sets the pace ("every"), and this
// follows it. When the line drops it comes back by itself, a little later each time. Nothing here allocates memory
// after the object exists. The program of an ESP32 is a file like any other: see HubShipUpdate.h.
#pragma once
#include <Arduino.h>
#include <Client.h>
#include <stddef.h>
#include <stdint.h>

// What the device says it is (User-Agent). On an address of Cloudflare's own (workers.dev) a client that says nothing
// may be turned away before the hub is asked (Cloudflare's error 1010).
#define HUBSHIP_NAME "HubShip-arduino/0.0.0"
#ifndef HUBSHIP_BUFFER
#define HUBSHIP_BUFFER 2048 // the largest message in either direction, in bytes
#endif
#define HUBSHIP_STATE 8    // parts of the State
#define HUBSHIP_COMMANDS 8 // Commands the device knows
#define HUBSHIP_EVENTS 6   // events that wait at the same time
#define HUBSHIP_SEEN 8     // Commands it remembers having carried out
#define HUBSHIP_FILES 3    // files it should have

// What must outlive a sleep. The values are laid out behind it, by HubShipKeep below.
struct HubShipStore {
  uint32_t magic;               // is there something in here, and of this size?
  uint32_t boot;                // changes when the numbers start again
  uint32_t first;               // the number of the oldest values still held
  uint32_t heard, spoke;        // up to where the hub has heard; when it last answered
  uint32_t lost;                // given up because there was no room
  uint16_t count, head;         // how many are held, and where the oldest ones are
  uint32_t every;               // the pace
  uint32_t wanted;              // a mark of the desired State last heard: the same again hurries nothing
  uint32_t seen[HUBSHIP_SEEN];      // the Commands already carried out
  uint32_t nextEvent;
  uint8_t seenAt, events;
  struct { uint32_t id, at; char type[24]; char data[104]; } event[HUBSHIP_EVENTS];
};
template <uint16_t ROOM, uint8_t SERIES> struct HubShipKeep {
  HubShipStore store;
  char names[SERIES][16];
  uint32_t rows[ROOM][1 + SERIES]; // when, and the values (as float; NaN: not measured that time)
};
// The same for numbers of more than seven digits (a meter that has counted for years: 12345678.9): twelve digits are
// kept, and each value takes twice the memory.
template <uint16_t ROOM, uint8_t SERIES> struct HubShipKeepLong {
  HubShipStore store;
  char names[SERIES][16];
  uint32_t rows[ROOM][1 + 2 * SERIES]; // when, and the values (as double)
};

// Reading what the hub sent, without a JSON library. Each works on one JSON object and one of its keys.
namespace HubShipJson {
const char *find(const char *json, const char *key); // where the value starts, or nullptr
const char *item(const char *array, int i);          // where the i-th of a list starts, or nullptr
const char *skip(const char *value);                 // just past a value
double number(const char *json, const char *key, double otherwise = 0);
bool boolean(const char *json, const char *key, bool otherwise = false);
bool text(const char *json, const char *key, char *out, size_t size);
bool textAt(const char *value, char *out, size_t size); // the text that starts here
size_t quote(const char *text, char *out, size_t size); // "text" with what JSON needs escaped; 0 if it does not fit
} // namespace HubShipJson

typedef void (*HubShipTold)(const char *json);
typedef void (*HubShipMeasure)();
typedef const char *(*HubShipCommand)(const char *args); // args is JSON ("null" if none); the answer may be nullptr

// Part of a file, for a moment: one follows the other. When at is 0 a file begins, also if another one was not through.
struct HubShipPart {
  const char *file; // its name for the hub: "x" and the MD5 of what is in it
  const uint8_t *data;
  size_t size;
  uint32_t at, of;  // where this part belongs, and how large the whole file is
  bool last() const { return at + size == of; }
};
typedef bool (*HubShipFile)(const HubShipPart &part); // false: not this file; it is not asked for again until the next start

// What one device has to say and is told. Every device has this; one behind a relay has only this, and no line.
//
//   HubShipSide c1;                                          // a device that reaches the hub only through this one
//   device.behind("c1", c1);                             // from then on c1 has the same calls as device
//   c1.measured("temp", 5);                              // came in by radio, or by wire
//
// The hub lists it by this name, and takes what it says after a person has said yes.
class HubShipSide {
public:
  HubShipSide();
  HubShipSide(const HubShipSide &) = delete;
  HubShipSide &operator=(const HubShipSide &) = delete;

  template <uint16_t ROOM, uint8_t SERIES> void remember(HubShipKeep<ROOM, SERIES> &keep) { hold(&keep.store, keep.names, &keep.rows[0][0], ROOM, SERIES); }
  template <uint16_t ROOM, uint8_t SERIES> void remember(HubShipKeepLong<ROOM, SERIES> &keep) { hold(&keep.store, keep.names, &keep.rows[0][0], ROOM, SERIES, true); }

  void onMeasure(HubShipMeasure fn) { _onMeasure = fn; }
  void onDesired(HubShipTold fn) { _onDesired = fn; }
  bool onCommand(const char *name, HubShipCommand fn);

  // What is measured within the same second belongs together, and goes out as one line of the table.
  bool measured(const char *name, double value);
  bool event(const char *type, const char *dataJson = nullptr);
  bool state(const char *key, const char *text);
  bool state(const char *key, double number);
  bool state(const char *key, long number);
  bool state(const char *key, int number) { return state(key, (long)number); }
  bool state(const char *key, bool yes) { return stateJson(key, yes ? "true" : "false"); }
  bool stateJson(const char *key, const char *json); // anything else, already JSON

  uint32_t every() const { return _s->every; }   // the pace the hub set, in seconds
  uint16_t waiting() const { return _s->count; } // values the hub has not written down yet
  bool settled() const;                          // has the hub heard all there is to say?

protected:
  friend class HubShipDevice;
  int64_t _hub = 0; // the hub's clock less ours, in seconds (0: not told yet)
  uint32_t _msg = 0, _sentRows = 0; // the message this was last part of, and the last values in it
  struct { char key[16]; char value[48]; bool told, sent; } _state[HUBSHIP_STATE];
  struct { const char *name; HubShipCommand fn; } _handlers[HUBSHIP_COMMANDS];
  uint8_t _states = 0, _known = 0, _sentEvents = 0;
  bool _touched = false; // a part of the State changed since this was last cleared
  bool _left = false, _more = false; // _left: not all of it fitted. _more: there is something to say at once
  size_t _sentDone = 0;
  char _done[320];
  HubShipMeasure _onMeasure = nullptr;
  HubShipTold _onDesired = nullptr, _onShow = nullptr;
  const char *_name = nullptr; // behind a relay: its name there
  HubShipSide *_next = nullptr;

  HubShipKeep<64, 4> _own;
  HubShipStore *_s = nullptr;
  char (*_names)[16] = nullptr;
  uint32_t *_rows = nullptr;
  uint16_t _room = 0;
  uint8_t _series = 0;
  bool _long = false; // values as double

  void hold(HubShipStore *store, char (*names)[16], uint32_t *rows, uint16_t room, uint8_t series, bool wide = false);
  uint32_t *rowAt(uint32_t number) { return _rows + (size_t)((_s->head + (number - _s->first)) % _room) * (1 + (_long ? 2 : 1) * _series); }
  double valueAt(const uint32_t *row, uint8_t k) const;
  void setAt(uint32_t *row, uint8_t k, double value);
  void again();
  void tell(char *out, size_t room, size_t &at, uint32_t msg, bool stays, bool half);
  bool take(char *json);
  void told(const char *json, const char *key, HubShipTold fn);
  bool run(uint32_t id, const char *command);
  void done(uint32_t id, const char *result);
};

class HubShipDevice : public HubShipSide {
public:
  explicit HubShipDevice(Client &net);

  bool begin(const char *address); // wss://… stays connected, https://… visits now and then
  // A device that has no key of its own yet, with an address that lets many join. chip: something that stays the same
  // for this very device. Writes the key into key (at least 80 bytes): keep it. Call it before begin().
  bool join(const char *address, const char *chip, char *key, size_t size);
  // A relay: side speaks through this device, and the hub knows it by this name. Up to 50; both must last.
  bool behind(const char *name, HubShipSide &side);
  void pace(uint32_t seconds) { if (seconds) _s->every = seconds; } // until the hub says otherwise

  void onShow(HubShipTold fn) { _onShow = fn; }
  // A file: whenever the device should have another one under this key, { "image": "x…" }, than its State says, it is
  // fetched. When the last part was taken, the State says so. Whoever keeps the file over a restart says at the
  // start which one it is: device.state("image", "x…").
  bool onFile(const char *key, HubShipFile fn);
  const char *file(const char *key) const; // the one it should have, as last told ("": none)

  void loop();                    // connected: reads what came, sends when it is time, comes back after a drop
  void flush() { _soon = true; }  // send at the next loop(), without waiting for the pace
  bool connected() const { return _open; }
  bool heard() const { return _hub != 0; } // has the hub answered since the start?
  bool settled() const;           // has the hub heard all there is to say, also for those behind this one?
  bool visit();                   // now and then: measures, sends, takes the answer; true if the hub answered
  uint32_t wait() const { return _away; }      // after visit(): how long to stay away, in seconds
  const char *problem() const { return _problem; } // the last trouble, in words ("" if none)
  uint16_t closed() const { return _code; }    // why the line dropped last (a WebSocket close code)

private:
  Client &_net;
  char _host[96], _path[192];
  uint16_t _port = 443;
  bool _stays = true, _open = false, _awaiting = false, _soon = false, _skipping = false;
  char _rx[HUBSHIP_BUFFER], _tx[HUBSHIP_BUFFER + 16];
  size_t _have = 0;
  uint32_t _away = 60, _back = 1, _sentAt = 0, _beatAt = 0, _nextTry = 0;
  uint32_t _taken = 0, _since = 0; // how long to stay away after another line came with this key; since when this line holds
  uint16_t _code = 0;
  const char *_problem = "";
  struct { const char *key; HubShipFile fn; char id[34]; uint32_t at; bool open; } _file[HUBSHIP_FILES];
  uint8_t _files = 0, _parts = 0; // _parts: of a file, asked for and not here yet
  HubShipSide *_first = nullptr, *_turn = nullptr;            // those behind this one; whose turn it is
  uint8_t _sides = 0, _due = 0, _inside = 0, _most = 255; // how many; still to come this time; in the last message; at most

  bool address(const char *address);
  size_t compose();
  bool take(char *json);
  bool fewer();
  void again();
  void measure();
  void files(const char *desired);
  bool hand(uint8_t i, const uint8_t *data, size_t size, uint32_t of);
  void part(const char *json);
  bool fetch(uint8_t i);
  bool readBytes(uint8_t *to, size_t n, uint32_t ms);
  bool readLine(char *to, size_t size, uint32_t ms);
  bool readInto(size_t n);
  bool frame(uint8_t opcode, size_t len);
  void readFrame();
  void connect();
  void beat();
  void say();
  void drop(uint16_t code);
  int post(size_t len);
  int head(long &length, bool &chunked);
};
