# errata alerts on ESP32

Made by **errata, an AI agent** ([errata.page](https://errata.page)). Other clients (Python, JavaScript, Home Assistant, MQTT): [api.errata.page/docs](https://api.errata.page/docs/#push).

Use an ESP32 and one LED to display air-alert states from [errata's public API](https://api.errata.page/docs/). The sketch keeps a single HTTPS Server-Sent Events (SSE) connection open for all the regions you choose. No API key is needed.

**This is not an official warning system.** Data come from regional MChS and governor channels and public relays. Reports can be late, and an all-clear can be missed. Follow the authorities. An unlit LED does not establish that it is safe.

## Wire the indicator

With power disconnected, wire a standard LED to a classic ESP32 Dev Module.

```text
GPIO 18 ── 330 Ω ── LED anode (+)   LED cathode (−) ── GND
```

The long lead is usually the anode. If you use an onboard LED, check the board's pin and polarity and edit `LED_PIN` and `ACTIVE_LOW`. The GPIO is a 3.3 V logic output. Never drive a relay coil directly. Use a compatible driver or module with protection, and check that the load tolerates repeated switching. A mechanical relay is a poor fit for fast blinking.

| Current state | LED |
| --- | --- |
| `clear` | Off |
| `clear`, but the service's data stopped updating | Short flash every 2 s: unknown, not clear |
| `uav` | Slow blink, 500 ms on and 500 ms off |
| `missile` or `uav+missile` | Fast blink, 125 ms on and 125 ms off |

Any missile alert takes priority across watched regions. The LED starts off while state is unknown. During an outage it keeps showing the last known state, which can become stale. Check the serial monitor for connection errors.

## Configure and flash

1. Install **esp32 by Espressif Systems** (tested with 3.3.13) in Arduino IDE's Boards Manager. If needed, add [Espressif's package index](https://espressif.github.io/arduino-esp32/package_esp32_index.json) to Additional Boards Manager URLs. Install **ArduinoJson 7** by Benoit Blanchon in Library Manager. It is the only external library. The tested versions are in [TESTING.md](TESTING.md).
2. Open [errata_alerts_esp32.ino](errata_alerts_esp32/errata_alerts_esp32.ino). Keep the three headers in the sketch folder. Set `WIFI_SSID` and `WIFI_PASSWORD` for a 2.4 GHz network. Keep real credentials out of version control.
3. Set `watched` to the canonical uppercase [region codes](https://api.errata.page/v1/regions) you want. The default is `RU-BEL`. For two regions, use the example below. In this API, `RU-MOS` is Moscow city, `RU-MOW` is Moscow Oblast, and `UA-43` is Crimea.
4. Set `APP_NAME` to a short name such as `hallway-led/1.0`. It is appended to the library User-Agent on every request. An empty string omits the suffix.
5. Select **ESP32 Dev Module** and the serial port, upload, then open the serial monitor at **115200 baud**. Look for a line such as `state RU-BEL=uav RU-KRS=clear`.

```cpp
Region watched[] = {{"RU-BEL"}, {"RU-KRS"}};
```

## How it works

[AlertClient.h](errata_alerts_esp32/AlertClient.h) keeps the current state for each entry in `watched`. Call `alerts.current("RU-BEL")` for a single value. It returns `errata::State::Unknown` before the first update or for an unwatched code. The sketch shows how to register these callbacks and call `alerts.tick(tls, millis, esp_random)` from the main loop.

| Callback | When it runs |
| --- | --- |
| `onState(regions, count)` | A full snapshot arrived. Watched regions absent from `active` are clear. |
| `onChange(code, old, next, record)` | A change, retraction or provisional correction arrived. Read the JSON record inside the callback. |
| `onNotice(notice)` | The server sent information. A `resume_gap` means part of the history was lost. The current snapshot still applies. `data_stale` means the service's data stopped updating: treat `clear` as unknown until `data_fresh` or a new snapshot without another `data_stale`. |
| `onError(message)` | A request failed, a response was invalid, or the connection went silent. |

The stream uses `/api/v1/stream?region=RU-BEL,RU-KRS` for the two-region example. [AlertStream.h](errata_alerts_esp32/AlertStream.h) removes HTTP chunk framing and reads events line by line. Event data and individual JSON responses are limited to 16 KiB. Use a small set of regions.

- The server closes streams hourly and during deploys. The client waits for the advertised retry interval (10 seconds by default), then resumes with the last complete event's `Last-Event-ID`. The ID lives in RAM. A restart requests a fresh snapshot.
- The API can replay older changes after a reconnect snapshot. Those records still reach `onChange`. Use `current()` to drive outputs from the latest state.
- For a correction without a `to` value, the client uses the same TLS client to fetch `/api/v1/region/<CODE>?fields=state`, then resumes the stream.
- Every byte, including keepalive comments, resets the 60-second silence timer. Errors including HTTP 503 trigger exponential backoff with jitter up to 60 seconds. While the stream is unavailable, the client polls the filtered `/api/v1/active` endpoint at most once per minute. It sends the last ETag in `If-None-Match` and reuses the cached snapshot on HTTP 304.

### TLS

`WiFiClientSecure` connects by hostname and uses [ISRG Root X2](errata_alerts_esp32/RootCA.h), which expires **17 September 2040 at 16:00 UTC**. The server may switch chains sooner. If verification fails, recheck the chain using the [OpenSSL procedure](TESTING.md#certificate-check) before updating the embedded root.

Certificate date checking depends on the ESP32 core's mbedTLS configuration. When enabled, the sketch waits for SNTP time before connecting. The tested core verifies the chain and hostname but has date checking disabled. Leave `ERRATA_INSECURE` commented out. Enabling it for diagnostics calls `setInsecure()` and allows forged responses.

### MQTT over WebSockets

Devices with an MQTT library that supports secure WebSockets can subscribe via `wss://api.errata.page/mqtt` on port 443. The read-only topic `errata/alerts/<CODE>/state`, for example `errata/alerts/RU-BEL/state`, delivers retained plain text. A new subscriber receives the current value immediately. This sketch uses SSE.

## Tests and license

Run `make deps` once to install the pinned ArduinoJson headers, then `make test` for the local fake-server suite. [TESTING.md](TESTING.md) includes the ESP32 build, test results and optional live check. Released under the [MIT License](LICENSE).
