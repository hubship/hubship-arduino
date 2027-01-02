// See HubShip.h for what this is. The order here: small things, what the sketch calls, connecting, the line, what goes
// out, what comes in, a new program.
#include "HubShip.h"
#include <HTTPClient.h>
#include <Network.h>
#include <Preferences.h>
#include <Update.h>
#include <esp_app_desc.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_random.h>
#include <esp_rom_crc.h>
#include <esp_timer.h>
#include <mbedtls/base64.h>
#include <stdarg.h>

#define LOCK std::lock_guard<std::recursive_mutex> lock(_lock)

namespace {
constexpr int64_t PATIENCE = 20000, QUIET = 45000;  // ms to wait for an answer; ms of silence before asking
constexpr size_t AT_ONCE = 4096;                    // characters of records in one message
constexpr size_t KEEP_FREE = 60000, AT_LEAST = 10;  // memory a secure connection needs to come back; records held in any case
constexpr uint32_t STACK = 10240;

int64_t now() { return esp_timer_get_time() / 1000; }
double chance() { return esp_random() / 4294967296.0; }

/** "2027-01-01T09:00:00.000+09:00" in ms since 1970. 0: not a time. */
int64_t when(const char *text) {
  int y, m, d, h, min, s, n = 0;
  if (!text || sscanf(text, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &m, &d, &h, &min, &s, &n) < 6 || !n) return 0;
  int ms = 0, digits = 0, sign = 0, oh = 0, om = 0;
  const char *p = text + n;
  if (*p == '.') for (p++; isdigit((unsigned char)*p); p++) if (digits < 3) { ms = ms * 10 + (*p - '0'); digits++; }
  for (; digits && digits < 3; digits++) ms *= 10;
  if (*p == '+' || *p == '-') { sign = *p == '+' ? 1 : -1; if (sscanf(p + 1, "%2d:%2d", &oh, &om) < 2) sscanf(p + 1, "%2d%2d", &oh, &om); }
  y -= m <= 2;
  const int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const int64_t days = (int64_t)era * 146097 + doe - 719468;
  return ((days * 24 + h - sign * oh) * 60 + min - sign * om) * 60000 + s * 1000 + ms;
}
std::string iso(int64_t ms) {
  const time_t t = ms / 1000;
  struct tm at;
  char out[32];
  gmtime_r(&t, &at);
  const size_t n = strftime(out, sizeof out, "%Y-%m-%dT%H:%M:%S", &at);
  snprintf(out + n, sizeof out - n, ".%03dZ", (int)(ms % 1000));
  return out;
}
std::string quoted(const std::string &text) {
  JsonDocument d;
  d.set(text);
  std::string out;
  serializeJson(d, out);
  return out;
}

// Commands that were carried out, where a restart and a deep sleep do not erase them: one that restarts the board is not
// carried out again when it is back. (They are gone after a power cut. Writing to flash each time would wear it out.)
enum : uint8_t { RUNNING, FAILED, WORKED };
struct Seen {
  uint32_t whose, count;
  struct { uint32_t id; uint8_t how; } list[32];
  uint32_t sum;
  uint32_t check() const { return esp_rom_crc32_le(0x48756253, (const uint8_t *)this, offsetof(Seen, sum)); }
  int find(uint32_t id) const { for (uint32_t i = 0; i < count && i < 32; i++) if (list[i].id == id) return i; return -1; }
  void put(uint32_t id, uint8_t how) {
    int i = find(id);
    if (i < 0) {
      if (count == 32) { memmove(list, list + 1, sizeof list - sizeof list[0]); count--; }
      i = count++;
      list[i].id = id;
    }
    list[i].how = how;
    sum = check();
  }
};
RTC_NOINIT_ATTR Seen seen;

// ---- a new program is on trial until HubShip has answered it ----
esp_timer_handle_t trialTimer;
bool onTrial() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
}
std::string mark(const esp_app_desc_t &app) { // which program this is
  char out[33];
  for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", app.app_elf_sha256[i]);
  return out;
}
} // namespace

