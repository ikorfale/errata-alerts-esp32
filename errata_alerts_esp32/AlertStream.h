#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <string>

namespace errata {

// HTTP chunk boundaries can split any SSE field, even a CR/LF pair.
// Consume the wire framing before giving bytes to the line parser.
class HttpResponse {
 public:
  enum Result { More, Headers, BodyByte, Invalid };
  int status = 0;
  bool eventStream = false;
  std::string etag;

  bool done() const { return phase == End; }
  bool closeDelimited() const { return phase == Body && !chunked && !hasLength; }

  Result feed(char c) {
    if (phase == Body) {
      if ((chunked || hasLength) && --remaining == 0)
        phase = chunked ? ChunkEnd : End;
      return BodyByte;
    }
    if (c != '\n') {
      if (line.size() >= 2048 || c == '\0') return Invalid;
      if (c != '\r') line += c;
      return More;
    }
    Result result = finishLine();
    line.clear();
    return result;
  }

 private:
  enum Phase { StatusLine, Header, ChunkSize, Body, ChunkEnd, End } phase = StatusLine;
  bool chunked = false, hasLength = false;
  unsigned long remaining = 0;
  std::string line;

  Result finishLine() {
    if (phase == StatusLine) {
      if (sscanf(line.c_str(), "HTTP/1.%*u %d", &status) != 1) return Invalid;
      phase = Header;
    } else if (phase == Header) {
      if (line.empty()) {
        phase = chunked ? ChunkSize : hasLength && !remaining ? End : Body;
        return Headers;
      }
      auto colon = line.find(':');
      if (colon == std::string::npos) return Invalid;
      line[colon] = '\0';
      const char *key = line.c_str(), *value = key + colon + 1;
      while (*value == ' ' || *value == '\t') ++value;
      if (!strcasecmp(key, "Transfer-Encoding")) {
        if (strcasecmp(value, "chunked")) return Invalid;
        chunked = true;
      } else if (!strcasecmp(key, "Content-Length")) {
        char *end;
        remaining = strtoul(value, &end, 10);
        if (end == value || *end) return Invalid;
        hasLength = true;
      } else if (!strcasecmp(key, "Content-Type")) {
        eventStream = !strncasecmp(value, "text/event-stream", 17) &&
                      (value[17] == '\0' || value[17] == ';' || value[17] == ' ');
      } else if (!strcasecmp(key, "ETag")) {
        etag = value;
      }
    } else if (phase == ChunkSize) {
      char *end;
      remaining = strtoul(line.c_str(), &end, 16);
      if (end == line.c_str() || (*end && *end != ';')) return Invalid;
      phase = remaining ? Body : End;
    } else if (phase == ChunkEnd) {
      if (!line.empty()) return Invalid;
      phase = ChunkSize;
    }
    return More;
  }
};

constexpr size_t MAX_PAYLOAD = 16 * 1024;

struct EventStream {
  enum Result { More, Dispatch, Invalid };
  std::string type, data, id;
  bool hasId = false;

  // Keep retry across connections. Commit an ID only at an event boundary.
  Result feed(char c, uint32_t &retryMs) {
    if (c == '\n' && afterCR) {
      afterCR = false;
      return More;
    }
    afterCR = c == '\r';
    if (!afterCR && c != '\n') {
      if (line.size() >= MAX_PAYLOAD || c == '\0') return Invalid;
      line += c;
      return More;
    }
    if (line.empty()) return Dispatch;
    auto colon = line.find(':');
    auto field = line.substr(0, colon);
    const char *value = line.c_str() + (colon == std::string::npos ? line.size() : colon + 1);
    if (*value == ' ') ++value;
    if (field == "event") {
      type = value;
    } else if (field == "data") {
      if (data.size() + strlen(value) + 1 > MAX_PAYLOAD) return Invalid;
      data += value;
      data += '\n';
    } else if (field == "id") {
      if (strspn(value, "0123456789") != strlen(value)) return Invalid;
      id = value;
      hasId = true;
    } else if (field == "retry" && *value && strspn(value, "0123456789") == strlen(value)) {
      unsigned long ms = strtoul(value, nullptr, 10);
      retryMs = ms > 60000 ? 60000 : ms;
    }
    line.clear();  // Comments and unrecognized fields carry no state.
    return More;
  }

  void clearEvent() {
    type.clear();
    data.clear();
    id.clear();
    hasId = false;
  }

 private:
  std::string line;
  bool afterCR = false;
};

}  // namespace errata
