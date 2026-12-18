#pragma once

#include <ArduinoJson.h>
#include <utility>
#include "AlertStream.h"

namespace errata {

enum class State { Unknown, Clear, Uav, Missile, Both };

inline const char *name(State state) {
  switch (state) {
    case State::Clear:   return "clear";
    case State::Uav:     return "uav";
    case State::Missile: return "missile";
    case State::Both:    return "uav+missile";
    default:             return "unknown";
  }
}

inline State parseState(const char *value) {
  for (State s : {State::Clear, State::Uav, State::Missile, State::Both})
    if (value && !strcmp(value, name(s))) return s;
  return State::Unknown;
}

struct Region {
  const char *code;
  State current = State::Unknown;
  State cached = State::Unknown;  // Corresponds to /active's ETag, even after SSE changes.
};

class AlertClient {
 public:
  template <size_t N>
  explicit AlertClient(Region (&watch)[N], const char *app = "")
      : regions(watch), count(N), appName(app) {
    for (const auto &region : watch) {
      if (!filter.empty()) filter += ',';
      filter += region.code;
    }
  }

  void (*onState)(const Region *, size_t) = nullptr;
  void (*onChange)(const char *, State, State, JsonObjectConst) = nullptr;
  void (*onNotice)(JsonObjectConst) = nullptr;
  void (*onError)(const char *) = nullptr;

  State current(const char *code) const {
    const Region *r = find(code);
    return r ? r->current : State::Unknown;
  }

  // Call frequently. Only a new TCP/TLS connection can block for several seconds.
  // Unsigned elapsed times keep working through the ESP32 millis() rollover.
  template <class Socket>
  void tick(Socket &socket, unsigned long (*clockMs)(), uint32_t (*random32)()) {
    uint32_t now = clockMs();
    if (mode == Idle) {
      if (refresh) mode = Refetch;
      else if (now - waitStart >= waitMs) mode = Stream;
      else if (failures && (!polled || now - lastPoll >= 60000)) mode = Poll;
      else return;

      response = HttpResponse();
      events = EventStream();
      body.clear();
      snapshotTime.clear();
      sawSnapshot = false;
      std::string request = makeRequest();
      bool sent = socket.connect("api.errata.page", 443, 10000) &&
                  socket.write(reinterpret_cast<const uint8_t *>(request.data()),
                               request.size()) == request.size();
      lastByte = clockMs();
      if (mode == Poll) {
        polled = true;
        lastPoll = lastByte;
      }
      if (!sent) fail("connection or write failed", lastByte, random32());
    } else {
      uint8_t bytes[512];
      int n = socket.read(bytes, sizeof(bytes));
      if (n > 0) {
        lastByte = now;
        for (int i = 0; i < n && mode != Idle; ++i)
          receive(bytes[i], now, random32);
      } else if (!socket.connected()) {
        if (response.closeDelimited()) finish(now, random32);
        else fail("incomplete HTTP response", now, random32());
      } else if (now - lastByte > 60000) {
        fail("no bytes for 60 seconds", now, random32());
      }
    }
    if (mode == Idle) socket.stop();
  }

 private:
  enum Mode { Idle, Stream, Poll, Refetch } mode = Idle;
  Region *regions;
  const size_t count;
  const char *appName;
  std::string filter, lastId, etag, body, snapshotTime;
  HttpResponse response;
  EventStream events;
  Region *refresh = nullptr;
  JsonDocument correction;
  bool sawSnapshot = false, polled = false;
  uint32_t retryMs = 10000, lastByte = 0, lastPoll = 0;
  uint32_t waitStart = 0, waitMs = 0, failures = 0;

  Region *find(const char *code) const {
    for (size_t i = 0; i < count; ++i)
      if (code && !strcmp(code, regions[i].code)) return &regions[i];
    return nullptr;
  }

  std::string makeRequest() const {
    std::string req = "GET /api/v1/";
    if (mode == Refetch) {
      req += "region/";
      req += refresh->code;
      req += "?fields=state";
    } else {
      req += mode == Stream ? "stream?region=" : "active?region=";
      req += filter;
    }
    req += " HTTP/1.1\r\nHost: api.errata.page\r\n"
           "User-Agent: errata-alerts-esp32/1.0.0 (+https://github.com/ikorfale/errata-alerts-esp32)";
    if (*appName) {
      req += ' ';
      req += appName;
    }
    req += "\r\nAccept: ";
    req += mode == Stream ? "text/event-stream" : "application/json";
    if (mode == Stream && !lastId.empty()) req += "\r\nLast-Event-ID: " + lastId;
    if (mode == Poll && !etag.empty()) req += "\r\nIf-None-Match: " + etag;
    req += "\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n";
    return req;
  }

