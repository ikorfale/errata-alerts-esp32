CXX ?= g++
ARDUINOJSON_DIR ?= .build/ArduinoJson-7.4.3/src
ARDUINOJSON_SHA256 := cd8d2f7e4f06eb7e215beecb0de5326a82d047a994e84246572ad73ddc52746f
CPPFLAGS += -Ierrata_alerts_esp32 -I$(ARDUINOJSON_DIR)
CXXFLAGS += -std=c++17 -Wall -Wextra -Werror
HEADERS := errata_alerts_esp32/AlertClient.h errata_alerts_esp32/AlertStream.h

.PHONY: test deps smoke clean
test: .build/client
	python3 tests/test_server.py .build/client -v

smoke: .build/client
	python3 tests/live.py .build/client

deps: $(ARDUINOJSON_DIR)/ArduinoJson.h

.build/ArduinoJson-7.4.3/src/ArduinoJson.h:
	mkdir -p .build
	curl -fsSL https://downloads.arduino.cc/libraries/github.com/bblanchon/ArduinoJson-7.4.3.zip -o .build/ArduinoJson.zip
	echo "$(ARDUINOJSON_SHA256)  .build/ArduinoJson.zip" | sha256sum -c -
	unzip -qo .build/ArduinoJson.zip -d .build

.build/client: tests/client.cpp $(HEADERS) $(ARDUINOJSON_DIR)/ArduinoJson.h
	mkdir -p .build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

clean:
	rm -rf .build
