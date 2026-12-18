# Verification

Tested on 18 December 2026 UTC on Linux x86-64. The Arduino sketch was cross-compiled. The network tests ran the same C++ client and parsers on the host. No physical board, Wi-Fi radio, LED or relay was exercised.

## Offline suite

Use GNU Make, a C++17 compiler and Python 3. The one-time dependency setup needs curl, sha256sum and unzip. The Makefile checks the ArduinoJson 7.4.3 ZIP against its pinned SHA-256. To use an existing installation without downloading anything, run `make test ARDUINOJSON_DIR=/path/to/ArduinoJson/src`.

```sh
make deps
make test
```

The run used g++ 15.2.0 with `-std=c++17 -Wall -Wextra -Werror`, ArduinoJson 7.4.3 and Python 3.14.4. The Python server listens only on loopback. The C++ test adapter accelerates elapsed time by 100× so the real 60-second client timeout takes 0.6 seconds. The [workflow](.github/workflows/test.yml) installs the headers and runs only the offline suite.

```text
test_503_fallback_and_recovery (__main__.ClientTest.test_503_fallback_and_recovery) ... ok
test_bad_snapshot_does_not_clear_an_alert (__main__.ClientTest.test_bad_snapshot_does_not_clear_an_alert) ... ok
test_chunked_stream_and_interrupted_event (__main__.ClientTest.test_chunked_stream_and_interrupted_event) ... ok
test_corrections (__main__.ClientTest.test_corrections) ... ok
test_keepalives_then_silence (__main__.ClientTest.test_keepalives_then_silence) ... ok
test_replay_does_not_replace_newer_snapshot (__main__.ClientTest.test_replay_does_not_replace_newer_snapshot) ... ok
test_snapshot_change_and_resume (__main__.ClientTest.test_snapshot_change_and_resume) ... ok

----------------------------------------------------------------------
Ran 7 tests in 4.044s

OK
```

The tests check the request paths and User-Agent, retries after server close, `Last-Event-ID`, multiline records, chunk boundaries, a missing final blank line, `resume_gap`, fallback timing, ETag/304 reuse and return to streaming.

All seven tests also passed with AddressSanitizer and UndefinedBehaviorSanitizer enabled at the default optimization level. An extra build combining `-O1`, sanitizers and `-Werror` stopped on a GCC `maybe-uninitialized` diagnostic in ArduinoJson 7.4.3 (`CollectionIterator::nextId_`). The normal host and ESP32 builds passed.

For the correction lookup, a live request to `/api/v1/region?region=RU-BEL` returned HTTP 404 and suggested `/api/v1/region/RU-BEL`. The client uses the [documented path](https://api.errata.page/docs/) with `?fields=state`. The fake server checks that request and the subsequent resume ID.

## ESP32 build

Arduino CLI 1.6.1, Espressif core 3.3.13 and ArduinoJson 7.4.3 were installed in an isolated directory under the project without root. The equivalent commands for a configured Arduino CLI installation are below.

```sh
index=https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core update-index --additional-urls "$index"
arduino-cli core install esp32:esp32@3.3.13 --additional-urls "$index"
arduino-cli lib install ArduinoJson@7.4.3
arduino-cli compile --jobs 4 --fqbn esp32:esp32:esp32 errata_alerts_esp32
```

The default build with TLS verification enabled exited successfully.

```text
Sketch uses 1042585 bytes (79%) of program storage space. Maximum is 1310720 bytes.
Global variables use 48336 bytes (14%) of dynamic memory, leaving 279344 bytes for local variables. Maximum is 327680 bytes.
```

## Certificate check

OpenSSL 3.5.5 showed `errata.page` (valid for `api.errata.page`) → Let's Encrypt YE1 → Root YE → ISRG Root X2. The server also supplied an X2 certificate cross-signed by X1. The embedded certificate is the [self-signed ISRG Root X2](https://letsencrypt.org/certs/isrg-root-x2.pem). It matched the system's copy byte for byte. The TLS 1.2 check using just that root returned `Verify return code: 0 (ok)`.

```sh
sed -n 's/.*R"PEM(//; /END CERTIFICATE/s/)PEM";$//; /BEGIN CERTIFICATE/,/END CERTIFICATE/p' \
  errata_alerts_esp32/RootCA.h > /tmp/errata-root.pem
openssl x509 -in /tmp/errata-root.pem -noout -subject -enddate -fingerprint -sha256
openssl s_client -connect api.errata.page:443 -servername api.errata.page \
  -tls1_2 -showcerts -verify_hostname api.errata.page -verify_return_error \
  -CAfile /tmp/errata-root.pem -no-CApath -no-CAstore </dev/null
```

```text
notAfter=Sep 17 16:00:00 2040 GMT
sha256 Fingerprint=69:72:9B:8E:15:A8:6E:FC:17:7A:57:AF:B7:17:1D:FC:64:AD:D2:8C:2F:CA:8C:F1:50:7E:34:45:3C:CB:14:70
```

## Live smoke test

After the offline tests passed, `make smoke` opened **one** SSE connection at about 04:41 UTC. [tests/live.py](tests/live.py) passed the host client's HTTP request and response through a Python TLS socket using only the embedded root and hostname verification. The C++ client ran with a real-time clock. It parsed the initial state and notice. The data at 20.1 seconds was consistent with an idle keepalive.

```text
python3 tests/live.py .build/client
GET /api/v1/stream?region=RU-BEL,RU-KRS HTTP/1.1 TLSv1.3
0.1s  1047 bytes
20.1s  18 bytes
state RU-BEL=clear RU-KRS=clear
notice info
PASS (one connection, 30 seconds)
```

This opt-in target exits after 30 seconds and fails if the client does not report a state. It is excluded from CI.
