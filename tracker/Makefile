CC ?= cc
CPPFLAGS += -Iinclude
CFLAGS ?= -std=c11 -O2 -g
CFLAGS += -Wall -Wextra -Wpedantic -Werror -pthread
LDLIBS += -pthread

HANDLERS ?= src/handlers_stub.c
SOURCES := src/tracker.c $(HANDLERS)
NETWORK_TEST_TRACKER := tests/tracker_network_test

.PHONY: all clean test

all: tracker

tracker: $(SOURCES) include/tracker_handlers.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(SOURCES) -o $@ $(LDLIBS)

# Exercise the networking layer with deterministic replies even after Person 2 integrates.
$(NETWORK_TEST_TRACKER): src/tracker.c src/handlers_stub.c include/tracker_handlers.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/tracker.c src/handlers_stub.c -o $@ $(LDLIBS)

test: $(NETWORK_TEST_TRACKER)
	python3 tests/test_connections.py ./$(NETWORK_TEST_TRACKER)

clean:
	rm -f tracker $(NETWORK_TEST_TRACKER)
