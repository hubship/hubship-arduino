// See HubShip.h for what this is. The order here: reading JSON, what the device gathers, what comes back, files,
// the connection that stays open (WebSocket), the visit now and then (HTTP).
#include "HubShip.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#if defined(ARDUINO_ARCH_ESP32)
#include <esp_random.h>
#include <esp_rtc_time.h>
#endif

static_assert(HUBSHIP_BUFFER >= 2048, "HUBSHIP_BUFFER must hold everything a device can gather: 2048 bytes or more");

// ---- reading JSON ----
namespace {
const char *blank(const char *p) {
  while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
  return p;
}
const char *pastString(const char *p) { // p is at the opening quote
  for (p++; *p && *p != '"'; p++)
    if (*p == '\\' && p[1]) p++;
  return *p ? p + 1 : p;
}
int hex4(const char *p) {
  int v = 0;
  for (int i = 0; i < 4; i++) {
    char c = p[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return -1;
    v = v * 16 + d;
  }
  return v;
}
void put(char *out, size_t room, size_t &at, const char *format, ...) {
  if (at >= room) return;
  va_list args;
  va_start(args, format);
  int n = vsnprintf(out + at, room - at + 1, format, args);
  va_end(args);
  at = n < 0 || at + n > room ? room : at + n;
}
/** Tenths of a second, evenly, also while the device sleeps; setting the time of day does not change it. */
uint32_t tenths() {
#if defined(ARDUINO_ARCH_ESP32)
  return (uint32_t)(esp_rtc_get_time_us() / 100000ULL) + 1;
#else
  static uint32_t last = 0, over = 0; // millis() starts again after 49 days
  uint32_t now = millis();
  if (now < last) over++;
  last = now;
  return (uint32_t)((((uint64_t)over << 32) | now) / 100) + 1;
#endif
}
uint32_t chance() {
#if defined(ARDUINO_ARCH_ESP32)
  return esp_random();
#else
  return (uint32_t)random(1, 0x7fffffff);
#endif
}
float asFloat(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }
uint32_t asBits(float f) { uint32_t bits; memcpy(&bits, &f, 4); return bits; }
const uint32_t MAGIC = 0x48554235; // changes with the layout of HubShipStore
const uint8_t PARTS = 8;            // of a file, for one question
} // namespace

const char *HubShipJson::skip(const char *p) {
  p = blank(p);
  if (*p == '"') return pastString(p);
  if (*p == '{' || *p == '[') {
    int depth = 0;
    while (*p) {
      if (*p == '"') { p = pastString(p); continue; }
      if (*p == '{' || *p == '[') depth++;
      else if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
      p++;
    }
    return p;
  }
  while (*p && !strchr(",}] \n\r\t", *p)) p++;
  return p;
}

const char *HubShipJson::find(const char *json, const char *key) {
  if (!json) return nullptr;
  const char *p = blank(json);
  if (*p != '{') return nullptr;
  p = blank(p + 1);
  size_t n = strlen(key);
  while (*p == '"') {
    const char *end = pastString(p);
    bool match = (size_t)(end - p) == n + 2 && !strncmp(p + 1, key, n);
    p = blank(end);
    if (*p != ':') return nullptr;
    p = blank(p + 1);
    if (match) return p;
    p = blank(skip(p));
    if (*p != ',') return nullptr;
    p = blank(p + 1);
  }
  return nullptr;
}

const char *HubShipJson::item(const char *array, int i) {
  if (!array) return nullptr;
  const char *p = blank(array);
  if (*p != '[') return nullptr;
  for (p = blank(p + 1); *p && *p != ']'; p = blank(p + 1)) {
    if (!i--) return p;
    p = blank(skip(p));
    if (*p != ',') return nullptr;
  }
  return nullptr;
}

double HubShipJson::number(const char *json, const char *key, double otherwise) {
  const char *v = find(json, key);
  return v && (*v == '-' || (*v >= '0' && *v <= '9')) ? strtod(v, nullptr) : otherwise;
}

bool HubShipJson::boolean(const char *json, const char *key, bool otherwise) {
  const char *v = find(json, key);
  if (v && !strncmp(v, "true", 4)) return true;
  if (v && !strncmp(v, "false", 5)) return false;
  return otherwise;
}

bool HubShipJson::text(const char *json, const char *key, char *out, size_t size) { return textAt(find(json, key), out, size); }

bool HubShipJson::textAt(const char *p, char *out, size_t size) {
  if (!p || *p != '"' || !size) return false;
  size_t at = 0;
  for (p++; *p && *p != '"'; p++) {
    uint32_t c = (uint8_t)*p;
    if (c == '\\') {
      p++;
      switch (*p) {
        case 'n': c = '\n'; break;
        case 't': c = '\t'; break;
        case 'r': c = '\r'; break;
        case 'b': c = '\b'; break;
        case 'f': c = '\f'; break;
        case 'u': {
          int hi = hex4(p + 1);
          if (hi < 0) return false;
          p += 4;
          c = hi;
          if (hi >= 0xD800 && hi < 0xDC00 && p[1] == '\\' && p[2] == 'u') { // two halves of one character
            int lo = hex4(p + 3);
            if (lo >= 0xDC00 && lo < 0xE000) { c = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
          }
          break;
        }
        case 0: return false;
        default: c = (uint8_t)*p; // \" \\ \/
      }
      // as UTF-8
      char u[4];
      size_t n = 0;
      if (c < 0x80) u[n++] = c;
      else if (c < 0x800) { u[n++] = 0xC0 | (c >> 6); u[n++] = 0x80 | (c & 0x3F); }
      else if (c < 0x10000) { u[n++] = 0xE0 | (c >> 12); u[n++] = 0x80 | ((c >> 6) & 0x3F); u[n++] = 0x80 | (c & 0x3F); }
      else { u[n++] = 0xF0 | (c >> 18); u[n++] = 0x80 | ((c >> 12) & 0x3F); u[n++] = 0x80 | ((c >> 6) & 0x3F); u[n++] = 0x80 | (c & 0x3F); }
      if (at + n >= size) return false;
      memcpy(out + at, u, n);
      at += n;
      continue;
    }
    if (at + 1 >= size) return false;
    out[at++] = c;
  }
  out[at] = 0;
  return *p == '"';
}

size_t HubShipJson::quote(const char *text, char *out, size_t size) {
  size_t at = 0;
  if (size < 3) return 0;
  out[at++] = '"';
  for (const uint8_t *p = (const uint8_t *)text; *p; p++) {
    if (at + 8 >= size) return 0; // room for the longest escape, the closing quote and the end
    if (*p == '"' || *p == '\\') { out[at++] = '\\'; out[at++] = *p; }
    else if (*p < 0x20) at += snprintf(out + at, 7, "\\u%04x", *p);
    else out[at++] = *p;
  }
  out[at++] = '"';
  out[at] = 0;
  return at;
}

// ---- what the device gathers ----
HubShipSide::HubShipSide() {
  _done[0] = 0;
  memset((void *)&_own, 0, sizeof _own);
  remember(_own);
}

HubShipDevice::HubShipDevice(Client &net) : _net(net) { _host[0] = _path[0] = 0; }

// The store may hold what was in it before the sleep; or nothing yet; or something of another size (a new program).
void HubShipSide::hold(HubShipStore *store, char (*names)[16], uint32_t *rows, uint16_t room, uint8_t series, bool wide) {
  uint32_t magic = MAGIC ^ ((uint32_t)room << 8) ^ series ^ (wide ? 0x80000000u : 0);
  _s = store; _names = names; _rows = rows; _room = room; _series = series; _long = wide;
  if (_s->magic == magic) return;
  memset((void *)_s, 0, sizeof *_s);
  memset(names, 0, (size_t)series * 16);
  _s->magic = magic;
  _s->boot = (chance() & 0x7fffffff) | 1;
  _s->first = 1;
  _s->every = 60;
  _sentRows = 0;
}

bool HubShipDevice::address(const char *address) {
  const char *p;
  if (!strncmp(address, "wss://", 6)) { _stays = true; _port = 443; p = address + 6; }
  else if (!strncmp(address, "https://", 8)) { _stays = false; _port = 443; p = address + 8; }
  else if (!strncmp(address, "ws://", 5)) { _stays = true; _port = 80; p = address + 5; }   // only a hub on your own desk
  else if (!strncmp(address, "http://", 7)) { _stays = false; _port = 80; p = address + 7; } // answers without TLS
  else { _problem = "the address starts with wss:// or https://"; return false; }
  size_t n = strcspn(p, ":/");
  if (!n || n >= sizeof _host) { _problem = "the address has no host"; return false; }
  memcpy(_host, p, n);
  _host[n] = 0;
  p += n;
  if (*p == ':') { _port = (uint16_t)strtoul(p + 1, nullptr, 10); p += strcspn(p, "/"); }
  if (*p != '/' || strlen(p) >= sizeof _path) { _problem = "the address has no key"; return false; }
  strcpy(_path, p);
  _problem = "";
  return true;
}

bool HubShipDevice::begin(const char *to) {
  _nextTry = millis();
  return address(to);
}

bool HubShipSide::onCommand(const char *name, HubShipCommand fn) {
  if (_known >= HUBSHIP_COMMANDS) return false;
  _handlers[_known].name = name; // kept by pointer: give it a name that lasts (a literal)
  _handlers[_known++].fn = fn;
  return true;
}

bool HubShipDevice::onFile(const char *key, HubShipFile fn) {
  if (_files >= HUBSHIP_FILES) return false;
  _file[_files].key = key;
  _file[_files].fn = fn;
  _file[_files].id[0] = 0;
  _file[_files++].open = false;
  return true;
}

const char *HubShipDevice::file(const char *key) const {
  for (uint8_t i = 0; i < _files; i++) if (!strcmp(_file[i].key, key)) return _file[i].id;
  return "";
}

bool HubShipSide::stateJson(const char *key, const char *json) {
  if (!*key || strlen(key) >= sizeof _state[0].key || strlen(json) >= sizeof _state[0].value) return false;
  uint8_t i = 0;
  while (i < _states && strcmp(_state[i].key, key)) i++;
  if (i == _states) {
    if (_states >= HUBSHIP_STATE) return false;
    strcpy(_state[_states].key, key);
    _state[_states].value[0] = 0;
    _state[_states++].told = false;
  }
  if (strcmp(_state[i].value, json)) { strcpy(_state[i].value, json); _state[i].told = _state[i].sent = false; _touched = true; }
  return true;
}
bool HubShipSide::state(const char *key, const char *text) {
  char v[sizeof _state[0].value];
  return HubShipJson::quote(text, v, sizeof v) && stateJson(key, v);
}
bool HubShipSide::state(const char *key, double number) {
  char v[32];
  if (isfinite(number)) snprintf(v, sizeof v, "%.10g", number); else strcpy(v, "null");
  return stateJson(key, v);
}
bool HubShipSide::state(const char *key, long number) {
  char v[24];
  snprintf(v, sizeof v, "%ld", number);
  return stateJson(key, v);
}

double HubShipSide::valueAt(const uint32_t *row, uint8_t k) const {
  if (!_long) return asFloat(row[1 + k]);
  double v;
  memcpy(&v, row + 1 + 2 * k, sizeof v);
  return v;
}
void HubShipSide::setAt(uint32_t *row, uint8_t k, double value) {
  if (_long) memcpy(row + 1 + 2 * k, &value, sizeof value); else row[1 + k] = asBits((float)value);
}

bool HubShipSide::measured(const char *name, double value) {
  if (!*name || strlen(name) >= sizeof _names[0] || !isfinite(value)) return false;
  uint8_t i = 0;
  while (i < _series && _names[i][0] && strcmp(_names[i], name)) i++;
  if (i == _series) return false; // more names than there is room for
  if (!_names[i][0]) strcpy(_names[i], name);
  uint32_t now = tenths();
  // Together with what was measured a moment ago, unless that has been sent already.
  uint32_t last = _s->first + _s->count - 1, *row = _s->count && last > _s->heard ? rowAt(last) : nullptr;
  if (!row || last <= _sentRows || now - row[0] >= 10 || !isnan(valueAt(row, i))) {
    if (_s->count == _room) { _s->head = (_s->head + 1) % _room; _s->first++; _s->count--; _s->lost++; } // the oldest goes
    row = rowAt(_s->first + _s->count++);
    row[0] = now;
    for (uint8_t k = 0; k < _series; k++) setAt(row, k, NAN);
  }
  setAt(row, i, value);
  return true;
}

bool HubShipSide::event(const char *type, const char *dataJson) {
  auto &e = _s->event[0];
  if (!*type || strlen(type) >= sizeof e.type || strpbrk(type, "\"\\") || (dataJson && strlen(dataJson) >= sizeof e.data)) return false;
  if (_s->events == HUBSHIP_EVENTS) { memmove(&_s->event[0], &_s->event[1], sizeof e * (HUBSHIP_EVENTS - 1)); _s->events--; if (_sentEvents) _sentEvents--; } // the oldest goes
  auto &n = _s->event[_s->events++];
  n.id = ++_s->nextEvent;
  n.at = tenths();
  strcpy(n.type, type);
  strcpy(n.data, dataJson ? dataJson : "");
  return true;
}

// Its part of a message, up to room. What does not fit waits for the next message. Nothing is let go of here: take()
// does that, when the answer to this message has come. half: the values leave room for others.
void HubShipSide::tell(char *out, size_t room, size_t &at, uint32_t msg, bool stays, bool half) {
  uint32_t now = tenths();
  _msg = msg;
  _left = _more = false;
  _sentEvents = 0;
  _sentDone = 0;
  room--; // the bracket at the end
  if (_name && !_s->spoke) { // nobody has said yes to it so far: only that it is there
    for (uint8_t i = 0; i < _states; i++) _state[i].sent = false;
    _left = true;
    return put(out, room + 1, at, "{\"msg\":%lu}", (unsigned long)msg);
  }
  put(out, room, at, "{\"msg\":%lu,\"boot\":%lu", (unsigned long)msg, (unsigned long)_s->boot);
  bool any = false;
  for (uint8_t i = 0; i < _states; i++) {
    auto &s = _state[i];
    s.sent = !s.told && at + strlen(s.key) + strlen(s.value) + 16 <= room;
    if (!s.told && !s.sent) _left = true;
    if (!s.sent) continue;
    put(out, room, at, "%s\"%s\":%s", any ? "," : ",\"state\":{", s.key, s.value);
    any = true;
  }
  if (any) put(out, room, at, "}");
  for (; _sentEvents < _s->events; _sentEvents++) {
    auto &e = _s->event[_sentEvents];
    if (at + strlen(e.type) + strlen(e.data) + 72 > room) { _left = true; break; }
    put(out, room, at, "%s{\"id\":%lu,\"type\":\"%s\",\"ago\":%.1f", _sentEvents ? "," : ",\"events\":[", (unsigned long)e.id, e.type, (now - e.at) / 10.0);
    if (e.data[0]) put(out, room, at, ",\"data\":%s", e.data);
    put(out, room, at, "}");
  }
  if (_sentEvents) put(out, room, at, "]");
  if (_done[0]) {
    if (at + strlen(_done) + 10 <= room) { _sentDone = strlen(_done); put(out, room, at, ",\"done\":[%s]", _done); } else _left = true;
  }
  // Values: from the first one the hub has not heard, as many as fit into what is left.
  uint32_t from = _s->heard + 1 > _s->first ? _s->heard + 1 : _s->first, n = _s->first + _s->count - from;
  uint8_t used = 0;
  while (used < _series && _names[used][0]) used++;
  size_t head = 140 + 24 * used, one = 12 + (_long ? 20 : 14) * used, space = half ? (room - at) / 2 : room - at;
  if (space < head + one) space = room - at;
  uint32_t most = space > head ? (space - head) / one : 0;
  if (n && !most && head + one + 64 < HUBSHIP_BUFFER) _left = true;
  if (n > most) n = most;
  if (n) {
    put(out, room, at, ",\"n\":%lu,\"have\":%lu", (unsigned long)from, (unsigned long)_s->first);
    if (!stays && _s->spoke) put(out, room, at, ",\"spoke\":%.1f", (now - _s->spoke) / 10.0); // a clock that runs slow in sleep is set right by this
    if (_s->count >= _room - _room / 4) put(out, room, at, ",\"full\":true");
    for (uint32_t i = 0; i < n; i++) put(out, room, at, "%s%.1f", i ? "," : ",\"rows\":{\"ago\":[", (now - rowAt(from + i)[0]) / 10.0);
    for (uint8_t k = 0; k < used; k++) {
      put(out, room, at, "],\"%s\":[", _names[k]);
      for (uint32_t i = 0; i < n; i++) {
        double v = valueAt(rowAt(from + i), k);
        if (isnan(v)) put(out, room, at, "%snull", i ? "," : ""); else put(out, room, at, _long ? "%s%.12g" : "%s%.7g", i ? "," : "", v);
      }
    }
    put(out, room, at, "]}");
    _sentRows = from + n - 1;
  }
  put(out, room + 1, at, "}");
}

/** A new line, or a hub that may have forgotten: say all of the State once more. */
void HubShipSide::again() { for (uint8_t i = 0; i < _states; i++) _state[i].told = false; }
void HubShipDevice::again() {
  HubShipSide::again();
  for (HubShipSide *s = _first; s; s = s->_next) s->again();
  _due = 0;
}

bool HubShipDevice::behind(const char *name, HubShipSide &side) {
  if (!*name || strlen(name) > 40 || _sides >= 50 || side._name || &side == this) return false;
  for (const char *p = name; *p; p++) if (*p == '"' || *p == '\\' || (uint8_t)*p < 0x20) return false;
  HubShipSide **end = &_first;
  for (; *end; end = &(*end)->_next) if (!strcmp((*end)->_name, name)) return false;
  side._name = name; // kept by pointer, like the side itself
  side._next = nullptr;
  *end = &side;
  if (!_turn) _turn = _first;
  _sides++;
  return true;
}

void HubShipDevice::measure() {
  if (_onMeasure) _onMeasure();
  for (HubShipSide *s = _first; s; s = s->_next) if (s->_onMeasure) s->_onMeasure();
  _due = _sides;
}

// What goes out next: this device, and as many of those behind it as fit. The others follow at once, in the next
// messages. It is written after the first 16 bytes of _tx, which are left free for the WebSocket's own header.
size_t HubShipDevice::compose() {
  char *out = _tx + 16;
  size_t room = HUBSHIP_BUFFER - 1, at = 0;
  bool wants = false;
  for (uint8_t i = 0; i < _files; i++) if (_stays && !_parts && _file[i].open) wants = true;
  tell(out, room - (wants ? 120 : 0), at, _msg + 1, _stays, _sides > 0);
  at--; // the bracket: there may be more
  for (uint8_t i = 0; wants && !_parts && i < _files; i++) { // more of a file: as large as one message may be
    if (!_file[i].open) continue;
    _parts = PARTS;
    put(out, room, at, ",\"want\":{\"file\":\"%s\",\"from\":%lu,\"size\":%u,\"parts\":%u}", _file[i].id, (unsigned long)_file[i].at, (unsigned)((HUBSHIP_BUFFER - 128) / 4 * 3), PARTS);
  }
  if (!_due) _due = _sides;
  _inside = 0;
  while (_due && _inside < _most && at + strlen(_turn->_name) + 80 < room) {
    put(out, room, at, "%s\"%s\":", _inside ? "," : ",\"from\":{", _turn->_name);
    _turn->tell(out, room - 2, at, _msg, _stays, _due > 1);
    _turn = _turn->_next ? _turn->_next : _first;
    _due--;
    _inside++;
  }
  put(out, room, at, _inside ? "}}" : "}");
  return at;
}

// The answer was larger than HUBSHIP_BUFFER: ask for fewer of those behind this one at a time.
bool HubShipDevice::fewer() {
  if (_inside < 2) return false;
  _most = _inside / 2;
  _due = _sides;
  _problem = "";
  return true;
}

// ---- what comes back, by either road ----
void HubShipSide::told(const char *json, const char *key, HubShipTold fn) {
  char *v = (char *)HubShipJson::find(json, key);
  if (!v || *v != '{' || !fn) return;
  char *end = (char *)HubShipJson::skip(v), kept = *end;
  *end = 0; // the callback gets a string of its own, for a moment
  fn(v);
  *end = kept;
}

// Returns true if something should be sent at once: a Command was carried out, or there is more than one message holds.
bool HubShipSide::take(char *json) {
  bool more = false;
  uint32_t msg = (uint32_t)HubShipJson::number(json, "msg", 0);
  if (msg && msg == _msg) {
    for (uint8_t i = 0; i < _states; i++) if (_state[i].sent) { _state[i].told = true; _state[i].sent = false; }
    if (_sentEvents) { _s->events -= _sentEvents; memmove(&_s->event[0], &_s->event[_sentEvents], sizeof _s->event[0] * _s->events); }
    size_t left = strlen(_done);
    if (_sentDone) memmove(_done, _done + _sentDone + (left > _sentDone ? 1 : 0), left - _sentDone + (left > _sentDone ? 0 : 1));
    _sentEvents = 0;
    _sentDone = 0;
    _s->spoke = tenths();
    more = _s->events || _done[0] || _left;
  }
  if (HubShipJson::find(json, "ack")) { // the hub's word counts, also when it goes back: then it has forgotten what it only heard
    uint32_t heard = (uint32_t)HubShipJson::number(json, "ack"), kept = (uint32_t)HubShipJson::number(json, "kept");
    _s->heard = heard;
    for (; _s->count && _s->first <= kept; _s->first++, _s->count--) _s->head = (_s->head + 1) % _room;
    if (_s->first + _s->count - 1 > heard && _s->count) more = true;
  }
  double time = HubShipJson::number(json, "time", 0), every = HubShipJson::number(json, "every", 0);
  if (time > 0) _hub = (int64_t)time - (int64_t)(tenths() / 10);
  if (every >= 1) _s->every = (uint32_t)every;
  // A device that has just made itself what was asked for says so at once: whoever asked is waiting to see it. Only
  // when something else is asked for than before: the same thing heard again (every visit brings it) hurries nothing.
  const char *want = HubShipJson::find(json, "desired");
  if (want && *want == '{') {
    uint32_t h = 2166136261u;
    for (const char *p = want, *end = HubShipJson::skip(want); p < end; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    _touched = false;
    told(json, "desired", _onDesired);
    if (h != _s->wanted && _touched) more = true;
    _s->wanted = h;
  }
  told(json, "show", _onShow);
  const char *list = HubShipJson::find(json, "commands");
  for (int i = 0; const char *c = HubShipJson::item(list, i); i++) {
    uint32_t id = (uint32_t)HubShipJson::number(c, "id", 0);
    if (id && run(id, c)) more = true;
  }
  return more;
}

bool HubShipDevice::take(char *json) {
  if (HubShipJson::number(json, "msg", 0) > 0) _awaiting = false;
  files(HubShipJson::find(json, "desired"));
  bool more = HubShipSide::take(json);
  const char *from = HubShipJson::find(json, "from");
  for (HubShipSide *s = from ? _first : nullptr; s; s = s->_next) {
    char *one = (char *)HubShipJson::find(from, s->_name);
    s->_hub = _hub; // the time is said once, for all
    if (one && s->take(one)) s->_more = true;
  }
  if (_inside && _due) more = true; // the others are waiting for their turn
  for (HubShipSide *s = _first; s && !_due; s = s->_next) if (s->_more) more = true;
  part(HubShipJson::find(json, "part"));
  for (uint8_t i = 0; _stays && !_parts && i < _files; i++) if (_file[i].open) more = true;
  return more;
}

bool HubShipSide::settled() const {
  if (_s->events || _done[0] || (_s->count && _s->first + _s->count - 1 > _s->heard)) return false;
  for (uint8_t i = 0; i < _states; i++) if (!_state[i].told) return false;
  return true;
}
bool HubShipDevice::settled() const {
  for (HubShipSide *s = _first; s; s = s->_next) if (s->_s->spoke && !s->settled()) return false; // not the ones nobody said yes to
  return !_awaiting && HubShipSide::settled();
}

// ---- files ----
// What it should have, against what it says it has.
void HubShipDevice::files(const char *desired) {
  if (!desired) return;
  for (uint8_t i = 0; i < _files; i++) {
    char id[34], have[34] = "";
    if (!HubShipJson::text(desired, _file[i].key, id, sizeof id) || id[0] != 'x' || strlen(id) != 33) id[0] = 0;
    if (!strcmp(id, _file[i].id)) continue; // told before: under way, there, or not taken
    strcpy(_file[i].id, id);
    for (uint8_t k = 0; k < _states; k++) if (!strcmp(_state[k].key, _file[i].key)) HubShipJson::textAt(_state[k].value, have, sizeof have);
    _file[i].at = 0;
    _file[i].open = id[0] && strcmp(id, have);
  }
}

// Hands a part on. Returns true if there is more to come.
bool HubShipDevice::hand(uint8_t i, const uint8_t *data, size_t size, uint32_t of) {
  auto &f = _file[i];
  HubShipPart p = {f.id, data, size, f.at, of};
  f.at += size;
  if (!f.fn(p)) f.open = false;
  else if (p.last()) { f.open = false; _soon = state(f.key, f.id); }
  return f.open;
}

// {"file":"x…","from":0,"of":100000,"data":"<base64>"}, over the open line. It is read where it lies.
void HubShipDevice::part(const char *json) {
  if (!json) return;
  char id[34];
  bool gone = HubShipJson::boolean(json, "gone");
  uint32_t from = (uint32_t)HubShipJson::number(json, "from"), of = (uint32_t)HubShipJson::number(json, "of");
  uint8_t *data = (uint8_t *)HubShipJson::find(json, "data"), *to = data;
  size_t size = data && *data == '"' ? strcspn((const char *)data + 1, "=\"") * 3 / 4 : 0;
  if (_parts) _parts--;
  if (gone || from + size >= of) _parts = 0; // the last one of this question
  if (!HubShipJson::text(json, "file", id, sizeof id)) return;
  for (uint8_t i = 0; i < _files; i++) {
    auto &f = _file[i];
    if (!f.open || strcmp(f.id, id)) continue;
    if (gone) { f.open = false; _problem = "the file is gone"; continue; }
    if (!size || from != f.at) continue;
    uint32_t v = 0;
    size_t n = 0;
    for (const uint8_t *c = data + 1; to < data + size; c++) {
      v = v << 6 | (*c >= 'a' ? *c - 'a' + 26 : *c >= 'A' ? *c - 'A' : *c >= '0' ? *c - '0' + 52 : *c == '+' ? 62 : 63);
      if (++n % 4 != 1) *to++ = (uint8_t)(v >> (6 - 2 * ((n - 1) % 4)));
    }
    hand(i, data, size, of);
    return; // what lay there has been written over
  }
}

bool HubShipSide::run(uint32_t id, const char *command) {
  // The same Command may arrive twice (the line dropped before the answer got through): act once, answer again.
  for (uint8_t i = 0; i < HUBSHIP_SEEN; i++)
    if (_s->seen[i] == id) { done(id, nullptr); return true; }
  _s->seen[_s->seenAt++ % HUBSHIP_SEEN] = id;
  double expires = HubShipJson::number(command, "expires", 0);
  if (_hub && expires > 0 && expires < (double)(_hub + tenths() / 10)) return false; // too late to mean anything
  char name[44];
  if (!HubShipJson::text(command, "name", name, sizeof name)) name[0] = 0;
  const char *result = "no such command";
  for (uint8_t i = 0; i < _known; i++) {
    if (strcmp(_handlers[i].name, name)) continue;
    char *args = (char *)HubShipJson::find(command, "args");
    if (!args) { result = _handlers[i].fn("null"); break; }
    char *end = (char *)HubShipJson::skip(args), kept = *end;
    *end = 0;
    result = _handlers[i].fn(args);
    *end = kept;
    break;
  }
  done(id, result);
  return true;
}

void HubShipSide::done(uint32_t id, const char *result) {
  char one[160], q[120];
  if (result && HubShipJson::quote(result, q, sizeof q)) snprintf(one, sizeof one, "{\"id\":%lu,\"result\":%s}", (unsigned long)id, q);
  else snprintf(one, sizeof one, "{\"id\":%lu}", (unsigned long)id);
  size_t have = strlen(_done), n = strlen(one);
  if (have + n + 2 > sizeof _done) return; // no room now: the hub sends the Command again, and it is answered then
  if (have) _done[have++] = ',';
  strcpy(_done + have, one);
}

// ---- reading from the line ----
bool HubShipDevice::readBytes(uint8_t *to, size_t n, uint32_t ms) {
  uint32_t from = millis();
  size_t got = 0;
  while (got < n) {
    if (_net.available() > 0) {
      int r = to ? _net.read(to + got, n - got) : _net.read((uint8_t *)_tx, n - got < 16 ? n - got : 16); // to == nullptr: thrown away
      if (r > 0) { got += r; continue; }
    }
    if (!_net.connected() && _net.available() <= 0) return false;
    if (millis() - from > ms) return false;
    delay(1);
  }
  return true;
}

bool HubShipDevice::readLine(char *to, size_t size, uint32_t ms) {
  size_t at = 0;
  uint8_t c;
  for (;;) {
    if (!readBytes(&c, 1, ms)) return false;
    if (c == '\n') break;
    if (c != '\r' && at + 1 < size) to[at++] = c; // a line longer than the room is cut, not refused
  }
  to[at] = 0;
  return true;
}

// n more bytes of an answer, after what _rx already holds. What does not fit is read and thrown away.
bool HubShipDevice::readInto(size_t n) {
  if (!_skipping && _have + n < HUBSHIP_BUFFER) {
    if (!readBytes((uint8_t *)_rx + _have, n, 10000)) return false;
    _have += n;
    return true;
  }
  _skipping = true;
  return readBytes(nullptr, n, 10000);
}

// ---- connected: a WebSocket, as little of it as a device needs ----
// One frame out. The payload is already at _tx + 16; a client must mask what it sends.
bool HubShipDevice::frame(uint8_t opcode, size_t len) {
  uint8_t *body = (uint8_t *)_tx + 16, mask[4];
  for (uint8_t i = 0; i < 4; i++) mask[i] = (uint8_t)random(256);
  for (size_t i = 0; i < len; i++) body[i] ^= mask[i & 3];
  uint8_t *head = body - (len < 126 ? 6 : 8);
  head[0] = 0x80 | opcode;
  if (len < 126) { head[1] = 0x80 | (uint8_t)len; memcpy(head + 2, mask, 4); }
  else { head[1] = 0x80 | 126; head[2] = (uint8_t)(len >> 8); head[3] = (uint8_t)len; memcpy(head + 4, mask, 4); }
  size_t total = (size_t)(body - head) + len;
  return _net.write(head, total) == total;
}

void HubShipDevice::readFrame() {
  uint8_t h[8], mask[4] = {0, 0, 0, 0};
  if (!readBytes(h, 2, 3000)) return drop(1006);
  bool fin = h[0] & 0x80, masked = h[1] & 0x80;
  uint8_t op = h[0] & 0x0F;
  uint32_t len = h[1] & 0x7F;
  if (len == 126) {
    if (!readBytes(h, 2, 3000)) return drop(1006);
    len = ((uint32_t)h[0] << 8) | h[1];
  } else if (len == 127) {
    if (!readBytes(h, 8, 3000)) return drop(1006);
    if (h[0] | h[1] | h[2] | h[3]) return drop(1009);
    len = ((uint32_t)h[4] << 24) | ((uint32_t)h[5] << 16) | ((uint32_t)h[6] << 8) | h[7];
  }
  if (masked && !readBytes(mask, 4, 3000)) return drop(1006);

  if (op >= 8) { // ping, pong, close: short by rule
    uint8_t c[125];
    if (len > 125 || !readBytes(c, len, 3000)) return drop(1002);
    for (uint32_t i = 0; i < len; i++) c[i] ^= mask[i & 3];
    if (op == 9) { memcpy(_tx + 16, c, len); if (!frame(0xA, len)) drop(1006); }
    else if (op == 8) drop(len >= 2 ? (uint16_t)((c[0] << 8) | c[1]) : 1005);
    return;
  }
  if (op != 0) { _have = 0; _skipping = false; } // a new message; op 0 carries on the one before
  size_t from = _have;
  if (!readInto(len)) return drop(1006);
  if (!_skipping)
    for (uint32_t i = 0; i < len; i++) _rx[from + i] ^= mask[i & 3];
  if (!fin) return;
  if (_skipping) {
    if (_awaiting && fewer()) { _awaiting = false; _soon = true; }
    else _problem = "a message was larger than HUBSHIP_BUFFER";
  }
  else {
    _rx[_have] = 0;
    if (take(_rx)) _soon = true;
  }
  _have = 0;
  _skipping = false;
}

// Cloudflare itself may answer before the hub is asked, and not in the hub's words. 429 with no time to wait in it: the
// free requests of the day are used up (its error 1027; they come back at 00:00 UTC). 403: it did not let the client
// in (1010). Neither gets better in a minute.
static const char *before(int status) {
  return status == 429 ? "the free requests of the day are used up (Cloudflare 1027)" : status == 403 ? "Cloudflare did not let this client in (1010)" : nullptr;
}

void HubShipDevice::connect() {
  static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  char key[25], line[160];
  uint8_t raw[18] = {0};
  for (uint8_t i = 0; i < 16; i++) raw[i] = (uint8_t)random(256);
  for (uint8_t i = 0, o = 0; i < 18; i += 3) {
    uint32_t v = ((uint32_t)raw[i] << 16) | ((uint32_t)raw[i + 1] << 8) | raw[i + 2];
    key[o++] = b64[v >> 18]; key[o++] = b64[(v >> 12) & 63]; key[o++] = b64[(v >> 6) & 63]; key[o++] = b64[v & 63];
  }
  key[22] = key[23] = '=';
  key[24] = 0;

  _have = 0;
  _skipping = false;
  _parts = 0;
  if (!_net.connect(_host, _port)) { _problem = "no connection (network, name, or certificate)"; return drop(0); }
  int n = snprintf(_tx, sizeof _tx,
                   "GET %s HTTP/1.1\r\nHost: %s:%u\r\nUser-Agent: " HUBSHIP_NAME "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                   "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
                   _path, _host, (unsigned)_port, key);
  if (_net.write((const uint8_t *)_tx, n) != (size_t)n || !readLine(line, sizeof line, 10000)) { _problem = "no answer"; return drop(0); }
  // The hub is known by its certificate, so the answer's own proof (Sec-WebSocket-Accept) is not checked again.
  int status = !strncmp(line, "HTTP/1.", 7) ? atoi(line + 9) : 0;
  uint32_t later = 0;
  while (readLine(line, sizeof line, 10000) && line[0])
    if (!strncasecmp(line, "retry-after:", 12)) later = strtoul(line + 12, nullptr, 10);
  if (status != 101) {
    _problem = status == 404 ? "refused: is the key right?" : status == 503 ? "today's allowance is used up" : "refused";
    drop((uint16_t)status);
    if (later) _nextTry = millis() + later * 1000UL; // the hub said how long to stay away
    else if (const char *why = before(status)) { // it was Cloudflare that answered, not the hub: an hour, not a minute
      _problem = why;
      _nextTry = millis() + 3600000UL;
    }
    return;
  }
  _open = true;
  _back = 1;
  _since = millis();
  _problem = "";
  again(); // the hub may have forgotten: say all of the State once more
  beat();
}

void HubShipDevice::beat() {
  _beatAt = millis();
  measure();
  say();
}

void HubShipDevice::say() {
  size_t len = compose();
  _sentAt = millis();
  _awaiting = true;
  _soon = false;
  if (!frame(0x1, len)) drop(1006);
}

// The line is gone. Come back later each time, and never all devices at the same moment.
void HubShipDevice::drop(uint16_t code) {
  _net.stop();
  _open = false;
  _awaiting = false;
  _code = code;
  // 4000: the hub keeps one line for a key, the newest, and another came. If that is a second device with the same key,
  // to come back at once would cut that one off in turn, and so on for ever: stay away a minute, and twice as long
  // each time. A line that held for an hour before it was taken begins anew.
  if (code == 4000) {
    _taken = millis() - _since > 3600000UL || !_taken ? 60 : _taken * 2 > 3600 ? 3600 : _taken * 2;
    _back = _taken;
    _problem = "another device has the same key";
  }
  uint32_t ms = _back * 500UL + (uint32_t)random((long)(_back * 1000UL));
  _back = _back * 2 > 300 ? 300 : _back * 2;
  _nextTry = millis() + ms;
}

void HubShipDevice::loop() {
  if (!_stays || !_host[0]) return;
  if (!_open) {
    if ((int32_t)(millis() - _nextTry) >= 0) connect();
    return;
  }
  while (_open && _net.available() > 0) readFrame();
  if (!_open) return;
  if (!_net.connected()) return drop(1006);
  // Every message is answered. If the answer does not come, the line is dead even if nobody said so.
  if (_awaiting && millis() - _sentAt > 20000UL) { _problem = "no answer"; return drop(1006); }
  if (millis() - _beatAt >= _s->every * 1000UL) beat();
  else if (_soon) say();
}

// ---- now and then: one HTTP request, and the line is closed again ----
// Returns the status (0 if there was no answer); the body is in _rx.
int HubShipDevice::post(size_t len) { // the body is already at _tx + 16
  char line[24];
  _have = 0;
  _skipping = false;
  _rx[0] = 0;
  if (!_net.connect(_host, _port)) { _problem = "no connection (network, name, or certificate)"; return 0; }
  int n = snprintf(_rx, sizeof _rx,
                   "POST %s HTTP/1.1\r\nHost: %s:%u\r\nUser-Agent: " HUBSHIP_NAME "\r\nContent-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                   _path, _host, (unsigned)_port, (unsigned)len);
  bool sent = _net.write((const uint8_t *)_rx, n) == (size_t)n && _net.write((const uint8_t *)_tx + 16, len) == len;
  _rx[0] = 0;
  long length;
  bool chunked;
  int status = sent ? head(length, chunked) : 0;
  if (!status) { _net.stop(); _problem = "no answer"; return 0; }
  if (chunked) {
    while (readLine(line, sizeof line, 10000)) {
      size_t size = strtoul(line, nullptr, 16);
      if (!size || !readInto(size) || !readLine(line, sizeof line, 10000)) break;
    }
  } else if (length >= 0) readInto((size_t)length);
  else while (readInto(1)) {} // no length given: until the hub closes
  _net.stop();
  _rx[_skipping ? 0 : _have] = 0;
  if (_skipping) _problem = "the answer was larger than HUBSHIP_BUFFER";
  return status;
}

int HubShipDevice::head(long &length, bool &chunked) { // the first lines of an answer: 0 if there are none
  char line[160];
  length = -1;
  chunked = false;
  if (!readLine(line, sizeof line, 10000) || strncmp(line, "HTTP/1.", 7)) return 0;
  int status = atoi(line + 9);
  while (readLine(line, sizeof line, 10000) && line[0]) {
    if (!strncasecmp(line, "content-length:", 15)) length = strtol(line + 15, nullptr, 10);
    if (!strncasecmp(line, "transfer-encoding:", 18) && strstr(line + 18, "chunked")) chunked = true;
  }
  return status;
}

// A file, for one that visits: a GET of the address and the name of the file, from where it was. True: all of it is here.
bool HubShipDevice::fetch(uint8_t i) {
  auto &f = _file[i];
  for (uint8_t tries = 0; f.open && tries < 3; tries++) {
    if (!_net.connect(_host, _port)) { _problem = "no connection (network, name, or certificate)"; return false; }
    int n = snprintf(_rx, sizeof _rx, "GET %s/%s HTTP/1.1\r\nHost: %s:%u\r\nUser-Agent: " HUBSHIP_NAME "\r\nRange: bytes=%lu-\r\nConnection: close\r\n\r\n",
                     _path, f.id, _host, (unsigned)_port, (unsigned long)f.at);
    long left;
    bool chunked;
    int status = _net.write((const uint8_t *)_rx, n) == (size_t)n ? head(left, chunked) : 0;
    if (status == 404) { f.open = false; _problem = "the file is gone"; }
    else if ((status == 206 || (status == 200 && !f.at)) && left > 0) {
      uint32_t of = f.at + left;
      while (f.open && left > 0) {
        size_t size = left < HUBSHIP_BUFFER ? left : HUBSHIP_BUFFER;
        if (!readBytes((uint8_t *)_rx, size, 10000)) break;
        left -= size;
        hand(i, (const uint8_t *)_rx, size, of);
      }
      if (!left) { _net.stop(); return true; }
    }
    _net.stop();
  }
  return false;
}

bool HubShipDevice::visit() {
  if (_stays || !_host[0]) { _problem = "visit() is for an https:// address"; return false; }
  _problem = "";
  measure();
  for (uint8_t round = 0; round < 20 + 2 * _sides; round++) { // more than once only to answer a Command, or when one message does not hold all
    int status = post(compose());
    if (status == 200 && _skipping && fewer()) continue;
    if (status == 200) {
      bool more = take(_rx);
      for (uint8_t i = 0; i < _files; i++) if (_file[i].open && fetch(i)) more = true;
      _away = _s->every;
      if (!more) return true;
      continue;
    }
    _away = _s->every;
    again();
    if (status == 503) { // the day's allowance is used up: the hub says how long to stay away
      double told = HubShipJson::number(_rx, "retry", 3600);
      _away = told > _s->every ? (uint32_t)told : _s->every;
      _problem = "today's allowance is used up";
    } else if (status) {
      double told = HubShipJson::number(_rx, "retry", 0); // the hub's own refusals say how long to stay away
      const char *why = told > 0 ? nullptr : before(status);
      if (told > _away) _away = (uint32_t)told;
      if (why && _away < 3600) _away = 3600; // it was Cloudflare that answered, not the hub: an hour, not a minute
      _problem = why ? why : status == 404 ? "refused: is the key right?" : "refused";
    }
    return round > 0;
  }
  return true;
}

bool HubShipDevice::join(const char *to, const char *chip, char *key, size_t size) {
  char q[64];
  if (!address(to) || !HubShipJson::quote(chip, q, sizeof q)) return false;
  int n = snprintf(_tx + 16, HUBSHIP_BUFFER, "{\"chip\":%s}", q), status = post((size_t)n);
  if (status == 200 && HubShipJson::text(_rx, "key", key, size)) return true;
  _problem = status == 200 ? "a person has to say yes first" : status == 404 ? "refused: is the key right, and still open?" : status ? "refused" : _problem;
  return false;
}
