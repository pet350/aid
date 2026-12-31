CC ?= gcc
PREFIX ?= /usr/local
SYSCONFDIR ?= /etc
PYTHON ?= python3
# Optional daemon subsystems are enabled by default.
# Override at build time: make WITH_LDAP=0 WITH_PLUGINS=0
# These switches control compilation, not runtime enablement in aid.conf.
WITH_LDAP ?= 1
WITH_PLUGINS ?= 1
PLUGIN_DIR ?= $(PREFIX)/lib/aid/plugins
PLUGIN_CFLAGS ?= -O2 -Wall -Wextra -Wpedantic -std=c11
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic -std=c11 -pthread
PKGS = libcurl json-c openssl
CFLAGS += $(shell pkg-config --cflags $(PKGS)) -D_GNU_SOURCE -MMD -MP
LDLIBS += $(shell pkg-config --libs $(PKGS)) -pthread
ifeq ($(WITH_PLUGINS),1)
CFLAGS += -DWITH_PLUGINS -DAID_PLUGIN_DIR='"$(PLUGIN_DIR)"'
LDLIBS += -ldl
else ifneq ($(WITH_PLUGINS),0)
$(error WITH_PLUGINS must be 0 or 1)
endif
ifeq ($(WITH_LDAP),1)
CFLAGS += -DWITH_LDAP
LDLIBS += -lldap -llber
else ifneq ($(WITH_LDAP),0)
$(error WITH_LDAP must be 0 or 1)
endif
SRC = common/file_protocol.c src/file_transfer.c common/conversation.c common/memory_protocol.c src/session_memory.c src/main.c src/daemon_context.c src/logging.c src/config.c src/commands.c src/help.c src/environment.c src/crypto.c src/auto_chunk.c src/ai_retry.c src/openai.c src/gemini.c src/ai_provider.c src/io.c src/session_manager.c src/plugin_manager.c src/ai_tools.c src/gemini_tools.c src/openai_tools.c src/ldap_auth.c
OBJ = $(SRC:.c=.o)
DEP = $(OBJ:.o=.d) src/keygen.d src/crypt_tool.d
BUILD_CONFIG = .aid-build-config
TARGET = aid
KEYGEN = aid-keygen
CRYPT = aid-crypt
all: $(TARGET) $(KEYGEN) $(CRYPT)

# Remember the effective options. Only change the stamp when they change,
# so switching build variants rebuilds all dependent objects even without
# make clean. A normal repeated build remains incremental.
.PHONY: FORCE build-options
FORCE:
$(BUILD_CONFIG): FORCE
	@set -e; \
	printf '%s\n' 'WITH_LDAP=$(WITH_LDAP)' 'WITH_PLUGINS=$(WITH_PLUGINS)' \
	    'PREFIX=$(PREFIX)' 'PLUGIN_DIR=$(PLUGIN_DIR)' > $@.tmp; \
	if cmp -s $@.tmp $@; then \
	    rm -f $@.tmp; \
	else \
	    mv -f $@.tmp $@; \
	    printf 'AID build: WITH_LDAP=%s WITH_PLUGINS=%s PREFIX=%s\n' \
	        '$(WITH_LDAP)' '$(WITH_PLUGINS)' '$(PREFIX)'; \
	fi

$(OBJ) src/keygen.o src/crypt_tool.o: $(BUILD_CONFIG)

# Display the effective options for this invocation, without building.
build-options:
	@printf '%s\n' 'WITH_LDAP=$(WITH_LDAP)' 'WITH_PLUGINS=$(WITH_PLUGINS)' \
	    'PREFIX=$(PREFIX)' 'PLUGIN_DIR=$(PLUGIN_DIR)'

$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)
$(KEYGEN): src/keygen.o src/crypto.o
	$(CC) $(CFLAGS) -o $@ src/keygen.o src/crypto.o $(LDLIBS)
$(CRYPT): src/crypt_tool.o src/crypto.o
	$(CC) $(CFLAGS) -o $@ src/crypt_tool.o src/crypto.o $(LDLIBS)
