CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Iinclude
SAN_FLAGS = -std=c11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude

SRCS = src/megh_core.c src/megh_os.c src/megh_sock.c src/megh_std.c
ifeq ($(OS),Windows_NT)
LDLIBS = -lws2_32
else
LDLIBS = -pthread
endif

.PHONY: all test test-san bench amalgamate test-amalgamated clean

all: test bench

test:
	$(CC) $(CFLAGS) $(SRCS) tests/test_megh.c $(LDLIBS) -o build_test
	./build_test

test-san:
	$(CC) $(SAN_FLAGS) $(SRCS) tests/test_megh.c -pthread -o build_test_san
	./build_test_san

amalgamate:
	python3 scripts/amalgamate.py

test-amalgamated: amalgamate
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -I. tests/test_amalgamated.c $(LDLIBS) -o build_test_amalg
	./build_test_amalg

bench:
	$(CC) $(CFLAGS) $(SRCS) examples/bench_arena.c $(LDLIBS) -o build_bench
	./build_bench

clean:
	rm -f build_test build_test.exe build_test_san build_test_amalg build_test_amalg.exe build_bench build_bench.exe megh_test_tmp.txt
