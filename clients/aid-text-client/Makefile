.DEFAULT_GOAL := all
CC ?= gcc
PREFIX ?= /usr/local
PYTHON ?= python3

TARGET = aid-text-client
VERSION = $(shell cat VERSION)
OBJ = src/file_download.o src/file_protocol.o src/main.o src/colors.o src/transport.o src/auth.o src/crypto.o src/line_editor.o src/memory.o src/memory_file.o src/memory_crypto.o src/conversation.o src/memory_protocol.o
DEP = $(OBJ:.o=.d)

CFLAGS ?= -O2
CFLAGS += -Wall -Wextra -Wpedantic -std=c11 -D_POSIX_C_SOURCE=200809L -MMD -MP
CPPFLAGS += $(shell pkg-config --cflags openssl)
LDLIBS += $(shell pkg-config --libs openssl)
src/main.o: CPPFLAGS += -DAID_TEXT_CLIENT_VERSION='"$(VERSION)"'
src/main.o: VERSION

all: $(TARGET)

# Shared portable memory code; compile own objects (daemon flags differ).
src/file_protocol.o: ../../common/file_protocol.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<
src/conversation.o: ../../common/conversation.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<
src/memory_protocol.o: ../../common/memory_protocol.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(TARGET): $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

test: $(TARGET)
	sh tests/test_crypto.sh
	$(PYTHON) tests/test_client.py ./$(TARGET) ./tests/build/crypto.so

tests/build/crypto.so: src/crypto.c src/crypto.h
	mkdir -p tests/build
	$(CC) $(CPPFLAGS) $(CFLAGS) -fPIC -shared -o $@ src/crypto.c $(LDLIBS)

test: tests/build/crypto.so

install: $(TARGET)
	install -Dm755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/$(TARGET)

clean:
	rm -f $(OBJ) $(DEP) $(TARGET)
	rm -rf tests/build

-include $(DEP)
.PHONY: all clean test install