.PHONY: all clean test install plugins plugin-weather install-example-plugin install-weather-plugin test-plugins test-chunk test-weather test-ai-tools
WEATHER_SRC = plugins/weather/weather.c plugins/weather/weather_http.c plugins/weather/weather_data.c
WEATHER_HEADERS = plugins/weather/weather.h include/aid_plugin.h
WEATHER_PKGS = libcurl json-c
plugins: plugins/example/example.so plugin-weather plugin-maps plugin-calculator plugin-recipes plugin-dns plugin-web
ifeq ($(WITH_LDAP),1)
plugins: plugin-ldap
endif
plugin-weather: plugins/weather/weather.so
plugins/weather/weather.so: $(WEATHER_SRC) $(WEATHER_HEADERS)
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(WEATHER_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -o $@ $(WEATHER_SRC) $(shell pkg-config --libs $(WEATHER_PKGS)) -lm
install-weather-plugin: plugin-weather
	install -Dm755 plugins/weather/weather.so $(DESTDIR)$(PLUGIN_DIR)/weather.so

test-weather: plugin-weather
	mkdir -p tests/build
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(WEATHER_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -DAID_WEATHER_TEST -o tests/build/weather-test.so $(WEATHER_SRC) $(shell pkg-config --libs $(WEATHER_PKGS)) -lm
	$(PYTHON) tests/test_weather.py tests/build/weather-test.so plugins/weather/weather.so $(WEATHER_DAEMON)
.PHONY: plugin-maps install-maps-plugin test-maps
MAPS_SRC = plugins/maps/maps.c plugins/maps/maps_http.c plugins/maps/maps_data.c
MAPS_HEADERS = plugins/maps/maps.h include/aid_plugin.h
MAPS_PKGS = libcurl json-c
plugin-maps: plugins/maps/maps.so
plugins/maps/maps.so: $(MAPS_SRC) $(MAPS_HEADERS)
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(MAPS_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -o $@ $(MAPS_SRC) $(shell pkg-config --libs $(MAPS_PKGS)) -lm
install-maps-plugin: plugin-maps
	install -Dm755 plugins/maps/maps.so $(DESTDIR)$(PLUGIN_DIR)/maps.so
test-maps: plugin-maps
	mkdir -p tests/build
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(MAPS_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -DAID_MAPS_TEST -o tests/build/maps-test.so $(MAPS_SRC) $(shell pkg-config --libs $(MAPS_PKGS)) -lm
	$(PYTHON) tests/test_maps.py tests/build/maps-test.so plugins/maps/maps.so $(MAPS_DAEMON)
# Calculator is standalone: no libcurl, LDAP or OpenSSL dependency.
.PHONY: plugin-calculator install-calculator-plugin test-calculator
CALCULATOR_SRC = plugins/calculator/calculator.c plugins/calculator/calculator_eval.c plugins/calculator/calculator_units.c
CALCULATOR_HEADERS = plugins/calculator/calculator.h include/aid_plugin.h
plugin-calculator: plugins/calculator/calculator.so
plugins/calculator/calculator.so: $(CALCULATOR_SRC) $(CALCULATOR_HEADERS)
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags json-c) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -o $@ $(CALCULATOR_SRC) $(shell pkg-config --libs json-c) -lm
install-calculator-plugin: plugin-calculator
	install -Dm755 plugins/calculator/calculator.so $(DESTDIR)$(PLUGIN_DIR)/calculator.so
test-calculator: plugin-calculator
	$(PYTHON) tests/test_calculator.py plugins/calculator/calculator.so $(CALCULATOR_DAEMON)
# Recipes is offline by default; opt-in online discovery uses libcurl.
.PHONY: plugin-recipes install-recipes-plugin test-recipes
RECIPES_SRC = plugins/recipes/recipes.c plugins/recipes/recipes_library.c plugins/recipes/recipes_query.c plugins/recipes/recipes_builtin.c \
    plugins/recipes/recipes_websearch.c plugins/recipes/recipes_http.c plugins/recipes/recipes_mealdb.c plugins/recipes/recipes_wikibooks.c \
    plugins/recipes/recipes_state.c plugins/recipes/recipes_detail_online.c
RECIPES_PKGS = libcurl json-c
RECIPES_HEADERS = plugins/recipes/recipes.h include/aid_plugin.h
plugin-recipes: plugins/recipes/recipes.so
plugins/recipes/recipes.so: $(RECIPES_SRC) $(RECIPES_HEADERS)
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(RECIPES_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -o $@ $(RECIPES_SRC) $(shell pkg-config --libs $(RECIPES_PKGS)) -pthread
install-recipes-plugin: plugin-recipes
	install -Dm755 plugins/recipes/recipes.so $(DESTDIR)$(PLUGIN_DIR)/recipes.so
	install -Dm644 plugins/recipes/recipes.example.json $(DESTDIR)$(PREFIX)/share/aid/recipes.example.json
test-recipes: plugin-recipes
	mkdir -p tests/build
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(RECIPES_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -DAID_RECIPES_TEST -o tests/build/recipes-test.so $(RECIPES_SRC) $(shell pkg-config --libs $(RECIPES_PKGS)) -pthread
	$(PYTHON) tests/test_recipes.py plugins/recipes/recipes.so $(RECIPES_DAEMON)
	$(PYTHON) tests/test_recipes_online.py tests/build/recipes-test.so $(RECIPES_DAEMON)
# DNS uses POSIX sockets and the existing JSON-C dependency.
.PHONY: plugin-dns install-dns-plugin test-dns
DNS_SRC = plugins/dns/dns.c plugins/dns/dns_packet.c plugins/dns/dns_query.c
DNS_HEADERS = plugins/dns/dns.h include/aid_plugin.h
plugin-dns: plugins/dns/dns.so
plugins/dns/dns.so: $(DNS_SRC) $(DNS_HEADERS)
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags json-c) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -o $@ $(DNS_SRC) $(shell pkg-config --libs json-c)
install-dns-plugin: plugin-dns
	install -Dm755 plugins/dns/dns.so $(DESTDIR)$(PLUGIN_DIR)/dns.so
test-dns: plugin-dns
	mkdir -p tests/build
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags json-c) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -DAID_DNS_TEST -o tests/build/dns-test.so $(DNS_SRC) $(shell pkg-config --libs json-c)
	$(PYTHON) tests/test_dns.py tests/build/dns-test.so plugins/dns/dns.so $(DNS_DAEMON)
# Web search is optional and uses existing libcurl/json-c dependencies.
.PHONY: plugin-web install-web-plugin test-web
WEB_SRC = plugins/web/web.c plugins/web/web_config.c plugins/web/web_http.c plugins/web/web_results.c \
    plugins/web/web_fetch.c plugins/web/web_extract.c plugins/web/web_security.c plugins/web/web_download.c
WEB_HEADERS = plugins/web/web.h include/aid_plugin.h
WEB_PKGS = libcurl json-c openssl
plugin-web: plugins/web/web.so
plugins/web/web.so: $(WEB_SRC) $(WEB_HEADERS)
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(WEB_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -o $@ $(WEB_SRC) $(shell pkg-config --libs $(WEB_PKGS)) -pthread
install-web-plugin: plugin-web
	install -Dm755 plugins/web/web.so $(DESTDIR)$(PLUGIN_DIR)/web.so
	install -Dm644 plugins/web/web.env.example $(DESTDIR)$(PREFIX)/share/aid/web.env.example
test-web: plugin-web
ifeq ($(WITH_PLUGINS),1)
test-web: $(TARGET) $(KEYGEN)
endif
test-web:
	mkdir -p tests/build
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(WEB_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -DAID_WEB_TEST -o tests/build/web-page-test.so $(WEB_SRC) $(shell pkg-config --libs $(WEB_PKGS)) -pthread
	$(CC) $(PLUGIN_CFLAGS) -Iinclude -Iplugins/web $(shell pkg-config --cflags $(WEB_PKGS)) -o tests/build/web-security-test tests/test_web_security.c plugins/web/web_security.c plugins/web/web_extract.c plugins/web/web_results.c $(shell pkg-config --libs $(WEB_PKGS))
	./tests/build/web-security-test
	$(PYTHON) tests/test_web.py plugins/web/web.so $(WEATHER_DAEMON)
	$(CC) $(PLUGIN_CFLAGS) -D_POSIX_C_SOURCE=200809L -Isrc -fPIC -shared -o tests/build/web-test-crypto.so src/crypto.c -lcrypto
ifeq ($(WITH_PLUGINS),1)
	$(MAKE) -C clients/aid-text-client
	AID_WEB_TEXT_CLIENT=clients/aid-text-client/aid-text-client AID_WEB_TEST_CRYPTO=tests/build/web-test-crypto.so $(PYTHON) tests/test_web_pages.py plugins/web/web.so tests/build/web-page-test.so $(WEATHER_DAEMON)
else
	AID_WEB_TEST_CRYPTO=tests/build/web-test-crypto.so $(PYTHON) tests/test_web_pages.py plugins/web/web.so tests/build/web-page-test.so
endif
# LDAP administration is a separate module; standalone target works even
# with WITH_LDAP=0 when OpenLDAP development libraries are installed.
.PHONY: plugin-ldap install-ldap-plugin test-ldap-plugin test-ldap-write
LDAP_PLUGIN_SRC = plugins/ldap/ldap.c plugins/ldap/ldap_config.c plugins/ldap/ldap_connection.c plugins/ldap/ldap_query.c plugins/ldap/ldap_write.c plugins/ldap/ldap_schema.c
LDAP_PLUGIN_HEADERS = plugins/ldap/ldap_plugin.h include/aid_plugin.h
plugin-ldap: plugins/ldap/ldap.so
plugins/ldap/ldap.so: $(LDAP_PLUGIN_SRC) $(LDAP_PLUGIN_HEADERS)
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags json-c) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -o $@ $(LDAP_PLUGIN_SRC) -lldap -llber -lcrypto -pthread $(shell pkg-config --libs json-c)
install-ldap-plugin: plugin-ldap
	install -Dm755 plugins/ldap/ldap.so $(DESTDIR)$(PLUGIN_DIR)/ldap.so
	install -Dm644 plugins/ldap/ldap.conf.example $(DESTDIR)$(PREFIX)/share/aid/ldap-plugin.conf.example
	@set -e; dir="$(DESTDIR)$(SYSCONFDIR)/aid/plugins"; \
	if test ! -d "$$dir"; then install -d -m 700 "$$dir"; fi; \
	if test ! -e "$$dir/ldap.conf" && test ! -L "$$dir/ldap.conf"; then \
	    (umask 077; set -C; cat plugins/ldap/ldap.conf.example > "$$dir/ldap.conf"); \
	fi
test-ldap-write: plugin-ldap
	mkdir -p tests/build
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags json-c) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -DLDAP_WRITE_TTL=2 -o tests/build/ldap-write-test.so $(LDAP_PLUGIN_SRC) -lldap -llber -lcrypto -pthread $(shell pkg-config --libs json-c)
	$(PYTHON) tests/test_ldap_write.py plugins/ldap/ldap.so tests/build/ldap-write-test.so
test-ldap-plugin: plugin-ldap test-ldap-write
	AID_TEST_NO_SYSTEM_LDAP=$(if $(filter 0,$(WITH_LDAP)),1,0) $(PYTHON) tests/test_ldap_plugin.py plugins/ldap/ldap.so $(LDAP_PLUGIN_DAEMON) $(LDAP_PLUGIN_CRYPTO)
ifeq ($(WITH_PLUGINS),1)
LDAP_PLUGIN_DAEMON = ./$(TARGET)
LDAP_PLUGIN_CRYPTO = tests/build/ldap-plugin-crypto.so
test-ldap-plugin: test-ldap-ai
.PHONY: test-ldap-ai
test-ldap-ai: plugin-ldap $(TARGET) $(KEYGEN) $(LDAP_PLUGIN_CRYPTO) tests/build/ldap-ai-fixture.so
	AID_TEST_NO_SYSTEM_LDAP=$(if $(filter 0,$(WITH_LDAP)),1,0) $(PYTHON) tests/test_ldap_ai.py ./$(TARGET) plugins/ldap/ldap.so $(LDAP_PLUGIN_CRYPTO) tests/build/ldap-ai-fixture.so
tests/build/ldap-ai-fixture.so: tests/ldap_ai_fixture.c include/aid_plugin.h
	mkdir -p tests/build
	$(CC) $(PLUGIN_CFLAGS) -Iinclude -fPIC -shared -o $@ $<
$(LDAP_PLUGIN_CRYPTO): src/crypto.c src/crypto.h
	mkdir -p tests/build
	$(CC) $(CFLAGS) -Isrc -fPIC -shared -o $@ src/crypto.c -lcrypto
endif
ifeq ($(WITH_LDAP),1)
test: test-ldap-plugin
endif
plugins/example/example.so: plugins/example/example.c include/aid_plugin.h
	$(CC) $(PLUGIN_CFLAGS) -Iinclude -fPIC -shared -o $@ $<
install-example-plugin: plugins/example/example.so
	install -Dm755 plugins/example/example.so $(DESTDIR)$(PLUGIN_DIR)/example.so

test-chunk: src/auto_chunk.o
	$(CC) $(CFLAGS) -Isrc -o /tmp/aid-test-chunk tests/test_auto_chunk.c src/auto_chunk.o
	timeout 10 /tmp/aid-test-chunk
	rm -f /tmp/aid-test-chunk /tmp/aid-test-chunk.d

ifeq ($(WITH_PLUGINS),1)
WEATHER_DAEMON = ./$(TARGET)
MAPS_DAEMON = ./$(TARGET)
CALCULATOR_DAEMON = ./$(TARGET)
RECIPES_DAEMON = ./$(TARGET)
DNS_DAEMON = ./$(TARGET)
test-dns: $(TARGET)
test-recipes: $(TARGET)
test-calculator: $(TARGET)
test-maps: $(TARGET)
test-weather: $(TARGET)
test-plugins: $(TARGET) $(KEYGEN) plugins/example/example.so
	mkdir -p tests/build
	$(CC) $(CFLAGS) -Iinclude -fPIC -shared -o tests/build/fixture.so tests/plugin_fixture.c
	$(CC) $(CFLAGS) -Iinclude -fPIC -shared -DFIXTURE_ABI=999 -o tests/build/bad-abi.so tests/plugin_fixture.c
	$(CC) $(CFLAGS) -Iinclude -fPIC -shared -DFIXTURE_COMMAND='"/help"' -o tests/build/collision.so tests/plugin_fixture.c
	$(CC) $(CFLAGS) -Isrc -o tests/build/encrypted-client tests/test_encrypted_udp.c src/crypto.o $(LDLIBS)
	$(PYTHON) tests/test_plugins.py ./$(TARGET) tests/build plugins/example/example.so tests/build/encrypted-client
test-ai-tools: $(TARGET) $(KEYGEN) plugin-weather
	mkdir -p tests/build
	$(CC) $(PLUGIN_CFLAGS) -Iinclude $(shell pkg-config --cflags $(WEATHER_PKGS)) -fPIC -fvisibility=hidden -shared -Wl,-z,defs -DAID_WEATHER_TEST -o tests/build/weather-ai-test.so $(WEATHER_SRC) $(shell pkg-config --libs $(WEATHER_PKGS)) -lm
	$(CC) $(PLUGIN_CFLAGS) -Iinclude -fPIC -shared -o tests/build/tool-fixture.so tests/tool_fixture.c
	$(PYTHON) tests/test_ai_tools.py ./$(TARGET) tests/build/weather-ai-test.so tests/build/tool-fixture.so
	$(PYTHON) tests/test_openai_tools.py ./$(TARGET) tests/build/weather-ai-test.so tests/build/tool-fixture.so
test: test-plugins test-weather test-ai-tools test-maps test-calculator test-recipes test-dns test-web
endif

# Focused retry safety tests; optionally pass RETRY_TEST_SANITIZERS to GCC/Clang.
.PHONY: test-retry-unit test-retry
test-retry-unit:
	mkdir -p tests/build
	$(CC) $(CFLAGS) $(RETRY_TEST_SANITIZERS) -Isrc -o tests/build/test-retry tests/test_retry.c src/ai_retry.c $(shell pkg-config --libs json-c) -Wl,--wrap=sleep
	./tests/build/test-retry
test-retry: $(TARGET) $(KEYGEN) test-retry-unit
	$(PYTHON) tests/test_retry_config.py ./$(TARGET) ./$(KEYGEN)

test: $(TARGET) $(KEYGEN) $(CRYPT) test-chunk test-retry
	./$(CRYPT) --self-test
	$(CC) $(CFLAGS) -Isrc -o /tmp/aid-test-transport tests/test_transport.c src/crypto.o $(LDLIBS)
	/tmp/aid-test-transport
	$(CC) $(CFLAGS) -Isrc -o /tmp/aid-test-encrypted-udp tests/test_encrypted_udp.c src/crypto.o $(LDLIBS)
	$(PYTHON) tests/test_multilistener.py ./$(TARGET) /tmp/aid-test-encrypted-udp
	rm -f /tmp/aid-test-transport /tmp/aid-test-transport.d /tmp/aid-test-encrypted-udp /tmp/aid-test-encrypted-udp.d

clean:
	rm -rf tests/build
	rm -f $(BUILD_CONFIG) $(BUILD_CONFIG).tmp
	rm -f plugins/example/example.so plugins/example/example.d plugins/weather/weather.so plugins/maps/maps.so plugins/calculator/calculator.so plugins/recipes/recipes.so plugins/dns/dns.so plugins/ldap/ldap.so plugins/web/web.so
	rm -f $(OBJ) $(DEP) src/keygen.o src/crypt_tool.o $(TARGET) $(KEYGEN) $(CRYPT)
install: $(TARGET) $(KEYGEN) $(CRYPT)
	install -Dm755 $(TARGET) $(DESTDIR)$(PREFIX)/sbin/aid
	install -Dm755 $(KEYGEN) $(DESTDIR)$(PREFIX)/bin/aid-keygen
	install -Dm755 $(CRYPT) $(DESTDIR)$(PREFIX)/bin/aid-crypt
	install -Dm644 config/aid.conf.example $(DESTDIR)$(PREFIX)/share/aid/aid.conf.example
	@if [ -f systemd/aid.service ]; then install -Dm644 systemd/aid.service $(DESTDIR)$(PREFIX)/lib/systemd/system/aid.service; fi
ifeq ($(WITH_PLUGINS),1)
	install -d -m755 $(DESTDIR)$(PLUGIN_DIR)
	install -Dm644 include/aid_plugin.h $(DESTDIR)$(PREFIX)/include/aid_plugin.h
endif

-include $(DEP)

ifeq ($(WITH_LDAP),1)
.PHONY: test-ldap
test-ldap: $(TARGET) $(KEYGEN)
	mkdir -p tests/build
	$(CC) $(CFLAGS) -Isrc -fPIC -shared -o tests/build/test-ldap-crypto.so src/crypto.c -lcrypto
	$(PYTHON) tests/test_ldap.py ./$(TARGET) tests/build/test-ldap-crypto.so
test: test-ldap
endif

.PHONY: test-memory-unit test-memory
test-memory-unit:
	mkdir -p tests/build
	$(CC) $(CFLAGS) $(MEMORY_TEST_SANITIZERS) -o tests/build/test-memory tests/test_memory.c common/conversation.c common/memory_protocol.c -lcrypto
	./tests/build/test-memory
test-memory: $(TARGET) $(KEYGEN) test-memory-unit
	$(MAKE) -C clients/aid-text-client
	$(PYTHON) tests/test_memory.py ./$(TARGET) clients/aid-text-client/aid-text-client
test-memory: test-session-lifecycle

.PHONY: test-session-reap test-session-lifecycle
test-session-reap: $(filter-out src/main.o,$(OBJ))
	mkdir -p tests/build
	$(CC) $(CFLAGS) -Isrc -o tests/build/test-session-reap tests/test_session_reap.c $(filter-out src/main.o,$(OBJ)) $(LDLIBS)
	./tests/build/test-session-reap
test-session-lifecycle: $(TARGET) $(KEYGEN) test-session-reap
	$(PYTHON) tests/test_session_lifecycle.py ./$(TARGET)

test: test-memory

# Optional native client SDK (never a daemon dependency).
.PHONY: libaidclient test-libaidclient install-libaidclient
libaidclient:
	$(MAKE) -C clients/libaidclient all
test-libaidclient:
	$(MAKE) -C clients/libaidclient test
install-libaidclient:
	$(MAKE) -C clients/libaidclient install

.PHONY: test-serial-client
test-serial-client: $(TARGET) $(KEYGEN) libaidclient
	$(MAKE) -C clients/aid-text-client all tests/build/crypto.so
	$(PYTHON) tests/test_serial_client.py ./$(TARGET) clients/aid-text-client/aid-text-client clients/aid-text-client/tests/build/crypto.so