/** How long a new program may take, from its start, until HubShip has answered it. A sketch may say otherwise. */
extern "C" __attribute__((weak)) uint32_t hubShipTrialSeconds() { return 300; }

/** The ESP32 core asks this before setup(): true leaves it to us whether a new program is good. The time starts here, so
 *  that one that never comes out of setup() goes back too. */
extern "C" bool verifyRollbackLater() {
  if (onTrial()) {
    const esp_timer_create_args_t args = {.callback = [](void *) { esp_ota_mark_app_invalid_rollback_and_reboot(); }, .arg = nullptr, .dispatch_method = ESP_TIMER_TASK, .name = "hubship-trial", .skip_unhandled_events = true};
    if (esp_timer_create(&args, &trialTimer) == ESP_OK) esp_timer_start_once(trialTimer, hubShipTrialSeconds() * 1000000ULL);
  }
  return true;
}

void HubShip::say(const char *format, ...) {
  if (!_onLog) return;
  char text[160];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof text, format, args);
  va_end(args);
  LOCK;
  _words.push_back(text); // told from loop(), like everything else
  if (_words.size() > 20) _words.pop_front();
}

// ---- what the sketch calls ----
void HubShip::begin(const char *url, const char *id) {
  if (_task || !url || strncmp(url, "http", 4)) return;
  _url = url;
  if (id) _id = id;
  else {
    uint8_t m[6];
    char text[18];
    esp_efuse_mac_get_default(m);
    snprintf(text, sizeof text, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    _id = text;
  }
  if (_model.empty()) _model = ESP.getChipModel();

  const uint32_t whose = esp_rom_crc32_le(0, (const uint8_t *)(_url + _id).data(), _url.size() + _id.size());
  if (seen.sum != seen.check() || seen.whose != whose) { memset(&seen, 0, sizeof seen); seen.whose = whose; }
  // One that never came to its end: if the board restarted on purpose, that was its end. If it crashed, it failed.
  const esp_reset_reason_t why = esp_reset_reason();
  for (auto &s : seen.list) if (s.how == RUNNING) s.how = why == ESP_RST_SW || why == ESP_RST_DEEPSLEEP ? WORKED : FAILED;
  seen.sum = seen.check();

  startProgram();
  if (!_program.empty()) _version = _program;
  Preferences kept;
  if (kept.begin("hubship", true)) {
    // Another connection, model or version than last time: connect anew, so that HubShip hears of it.
    if (kept.getString("for", "") == (std::to_string(whose) + _model + "\n" + _version).c_str()) _own = kept.getString("url", "").c_str();
    _told = kept.getUInt("told", 0);
    kept.end();
  }
  _tls.useBuiltinCACertBundle(); // the certificate of the other side is checked
  _tls.setHandshakeTimeout(PATIENCE / 1000);
  xTaskCreate([](void *me) { ((HubShip *)me)->run(); }, "hubship", STACK, this, 1, &_task);
}

void HubShip::loop() { work(); }

bool HubShip::sync(uint32_t timeoutMs) {
  if (!_task) return false;
  const int64_t until = now() + timeoutMs;
  const uint32_t before = _failed;
  if (_short) { _hurried = true; poke(); } // only the network: try now
  for (;;) {
    work();
    if (idle()) return true;
    if (!fetching() && (_failed != before || now() > until)) return false;
    delay(5);
  }
}

bool HubShip::send(const char *channel, const JsonDocument &record) {
  if (!channel || !*channel || !record.is<JsonObjectConst>()) return false;
  Record r{channel, "", now(), 0};
  serializeJson(record, r.data);
  LOCK;
  _records.push_back(std::move(r));
  // Memory is full: the oldest goes, but not one that is on its way.
  while (!room() && _records.size() > AT_LEAST && _records.size() > _sentRecords + 1) {
    size_t oldest = 0;
    if (_flying && _sentRecords) for (size_t i = 0, same = 0; i < _records.size(); i++) { // those on their way are the first of their channel
      if (_records[i].channel == _records[0].channel && same < _sentRecords) { same++; continue; }
      oldest = i;
      break;
    }
    _records.erase(_records.begin() + oldest);
    _dropped++;
  }
  if (_dropped && !room()) say("no more memory: %lu records dropped so far", (unsigned long)_dropped);
  poke();
  return true;
}
bool HubShip::room() { return ESP.getFreeHeap() > (_ready ? KEEP_FREE / 2 : KEEP_FREE); }

void HubShip::changed() { // what comes from HubShip from now on is compared with this
  if (_had) {
    JsonDocument all;
    deserializeJson(all, _given);
    over(all);
    _given.clear();
    serializeJson(all, _given);
  }
  poke();
}
void HubShip::report(const JsonDocument &state) {
  LOCK;
  _report.clear();
  serializeJson(state, _report);
  poke();
}

void HubShip::controls(const JsonDocument &what) {
  {
    LOCK;
    _controls.set(what);
  }
  describe();
}
void HubShip::describe() {
  LOCK;
  JsonDocument all;
  const JsonObject settings = all["settings"].to<JsonObject>(), commands = all["commands"].to<JsonObject>();
  for (JsonPairConst kv : _controls["settings"].as<JsonObjectConst>()) settings[kv.key()] = kv.value();
  for (const auto &h : _handlers) commands[h.name].to<JsonObject>();
  for (JsonPairConst kv : _controls["commands"].as<JsonObjectConst>()) commands[kv.key()] = kv.value();
  _can.clear();
  _canSum = 0;
  if (settings.size() || commands.size()) {
    serializeJson(all, _can);
    _canSum = std::max<uint32_t>(esp_rom_crc32_le(0, (const uint8_t *)_can.data(), _can.size()), 2);
  }
  poke();
}

bool HubShip::pending() { return _canSum != _told || !_done.empty() || _change.size() || (!_report.empty() && _report != _reported) || !_records.empty(); }
bool HubShip::idle() {
  LOCK;
  return _ready && !_flying && !_working && !_fresh && _inbox.empty() && !pending() && !fetching();
}
/** A new program is on its way: a board that sleeps must not do so now. */
bool HubShip::fetching() {
  LOCK;
  return _restart || (!_newUrl.empty() && !_newTries);
}

/** Hands over what came, one thing after the other: the settings first. */
void HubShip::work() {
  if (_working) return; // called from something that receives
  for (;;) {
    std::string words, settings;
    Coming c{};
    enum { NOTHING, WORDS, SETTINGS, COMMAND } what = NOTHING;
    {
      LOCK;
      if (!_words.empty()) { what = WORDS; words = std::move(_words.front()); _words.pop_front(); }
      else if (_fresh) {
        JsonDocument all;
        deserializeJson(all, _settings);
        over(all);
        serializeJson(all, settings);
        _given = settings;
        _had = true;
        _fresh = false;
        what = SETTINGS;
      } else if (!_inbox.empty()) {
        c = std::move(_inbox.front());
        _inbox.pop_front();
        if (c.expires && _clock && c.expires < now() + _ahead) continue; // too late to mean anything
        seen.put(c.id, RUNNING); // written down first: one that restarts the board is not carried out again
        what = COMMAND;
      } else if (_restart) {
        ESP.restart();
      }
      _working = what != NOTHING;
    }
    if (what == NOTHING) return;
    if (what == WORDS) _onLog(words.c_str());
    if (what == SETTINGS && _onSettings) {
      JsonDocument d;
      deserializeJson(d, settings);
      _onSettings(d.as<JsonObjectConst>());
    }
    if (what == COMMAND) {
      bool ok = false;
      const Handler *h = nullptr;
      for (const auto &x : _handlers) if (x.name == c.name) h = &x;
      if (h) {
        JsonDocument d;
        deserializeJson(d, c.args);
        ok = h->fn(d.as<JsonObjectConst>());
      } else say("no such Command here: %s", c.name.c_str());
      LOCK;
      seen.put(c.id, ok ? WORKED : FAILED);
      _done.push_back({c.id, ok});
      poke();
    }
    _working = false;
  }
}

// ---- connecting: all from here on runs in the task ----
void HubShip::wait(int64_t ms) {
  for (const int64_t until = now() + ms; now() < until && !(_short && _hurried);) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(std::min<int64_t>(until - now(), 1000)));
  _short = false;
  _hurried = false;
}

