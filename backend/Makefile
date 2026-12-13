CC      ?= gcc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -pthread \
           $(shell pkg-config --cflags libpq libcjson rdkafka hiredis hiredis_ssl libcurl openssl)
LDLIBS  := $(shell pkg-config --libs libpq libcjson rdkafka hiredis hiredis_ssl libcurl openssl) -lpthread

SRC := $(wildcard src/*.c)
OBJ := $(SRC:src/%.c=build/%.o)

all: build/chat-server

build/chat-server: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/%.o: src/%.c $(wildcard src/*.h) | build
	$(CC) $(CFLAGS) -c -o $@ $<

build:
	mkdir -p build

# ring buffer stress test (no external libraries needed)
test: | build
	$(CC) -O2 -std=gnu11 -Wall -Wextra -pthread -o build/ring_test tests/ring_test.c
	./build/ring_test
	$(CC) -O2 -std=gnu11 -Wall -Wextra -o build/daa_test tests/daa_test.c src/spam.c src/invindex.c
	./build/daa_test

bench: | build
	$(CC) -O2 -std=gnu11 -Wall -Wextra -o build/daa_bench tests/daa_bench.c src/spam.c src/invindex.c
	./build/daa_bench

tsan: | build
	$(CC) -O1 -g -std=gnu11 -pthread -fsanitize=thread -o build/ring_tsan tests/ring_test.c
	./build/ring_tsan

clean:
	rm -rf build

.PHONY: all clean test tsan bench