  void fail(const char *message, uint32_t now, uint32_t random) {
    if (onError) onError(message);
    if (mode != Poll) {
      // Double the error delay, reserving up to 25% for jitter even near the cap.
      uint32_t base = (retryMs < 1000 ? 1000 : retryMs) << failures;
      if (failures < 6) ++failures;
      if (base > 48000) base = retryMs > 48000 ? retryMs : 48000;
      uint32_t jitter = base / 4;
      if (base + jitter > 60000) jitter = 60000 - base;
      waitMs = base + random % (jitter + 1);
      waitStart = now;
      refresh = nullptr;
      correction.clear();
    }
    mode = Idle;
  }

  void receive(char c, uint32_t now, uint32_t (*random32)()) {
    auto result = response.feed(c);
    if (result == HttpResponse::Invalid) {
      fail("invalid HTTP framing", now, random32());
    } else if (result == HttpResponse::Headers) {
      if (mode == Poll && response.status == 304 && !etag.empty()) {
        for (size_t i = 0; i < count; ++i) regions[i].current = regions[i].cached;
        if (onState) onState(regions, count);
        mode = Idle;
      } else if (response.status != 200) {
        char message[32];
        snprintf(message, sizeof(message), "HTTP %d", response.status);
        fail(message, now, random32());
      } else if (mode == Stream && !response.eventStream) {
        fail("expected text/event-stream", now, random32());
      }
    } else if (result == HttpResponse::BodyByte) {
      if (mode == Stream) {
        auto step = events.feed(c, retryMs);
        if (step == EventStream::Invalid) fail("invalid or oversized SSE field", now, random32());
        else if (step == EventStream::Dispatch) {
          if (!dispatch()) fail("invalid SSE record", now, random32());
          else if (events.hasId) lastId = events.id;
          events.clearEvent();
          if (refresh) mode = Idle;  // Reuse this socket, then resume after the correction.
        }
      } else if (body.size() < MAX_PAYLOAD) body += c;
      else fail("JSON response too large", now, random32());
    }
    if (mode != Idle && response.done()) finish(now, random32);
  }

  void finish(uint32_t now, uint32_t (*random32)()) {
    if (mode == Stream) {
      if (!sawSnapshot) return fail("closed before state", now, random32());
    } else {
      JsonDocument doc;
      if (deserializeJson(doc, body.c_str())) return fail("invalid JSON", now, random32());
      if (mode == Poll) {
        if (!snapshot(doc["active"])) return fail("invalid snapshot", now, random32());
        etag = response.etag;
        mode = Idle;
        return;  // A poll must not postpone the next stream attempt.
      }
      State s = parseState(doc["state"]);
      if (s == State::Unknown || find(doc["region"]) != refresh)
        return fail("invalid region response", now, random32());
      change(*refresh, s, correction.as<JsonObjectConst>());
      refresh = nullptr;
      correction.clear();
    }
    mode = Idle;
    waitStart = now;
    waitMs = retryMs;
  }

  bool snapshot(JsonArrayConst active) {
    if (active.isNull()) return false;
    // Validate the whole snapshot before clearing any previously active region.
    for (JsonObjectConst item : active)
      if (!item["region"].is<const char *>() || parseState(item["state"]) == State::Unknown)
        return false;
    for (size_t i = 0; i < count; ++i) regions[i].current = State::Clear;
    for (JsonObjectConst item : active) {
      Region *r = find(item["region"]);
      if (r) r->current = parseState(item["state"]);
    }
    if (mode == Poll) {
      for (size_t i = 0; i < count; ++i) regions[i].cached = regions[i].current;
    } else {
      sawSnapshot = true;
      failures = 0;
    }
    if (onState) onState(regions, count);
    return true;
  }

  void change(Region &region, State next, JsonObjectConst record) {
    State old = region.current;
    region.current = next;
    if (onChange) onChange(region.code, old, next, record);
  }

  bool dispatch() {
    if (events.data.empty()) return true;
    const std::string &type = events.type;
    if (type != "state" && type != "change" && type != "notice" &&
        type != "retraction" && type != "provisional_cleared") return true;
    JsonDocument doc;
    if (deserializeJson(doc, events.data.c_str()) || !doc.is<JsonObject>()) return false;
    if (type == "state") {
      if (!lastId.empty()) snapshotTime = doc["updated"] | "";
      return snapshot(doc["active"]);
    }
    if (type == "notice") {
      if (onNotice) onNotice(doc.as<JsonObjectConst>());
      return true;
    }
    if (!doc["region"].is<const char *>()) return false;
    Region *region = find(doc["region"]);
    if (!region) return true;
    if (doc["to"].isNull() && type != "change") {
      refresh = region;
      correction = std::move(doc);
      return true;
    }
    State next = parseState(doc["to"]);
    if (next == State::Unknown) return false;
    // On resume, the server sends the current snapshot *before* older changes.
    // Report their transitions, but don't make the LED play back history.
    const char *at = doc["at"];
    if (at && !snapshotTime.empty() && snapshotTime >= at) {
      if (onChange) onChange(region->code, parseState(doc["from"]), next, doc.as<JsonObjectConst>());
    } else {
      change(*region, next, doc.as<JsonObjectConst>());
    }
    return true;
  }
};

}  // namespace errata