void HubShip::run() {
  bool away = false; // the network was there, and went
  for (;;) {
    if (!Network.isOnline()) {
      if (_ownSince || _failures) away = true;
      _failed = _failed + 1;
      _short = false;
      wait(500);
      continue;
    }
    if (away) { away = false; wait(chance() * 5000 / _hurry); } // the router is back: not all boards at the same moment
    fetchProgram();
    _hurried = false;
    const int64_t began = now();
    bool served = false;
    Trouble why = _own.empty() ? connect() : NONE;
    if (why == NONE) {
      served = line(why);
      _failures = served && now() - began > 30000 ? 0 : _failures + 1;
    } else _failures++;
    double seconds = std::min(1 << std::min<uint32_t>(_failures ? _failures - 1 : 0, 9), 300) * (0.5 + chance() / 2);
    if (why == REFUSED) { // at once the first time, then after 1, 2, 4 … minutes. A URL that worked for ten minutes begins anew
      if (now() - _ownSince > 600000) _refused = 0;
      _own.clear();
      if (!_refused++) continue;
      seconds = std::min(60 * (1 << std::min<uint32_t>(_refused - 2, 6)), 3600) * (1 + chance() / 4);
    }
    if (why == AN_HOUR) seconds = 3600 * (1 + chance());
    if (!_newUrl.empty() && served && !_newNext) continue; // the line was closed to fetch a program
    say("again in %d s", (int)ceil(seconds));
    _short = why == NONE || why == NETWORK;
    if (!served) _failed = _failed + 1;
    wait(seconds * 1000 / _hurry);
  }
}

