// Run the sketch's client against a loopback server. The optional live test
// uses a TLS bridge on loopback and real time instead of the accelerated clock.
#include "AlertClient.h"
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

class LoopbackSocket {
 public:
  explicit LoopbackSocket(uint16_t port) : port(port) {}

  bool connect(const char *, int, int) {
    fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    return ::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
  }

  size_t write(const uint8_t *data, size_t size) {
    return send(fd, data, size, MSG_NOSIGNAL);
  }

  int read(uint8_t *buf, size_t size) {
    int n = recv(fd, buf, size, MSG_DONTWAIT);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) stop();
    return n;
  }

  bool connected() { return fd >= 0; }
  void stop() {
    if (fd >= 0) close(fd);
    fd = -1;
  }

 private:
  int fd = -1;
  uint16_t port;
};

unsigned speed = 100;

unsigned long clockMs() {
  using namespace std::chrono;
  static auto start = steady_clock::now();
  auto elapsed = duration_cast<microseconds>(steady_clock::now() - start);
  return elapsed.count() * speed / 1000;
}

int main(int argc, char **argv) {
  if (argc != 2 && argc != 3) return 2;
  if (argc == 3) speed = 1;
  setvbuf(stdout, nullptr, _IOLBF, 0);
  LoopbackSocket socket(atoi(argv[1]));
  errata::Region regions[] = {{"RU-BEL"}, {"RU-KRS"}};
  errata::AlertClient alerts(regions, speed == 1 ? "live-smoke" : "test-probe");
  alerts.onState = [](const errata::Region *regions, size_t count) {
    printf("state");
    for (size_t i = 0; i < count; ++i)
      printf(" %s=%s", regions[i].code, name(regions[i].current));
    puts("");
  };
  alerts.onChange = [](const char *code, errata::State old, errata::State next, JsonObjectConst) {
    printf("change %s %s -> %s\n", code, name(old), name(next));
  };
  alerts.onNotice = [](JsonObjectConst notice) { printf("notice %s\n", notice["type"] | "info"); };
  alerts.onError = [](const char *message) { printf("error %s\n", message); };

  for (;;) {
    alerts.tick(socket, clockMs, []() -> uint32_t { return 1234; });
    usleep(1000);
  }
}
