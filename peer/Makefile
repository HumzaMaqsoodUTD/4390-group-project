CC ?= cc
CPPFLAGS += -Iinclude
CFLAGS ?= -std=c11 -O2 -g
CFLAGS += -Wall -Wextra -Wpedantic -Werror -pthread -D_POSIX_C_SOURCE=200809L
LDLIBS += -pthread

SOURCES := src/peer_main.c src/peer_config.c src/peer_utils.c src/tracker_client.c src/upload_server.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := peer

.PHONY: all clean test

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) $(OBJECTS) -o $@ $(LDLIBS)

src/%.o: src/%.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

test: $(TARGET)
	python3 tests/integration_test.py ./$(TARGET)

clean:
	rm -f $(TARGET) $(OBJECTS)