NetworkClient &HubShip::clientFor(const std::string &url) { return url[4] == 's' ? (NetworkClient &)_tls : _plain; }

/** One question in plain HTTP. */
HubShip::Trouble HubShip::ask(const std::string &url, const std::string *body, JsonDocument &answer) {
  NetworkClient &client = clientFor(url);
  HTTPClient http;
  http.setReuse(false);
  http.setUserAgent(HUBSHIP_NAME);
  http.setConnectTimeout(PATIENCE);
  http.setTimeout(PATIENCE);
  if (!http.begin(client, url.c_str())) return NETWORK;
  if (body) http.addHeader("Content-Type", "application/json");
  const int status = body ? http.POST((uint8_t *)body->data(), body->size()) : http.GET();
  if (status <= 0) {
    char tls[80] = "";
    if (url[4] == 's') _tls.lastError(tls, sizeof tls);
    say("cannot reach HubShip (%s%s%s)", HTTPClient::errorToString(status).c_str(), *tls ? ": " : "", tls);
    http.end();
    client.stop();
    return NETWORK;
  }
  const String text = http.getString();
  http.end();
  client.stop();
  const bool json = !deserializeJson(answer, text) && answer.is<JsonObject>();
  if (status == 200 && json) return NONE;
  // Cloudflare may answer before HubShip is asked, and then not in JSON. Neither of these gets better in a minute.
  if (!json && (status == 429 || status == 403)) {
    say(status == 429 ? "what is free for today is used up (Cloudflare 1027)" : "Cloudflare did not let this board in (1010)");
    return AN_HOUR;
  }
  if (status == 404 || status == 405) { // 405: not even the beginning of the URL is known
    say("the %s URL was refused (%d)", body ? "connection" : "own", status);
    return REFUSED;
  }
  say("HubShip answered %d", status);
  return NETWORK;
}

