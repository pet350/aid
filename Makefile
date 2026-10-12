CC ?= gcc
PREFIX ?= /usr/local
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic -std=c11 -pthread
PKGS = libcurl json-c openssl
CFLAGS += $(shell pkg-config --cflags $(PKGS)) -D_GNU_SOURCE -MMD -MP
LDLIBS += $(shell pkg-config --libs $(PKGS)) -pthread
SRC = src/main.c src/daemon_context.c src/logging.c src/config.c src/commands.c src/help.c src/environment.c src/crypto.c src/auto_chunk.c src/ai_retry.c src/openai.c src/gemini.c src/ai_provider.c src/io.c src/session_manager.c
OBJ = $(SRC:.c=.o)
DEP = $(OBJ:.o=.d) src/keygen.d
TARGET = aid
KEYGEN = aid-keygen
all: $(TARGET) $(KEYGEN)
$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)
$(KEYGEN): src/keygen.o src/crypto.o
	$(CC) $(CFLAGS) -o $@ src/keygen.o src/crypto.o $(LDLIBS)
test: $(TARGET) $(KEYGEN)
	$(CC) $(CFLAGS) -Isrc -o /tmp/aid-test-transport tests/test_transport.c src/crypto.o $(LDLIBS)
	/tmp/aid-test-transport
	$(CC) $(CFLAGS) -Isrc -o /tmp/aid-test-encrypted-udp tests/test_encrypted_udp.c src/crypto.o $(LDLIBS)
	python3 tests/test_multilistener.py ./$(TARGET) /tmp/aid-test-encrypted-udp
	rm -f /tmp/aid-test-transport /tmp/aid-test-transport.d /tmp/aid-test-encrypted-udp /tmp/aid-test-encrypted-udp.d

clean:
	rm -f $(OBJ) $(DEP) src/keygen.o $(TARGET) $(KEYGEN)
install: $(TARGET) $(KEYGEN)
	install -Dm755 $(TARGET) $(DESTDIR)$(PREFIX)/sbin/aid
	install -Dm755 $(KEYGEN) $(DESTDIR)$(PREFIX)/bin/aid-keygen
	install -Dm644 config/aid.conf.example $(DESTDIR)$(PREFIX)/share/aid/aid.conf.example
	install -Dm644 systemd/aid.service $(DESTDIR)$(PREFIX)/lib/systemd/system/aid.service

-include $(DEP)
