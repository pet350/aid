.DEFAULT_GOAL := all
CC ?= gcc
AR ?= ar
PREFIX ?= /usr/local
LIBDIR ?= $(PREFIX)/lib
PYTHON ?= python3

VERSION := $(shell cat VERSION)
SONAME := libaidclient.so.1
SHARED := libaidclient.so.$(VERSION)
STATIC := libaidclient.a
OBJ := src/client.o src/crypto.o src/serial.o
DEP := $(OBJ:.o=.d)
CFLAGS ?= -O2
CFLAGS += -Wall -Wextra -Wpedantic -std=c11 -D_POSIX_C_SOURCE=200809L -MMD -MP -fPIC -fvisibility=hidden
CPPFLAGS += -Iinclude $(shell pkg-config --cflags libcrypto)
LDLIBS += $(shell pkg-config --libs libcrypto)
src/client.o: CPPFLAGS += -DAID_CLIENT_VERSION='"$(VERSION)"'
src/client.o: VERSION

all: $(STATIC) libaidclient.so

$(STATIC): $(OBJ)
	$(AR) rcs $@ $^

$(SHARED): $(OBJ)
	$(CC) $(LDFLAGS) -shared -Wl,-soname,$(SONAME) -Wl,-z,defs -o $@ $^ $(LDLIBS)

$(SONAME): $(SHARED)
	ln -sfn $(SHARED) $@

libaidclient.so: $(SONAME)
	ln -sfn $(SONAME) $@

tests/build/crypto.so: src/crypto.c src/crypto.h
	mkdir -p tests/build
	$(CC) $(CPPFLAGS) $(filter-out -fvisibility=hidden,$(CFLAGS)) -shared -o $@ src/crypto.c $(LDLIBS)

test: all tests/build/crypto.so
	$(PYTHON) tests/test_transport.py ./libaidclient.so tests/build/crypto.so
	$(PYTHON) tests/test_serial.py ./libaidclient.so tests/build/crypto.so

install: all
	install -Dm644 include/aid_client.h $(DESTDIR)$(PREFIX)/include/aid_client.h
	install -Dm644 $(STATIC) $(DESTDIR)$(LIBDIR)/$(STATIC)
	install -Dm755 $(SHARED) $(DESTDIR)$(LIBDIR)/$(SHARED)
	ln -sfn $(SHARED) $(DESTDIR)$(LIBDIR)/$(SONAME)
	ln -sfn $(SONAME) $(DESTDIR)$(LIBDIR)/libaidclient.so

clean:
	rm -f $(OBJ) $(DEP) $(STATIC) $(SHARED) $(SONAME) libaidclient.so
	rm -rf tests/build

-include $(DEP)
.PHONY: all test install clean