HubShip::Trouble HubShip::connect() {
  JsonDocument m, answer;
  std::string body;
  m["id"] = _id;
  m["model"] = _model;
  if (!_version.empty()) m["version"] = _version;
  serializeJson(m, body);
  const Trouble why = ask(_url, &body, answer);
  if (why != NONE) return why;
  const char *url = answer["url"];
  if (!url || strncmp(url, "http", 4)) { say("what answered is not HubShip"); return NETWORK; }
  _own = url;
  _ownSince = now();
  Preferences kept; // where it survives a power cut
  if (kept.begin("hubship")) {
    kept.putString("for", (std::to_string(seen.whose) + _model + "\n" + _version).c_str());
    kept.putString("url", url);
    if (_told) kept.putUInt("told", _told = 1); // on a new URL it is said anew
    kept.end();
  }
  say("connected, and received a URL of its own");
  take(answer.as<JsonObjectConst>());
  return NONE;
}

// ---- the line: a WebSocket, as much of it as is needed here ----
bool HubShip::openLine() {
  const bool secure = _own[4] == 's';
  const size_t from = secure ? 8 : 7, slash = _own.find('/', from);
  if (slash == std::string::npos) return false;
  const std::string where = _own.substr(from, slash - from), path = _own.substr(slash);
  const size_t colon = where.rfind(':');
  const std::string host = where.substr(0, colon);
  const uint16_t port = colon == std::string::npos ? (secure ? 443 : 80) : atoi(where.c_str() + colon + 1);
  _line = &clientFor(_own);
  _in.clear();
  _text.clear();
  if (!_line->connect(host.c_str(), port, PATIENCE)) return false;
  _line->setNoDelay(true);
  uint8_t raw[16];
  char key[32];
  size_t n = 0;
  esp_fill_random(raw, sizeof raw);
  mbedtls_base64_encode((unsigned char *)key, sizeof key, &n, raw, sizeof raw);
  key[n] = 0;
  const std::string head = "GET " + path + " HTTP/1.1\r\nHost: " + where + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nUser-Agent: " HUBSHIP_NAME "\r\nSec-WebSocket-Key: " + key + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
  if (_line->write((const uint8_t *)head.data(), head.size()) != head.size()) return false;
  for (const int64_t until = now() + PATIENCE / _hurry; now() < until;) {
    bool any = false;
    if (!readLine(any)) return false;
    const size_t end = _in.find("\r\n\r\n");
    if (end != std::string::npos) {
      const bool ok = !_in.compare(0, 12, "HTTP/1.1 101");
      _in.erase(0, end + 4);
      return ok;
    }
    if (!any) delay(5);
  }
  return false;
}
bool HubShip::readLine(bool &any) { // false: it is gone
  uint8_t part[512];
  for (int room = 16; room-- && _line->available() > 0;) {
    const int n = _line->read(part, sizeof part);
    if (n <= 0) break;
    _in.append((const char *)part, n);
    any = true;
  }
  return any || _line->connected();
}
bool HubShip::frame(uint8_t kind, const std::string &data) {
  std::string out;
  const size_t n = data.size();
  uint8_t mask[4];
  esp_fill_random(mask, 4);
  out.reserve(n + 14);
  out += (char)(0x80 | kind);
  if (n < 126) out += (char)(0x80 | n);
  else if (n < 65536) { out += (char)0xFE; out += (char)(n >> 8); out += (char)n; }
  else { out += (char)0xFF; out.append(4, '\0'); for (int s = 24; s >= 0; s -= 8) out += (char)(n >> s); }
  out.append((const char *)mask, 4);
  for (size_t i = 0; i < n; i++) out += (char)(data[i] ^ mask[i & 3]);
  return _line->write((const uint8_t *)out.data(), out.size()) == out.size();
}

