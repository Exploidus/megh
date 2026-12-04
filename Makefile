CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Iinclude
SAN_FLAGS = -std=c11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude

SRCS = src/megh_core.c src/megh_os.c

.PHONY: all test test-san bench clean

all: test bench

test:
	$(CC) $(CFLAGS) $(SRCS) tests/test_megh.c -o build_test
	./build_test

test-san:
	$(CC) $(SAN_FLAGS) $(SRCS) tests/test_megh.c -pthread -o build_test_san
	./build_test_san

bench:
	$(CC) $(CFLAGS) $(SRCS) examples/bench_arena.c -o build_bench
	./build_bench

clean:
	rm -f build_test build_test.exe build_test_san build_bench build_bench.exe megh_test_tmp.txt
