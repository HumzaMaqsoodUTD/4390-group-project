CC ?= cc
AR ?= ar
CPPFLAGS += -Iinclude -I../peer/include
CFLAGS ?= -std=c11 -O2 -g
CFLAGS += -Wall -Wextra -Wpedantic -Werror -pthread -D_POSIX_C_SOURCE=200809L -fPIC
ifeq ($(shell uname -s),Darwin)
CPPFLAGS += -D_DARWIN_C_SOURCE
endif
LDLIBS += -pthread

OBJECTS := build/tracker_handlers.o build/peer_utils.o

.PHONY: all clean test test-unit

all: libtracker.a

build:
	mkdir -p build

build/tracker_handlers.o: src/tracker_handlers.c include/tracker_handlers.h ../peer/include/peer_utils.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/peer_utils.o: ../peer/src/peer_utils.c ../peer/include/peer_utils.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

libtracker.a: $(OBJECTS)
	$(AR) rcs $@ $(OBJECTS)

# Shared build is for Python/ctypes command tests, not a tracker executable.
build/libtracker_test.so: $(OBJECTS)
	$(CC) -shared $(CFLAGS) $(OBJECTS) -o $@ $(LDLIBS)

build/peer_client_probe: tests/peer_client_probe.c ../peer/src/tracker_client.c $(OBJECTS)
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/peer_client_probe.c ../peer/src/tracker_client.c build/peer_utils.o -o $@ $(LDLIBS)

build/tracker_client_bridge.o: ../peer/src/tracker_client.c ../peer/include/tracker_client.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dconnect_tcp=probe_connect_tcp -c $< -o $@

build/peer_client_bridge: tests/peer_client_bridge.c build/tracker_client_bridge.o $(OBJECTS)
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/peer_client_bridge.c build/tracker_client_bridge.o $(OBJECTS) -o $@ $(LDLIBS)

test: build/libtracker_test.so build/peer_client_probe build/peer_client_bridge
	python3 tests/test_handlers.py ./build/libtracker_test.so ./build/peer_client_probe

test-unit: build/libtracker_test.so build/peer_client_probe build/peer_client_bridge
	python3 tests/test_handlers.py ./build/libtracker_test.so ./build/peer_client_probe --unit-only

clean:
	rm -rf build libtracker.a