/** Opens the line, and comes back when it is gone. True if HubShip spoke on it. */
bool HubShip::line(Trouble &why) {
  bool served = false, good = openLine();
  const int64_t began = now(), patience = PATIENCE / _hurry, quiet = QUIET / _hurry;
  int64_t heard = began, asked = 0;
  const char *end = "it was closed";
  while (good) {
    bool any = false;
    if (!readLine(any)) break;
    while (_in.size() >= 2) { // whole frames
      const uint8_t *b = (const uint8_t *)_in.data();
      size_t size = b[1] & 127, at = 2;
      if (size == 126) { at = 4; if (_in.size() < at) break; size = b[2] << 8 | b[3]; }
      else if (size == 127) { at = 10; if (_in.size() < at) break; size = (size_t)b[6] << 24 | b[7] << 16 | b[8] << 8 | b[9]; }
      if (_in.size() < at + size) break;
      const uint8_t kind = b[0] & 15;
      const bool last = b[0] & 128;
      if (kind == 8) { good = false; break; }
      if (kind == 9) frame(10, _in.substr(at, size));
      if (kind < 3) _text.append(_in, at, size);
      _in.erase(0, at + size);
      if (kind >= 3 || !last) continue;
      heard = now();
      asked = 0;
      JsonDocument m;
      const bool json = !deserializeJson(m, _text) && m.is<JsonObject>(); // "pong" is not
      _text.clear();
      if (!json) continue;
      LOCK;
      take(m.as<JsonObjectConst>());
      if (!served) {
        served = true;
        _reported.clear();
        say("the line is open");
        keepProgram();
        _ready = true;
      }
      if (_flying && m["n"] == _n && !answered(m.as<JsonObjectConst>())) { good = false; break; }
    }
    if (!good) break;
    // A line can be dead without a word. After a while of silence, ask. Whatever is not answered in time: it is dead.
    const int64_t t = now();
    if ((!served && t - began > patience) || (_flying && t - _flyingAt > patience) || (asked && t - asked > patience)) { end = "no answer"; break; }
    if (served && !asked && t - heard > quiet) { asked = t; if (!frame(1, "ping")) break; }
    if (served && !_flying) {
      const std::string m = compose();
      if (!m.empty() && !frame(1, m)) break;
    }
    if (served && !_newUrl.empty() && !_flying && (!_newNext || t >= _newNext)) { end = "to fetch a program"; _newNext = 0; break; }
    if (!Network.isOnline()) { end = "no network"; break; }
    if (!any) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
  }
  {
    LOCK;
    _ready = _flying = false;
    _sentRecords = 0;
  }
  _line->stop();
  _in.clear();
  _in.shrink_to_fit();
  if (served) say("the line dropped: %s", end);
  else { // a line that does not open does not say why: this does
    JsonDocument answer;
    why = ask(_own, nullptr, answer);
    if (why == NONE) take(answer.as<JsonObjectConst>());
  }
  return served;
}

// ---- what goes out ----
/** The next message; empty if all has been said. */
std::string HubShip::compose() {
  LOCK;
  if (!pending()) return "";
  std::string out = "{\"n\":" + std::to_string(++_n);
  _sentDone = _done.size();
  _sentChange.clear();
  _sentState = !_report.empty() && _report != _reported;
  _sentCan = _canSum != _told;
  _sentRecords = 0;
  if (_sentDone) {
    out += ",\"done\":[";
    for (size_t i = 0; i < _sentDone; i++) out += std::string(i ? "," : "") + "{\"id\":" + std::to_string(_done[i].id) + ",\"ok\":" + (_done[i].ok ? "true}" : "false}");
    out += "]";
  }
  if (_change.size()) {
    serializeJson(_change, _sentChange);
    out += ",\"change\":" + _sentChange;
  }
  if (_sentState) {
    _reported = _report; // taken back if the line drops: a new line begins with nothing reported
    out += ",\"state\":" + _report;
  }
  if (_sentCan) {
    _sentSum = _canSum;
    out += ",\"controls\":" + (_can.empty() ? "{}" : _can);
  }
  if (!_sentDone && _sentChange.empty() && !_sentState && !_sentCan) {
    const std::string channel = _records.front().channel;
    int64_t *last = nullptr;
    for (auto &s : _stamped) if (s.first == channel) last = &s.second;
    if (!last) { _stamped.push_back({channel, 0}); last = &_stamped.back().second; }
    out += ",\"channel\":" + quoted(channel) + ",\"records\":[";
    const size_t start = out.size();
    for (auto &r : _records) {
      if (r.channel != channel) continue;
      if (_sentRecords && out.size() - start + r.data.size() > AT_ONCE) break;
      // A record gets its time once, and keeps it: sent a second time, it is still the same record.
      if (!r.time) r.time = *last = std::max(r.at + _ahead, *last + 1);
      out += (_sentRecords++ ? ",{\"time\":\"" : "{\"time\":\"") + iso(r.time) + "\",\"data\":" + r.data + "}";
    }
    out += "]";
  }
  _flying = true;
  _flyingAt = now();
  return out + "}";
}

