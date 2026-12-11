#include "megh.h"

#include <stddef.h>
#include <stdint.h>

/*
 * libFuzzer entry point:
 *   clang -std=c11 -g -O1 -fsanitize=fuzzer,address,undefined -Iinclude \
 *       src/megh_core.c src/megh_os.c src/megh_sock.c src/megh_std.c \
 *       tests/fuzz_parsers.c -pthread -o fuzz_parsers
 */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (!data || size == 0) {
        return 0;
    }
    MeghArena *arena = megh_arena_create(16 * 1024);
    if (!arena) {
        return 0;
    }

    MeghStr8 input = {data, size};
    bool ok = false;
    MeghJsonVal *v = megh_json_parse(arena, input, &ok);
    if (ok && v) {
        (void)megh_json_stringify(arena, v);
    }

    MeghHttpReq req;
    (void)megh_http_parse_request(arena, input, &req);

    megh_arena_destroy(arena);
    return 0;
}
