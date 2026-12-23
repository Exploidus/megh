#define MEGH_IMPLEMENTATION
#include "megh.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "CHECK FAILED: %s (%s:%d)\n", #cond, __FILE__,     \
                    __LINE__);                                                 \
            abort();                                                           \
        }                                                                      \
    } while (0)

int main(void) {
    MeghArena *a = megh_arena_create(4096);
    CHECK(a != NULL);

    MEGH_SCRATCH_SCOPE(a) {
        MeghStr8 tmp = megh_str8_fmt(a, "scratch-%d", 7);
        CHECK(megh_str8_eq(tmp, MEGH_STR("scratch-7")));
    }

    MeghStr8 s = megh_str8_fmt(a, "megh-amalgamated-%d", 1);
    CHECK(megh_str8_eq(s, MEGH_STR("megh-amalgamated-1")));

    CHECK(megh_net_init());
    MeghSock listener = megh_tcp_listen("127.0.0.1", 0, 4);
    CHECK(listener.valid);
    CHECK(megh_sock_local_port(listener) != 0);
    megh_sock_close(listener);
    megh_net_shutdown();

    megh_arena_destroy(a);
    printf("All megh amalgamated single-header tests passed cleanly.\n");
    return 0;
}
