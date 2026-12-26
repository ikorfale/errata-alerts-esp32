# Changes

## Unreleased

- The LED gives a short flash every 2 s when no alert is on but the service reports that its data stopped updating (`data_stale`). Before, it stayed dark, which reads as clear.

## 1.0.0 · 2026-12-18

- Added an Arduino ESP32 example with Wi-Fi, verified HTTPS, an embedded ISRG Root X2 certificate and a configurable LED or relay output.
- Added a filtered SSE client with per-region state, callbacks, notices, corrections and a current-state lookup. The indicator gives missile alerts priority and keeps blinking through reconnects.
- Added event-ID resume, replay handling, retry timing, jittered backoff, idle detection and conditional polling during outages.
- Added local fake-server tests, a GitHub Actions workflow and an opt-in live smoke test. Recorded the ESP32 build, certificate check and live output in [TESTING.md](TESTING.md).
- Documented wiring, configuration, API behavior, limitations and the MQTT over WebSockets option. Added the MIT license.
