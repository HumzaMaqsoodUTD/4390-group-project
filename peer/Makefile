CC ?= cc
CPPFLAGS += -Iinclude
ifeq ($(shell uname -s),Darwin)
CPPFLAGS += -D_DARWIN_C_SOURCE
endif
CFLAGS ?= -std=c11 -O2 -g
CFLAGS += -Wall -Wextra -Wpedantic -Werror -pthread -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64
LDLIBS += -pthread

SOURCES := src/peer_main.c src/peer_config.c src/peer_utils.c src/tracker_client.c src/upload_server.c src/downloader.c src/download_state.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := peer
CALLBACK_TEST := tests/download_callback_test
STATE_TEST := tests/download_state_test

.PHONY: all clean test test-recovery

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) $(OBJECTS) -o $@ $(LDLIBS)

src/%.o: src/%.c $(wildcard include/*.h)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(CALLBACK_TEST): tests/download_callback_test.c src/peer_config.o src/peer_utils.o src/tracker_client.o src/downloader.o src/download_state.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@ $(LDLIBS)

test: $(TARGET) $(CALLBACK_TEST) $(STATE_TEST)
	./$(STATE_TEST)
	python3 tests/integration_test.py ./$(TARGET)
	python3 tests/download_test.py ./$(TARGET) ./$(CALLBACK_TEST)
	python3 tests/recovery_test.py ./$(TARGET)

test-recovery: $(TARGET) $(STATE_TEST)
	./$(STATE_TEST)
	python3 tests/recovery_test.py ./$(TARGET)

clean:
	rm -f $(TARGET) $(OBJECTS) $(CALLBACK_TEST) $(STATE_TEST)


$(STATE_TEST): tests/download_state_test.c src/download_state.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@ $(LDLIBS)
