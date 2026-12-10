#define MEGH_IMPLEMENTATION
#include "megh.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
    MeghArena *arena = megh_arena_create(4096);
    assert(arena != NULL);

    MeghStr8 s = megh_str8_fmt(arena, "megh-amalgamated-%d", 1);
    assert(megh_str8_eq(s, MEGH_STR("megh-amalgamated-1")));

    assert(megh_net_init());
    MeghSock listener = megh_tcp_listen("127.0.0.1", 0, 4);
    assert(listener.valid);
    assert(megh_sock_local_port(listener) != 0);
    megh_sock_close(listener);
    megh_net_shutdown();

    megh_arena_destroy(arena);
    printf("All megh amalgamated single-header tests passed cleanly.\n");
    return 0;
}