bool HubShip::answered(JsonObjectConst m) { // false: it is held, and goes out on the next line
  _flying = false;
  const int status = m["status"] | 200;
  if (status >= 500 || status == 429) { say("HubShip answered %d", status); return false; }
  if (status != 200) { say("HubShip did not take it: %s", m["error"] | "no reason given"); _dropped += _sentRecords; }
  _done.erase(_done.begin(), _done.begin() + _sentDone);
  if (!_sentChange.empty()) { // what was changed once more in the meantime is still to be said
    JsonDocument sent;
    deserializeJson(sent, _sentChange);
    for (JsonPairConst kv : sent.as<JsonObjectConst>()) if (_change[kv.key()] == kv.value()) _change.remove(kv.key());
  }
  if (_sentCan) {
    _told = _sentSum;
    Preferences kept; // written only when it is another than before
    if (kept.begin("hubship")) { kept.putUInt("told", _told); kept.end(); }
  }
  if (_sentRecords) {
    const std::string channel = _records.front().channel;
    for (auto r = _records.begin(); r != _records.end() && _sentRecords;) if (r->channel == channel) { r = _records.erase(r); _sentRecords--; } else ++r;
  }
  return true;
}

// ---- what comes in ----
/** What was changed here and is still on its way will be the later one: it counts. */
void HubShip::over(JsonDocument &settings) {
  for (JsonPairConst kv : _change.as<JsonObjectConst>()) if (kv.value().isNull()) settings.remove(kv.key()); else settings[kv.key()] = kv.value();
}

void HubShip::take(JsonObjectConst m) {
  LOCK;
  if (const int64_t t = when(m["time"])) { _ahead = t - now(); _clock = true; }
  if (m["settings"].is<JsonObjectConst>()) {
    JsonDocument all;
    all.set(m["settings"]);
    over(all);
    _settings.clear();
    serializeJson(all, _settings);
    _fresh = !_had || _settings != _given;
  }
  for (JsonObjectConst c : m["commands"].as<JsonArrayConst>()) {
    const uint32_t id = c["id"];
    bool here = false;
    for (const auto &x : _inbox) here |= x.id == id;
    const int i = seen.find(id);
    if (here || (i >= 0 && seen.list[i].how == RUNNING)) continue;
    if (i >= 0) { // done before: only say so
      for (const auto &d : _done) here |= d.id == id;
      if (!here) _done.push_back({id, seen.list[i].how == WORKED});
      continue;
    }
    Coming x{id, c["name"] | "", "", when(c["expires"])};
    serializeJson(c["args"], x.args);
    _inbox.push_back(std::move(x));
  }
  if (m["program"].is<JsonObjectConst>()) {
    const std::string version = m["program"]["version"] | "", url = m["program"]["url"] | "";
    if (!_badVersion.empty() && version != _badVersion) { // something else is asked for by now: the one that did not work may be tried again later
      _badVersion.clear();
      Preferences kept;
      if (kept.begin("hubship")) { kept.remove("bad"); kept.end(); }
    }
    const bool wanted = !version.empty() && !url.compare(0, 4, "http") && version != _program && version != _badVersion && !_trial && !_restart;
    if (!wanted) { _newVersion.clear(); _newUrl.clear(); }
    else if (version != _newVersion || url != _newUrl) { _newVersion = version; _newUrl = url; _newNext = 0; _newTries = 0; }
  }
}

