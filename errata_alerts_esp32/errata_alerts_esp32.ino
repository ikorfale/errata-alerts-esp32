// errata air-alert indicator. Follow official warnings, even when this LED is off.
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Ticker.h>
#include <ArduinoJson.h>
#include <atomic>
#include <time.h>
#include "AlertClient.h"
#include "RootCA.h"

using errata::Region;
using errata::State;

// Edit these settings before flashing. Use canonical, uppercase API codes.
const char WIFI_SSID[] = "YOUR_WIFI_SSID";
const char WIFI_PASSWORD[] = "YOUR_WIFI_PASSWORD";
const char APP_NAME[] = "desk-led/1.0";  // Appended to the User-Agent. May be empty.
Region watched[] = {{"RU-BEL"}};        // e.g. {{"RU-BEL"}, {"RU-KRS"}}
constexpr uint8_t LED_PIN = 18;
constexpr bool ACTIVE_LOW = false;
// #define ERRATA_INSECURE  // Diagnostics only. Disables authentication of the server.

WiFiClientSecure tls;
errata::AlertClient alerts(watched, APP_NAME);
Ticker indicator;
std::atomic<uint32_t> halfPeriodMs{0};
std::atomic<bool> dataOld{false};  // The service said its own data stopped updating.

void updateIndicator() {
  uint32_t period = 0;
  for (const auto &region : watched) {
    if (region.current == State::Missile || region.current == State::Both) {
      period = 125;
      break;
    }
    if (region.current == State::Uav) period = 500;
  }
  halfPeriodMs.store(period);
}

// The ESP32 timer keeps the LED blinking during DNS and TLS handshakes.
void drivePin() {
  uint32_t period = halfPeriodMs.load();
  bool on = period ? (millis() / period) % 2 == 0
                   : dataOld.load() && millis() % 2000 < 100;
  digitalWrite(LED_PIN, on != ACTIVE_LOW ? HIGH : LOW);
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  drivePin();
  indicator.attach_ms(25, drivePin);

  alerts.onState = [](const Region *regions, size_t count) {
    dataOld.store(false);  // If the data are old, a data_stale notice follows the snapshot.
    Serial.print("state");
    for (size_t i = 0; i < count; ++i)
      Serial.printf(" %s=%s", regions[i].code, errata::name(regions[i].current));
    Serial.println();
    updateIndicator();
  };
  alerts.onChange = [](const char *code, State old, State next, JsonObjectConst record) {
    Serial.printf("change %s %s -> %s ", code, errata::name(old), errata::name(next));
    serializeJson(record, Serial);
    Serial.println();
    updateIndicator();
  };
  alerts.onNotice = [](JsonObjectConst notice) {
    const char *type = notice["type"] | "";
    if (!strcmp(type, "data_stale")) dataOld.store(true);
    if (!strcmp(type, "data_fresh")) dataOld.store(false);
    Serial.print("notice ");
    serializeJson(notice, Serial);
    Serial.println();
  };
  alerts.onError = [](const char *message) {
    Serial.printf("error %s (keeping last known state)\n", message);
  };

#ifdef ERRATA_INSECURE
  Serial.println("WARNING: TLS certificate verification disabled");
  tls.setInsecure();
#else
  tls.setCACert(ERRATA_ROOT_CA);
#endif
  tls.setHandshakeTimeout(12);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.println("Waiting for Wi-Fi");
#if defined(MBEDTLS_HAVE_TIME_DATE) && !defined(ERRATA_INSECURE)
  Serial.println("Waiting for UTC time for certificate date checks");
  configTime(0, 0, "pool.ntp.org", "time.google.com");
#endif
}

void loop() {
  static uint32_t lastAttempt = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastAttempt >= 30000) {
      Serial.println("Wi-Fi disconnected, retrying");
      WiFi.reconnect();
      lastAttempt = millis();
    }
    delay(100);
    return;
  }
#if defined(MBEDTLS_HAVE_TIME_DATE) && !defined(ERRATA_INSECURE)
  if (time(nullptr) < 1735689600) {  // Wait for SNTP before checking certificate dates.
    delay(100);
    return;
  }
#endif
  alerts.tick(tls, millis, esp_random);
  delay(5);
}