// ---- a new program ----
// "now": the program that runs, if it came from HubShip. "new": one that was started and has not proved itself yet.
// Both are a mark of the program itself and its version. "bad": a version that did not work.
void HubShip::startProgram() {
  const std::string me = mark(*esp_app_get_description());
  _trial = onTrial();
  Preferences kept;
  if (!kept.begin("hubship")) return;
  const std::string is = kept.getString("now", "").c_str(), fresh = kept.getString("new", "").c_str();
  if (!is.compare(0, 32, me) && is.size() > 32) _program = is.substr(32);
  if (!fresh.compare(0, 32, me) && fresh.size() > 32) _program = fresh.substr(32);
  else if (fresh.size() > 32) { // it was started, and this is not it: the board has gone back
    kept.putString("bad", fresh.substr(32).c_str());
    kept.remove("new");
    say("program %s did not work: back to the one before", fresh.c_str() + 32);
  }
  _badVersion = kept.getString("bad", "").c_str();
  kept.end();
}
void HubShip::keepProgram() { // HubShip has answered: this program is good
  if (_trial) {
    _trial = false;
    if (trialTimer) esp_timer_stop(trialTimer);
    esp_ota_mark_app_valid_cancel_rollback();
    say("program %s stays", _program.c_str());
  }
  Preferences kept;
  if (!kept.begin("hubship")) return;
  const String fresh = kept.getString("new", "");
  if (fresh.length()) { kept.putString("now", fresh); kept.remove("new"); }
  kept.end();
}

void HubShip::fetchProgram() {
  if (_newUrl.empty() || _restart || now() < _newNext) return;
  say("fetching program %s", _newVersion.c_str());
  if (install()) {
    esp_app_desc_t app;
    Preferences kept;
    esp_ota_get_partition_description(esp_ota_get_boot_partition(), &app);
    if (kept.begin("hubship")) { kept.putString("new", (mark(app) + _newVersion).c_str()); kept.end(); }
    LOCK;
    _newUrl.clear();
    _restart = true; // from loop(): your program is not cut off in the middle of something
  } else {
    _newTries++;
    _newNext = now() + 60000LL * (1 << std::min<uint32_t>(_newTries - 1, 6)) / _hurry;
  }
}
bool HubShip::install() {
  std::string url;
  { LOCK; url = _newUrl; }
  HTTPClient http;
  http.setReuse(false);
  http.setUserAgent(HUBSHIP_NAME);
  http.setConnectTimeout(PATIENCE);
  http.setTimeout(PATIENCE);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(clientFor(url), url.c_str())) return false;
  const int status = http.GET(), size = http.getSize();
  bool ok = false;
  if (status != 200) say("the program could not be fetched (%d)", status);
  else if (!Update.begin(size > 0 ? size : UPDATE_SIZE_UNKNOWN)) say("the program does not fit: %s", Update.errorString());
  else {
    struct : Stream { // from the network into the second place for a program
      size_t write(uint8_t b) override { return Update.write(&b, 1); }
      size_t write(const uint8_t *data, size_t n) override { return Update.write((uint8_t *)data, n); }
      int available() override { return 0; }
      int read() override { return -1; }
      int peek() override { return -1; }
    } flash;
    const int got = http.writeToStream(&flash);
    if (got <= 0 || (size > 0 && got != size)) { Update.abort(); say("the program did not arrive whole"); }
    else if (!(ok = Update.end(true))) say("this is no program for this board: %s", Update.errorString()); // whole, and made for this chip
  }
  http.end();
  return ok;
}
