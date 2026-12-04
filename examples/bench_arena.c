#include "megh.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct Node {
    uint64_t id;
    uint64_t payload[3];
} Node;

int main(void) {
    enum { N = 1000000 };

    /* Standard malloc/free benchmark */
    Node **ptrs = (Node **)malloc(sizeof(Node *) * N);
    uint64_t t0 = megh_time_ns();
    for (size_t i = 0; i < N; i++) {
        ptrs[i] = (Node *)malloc(sizeof(Node));
        ptrs[i]->id = i;
    }
    for (size_t i = 0; i < N; i++) {
        free(ptrs[i]);
    }
    uint64_t t1 = megh_time_ns();
    free(ptrs);

    /* Meghil Arena benchmark */
    MeghArena *arena = megh_arena_create(4 * 1024 * 1024);
    uint64_t t2 = megh_time_ns();
    for (size_t i = 0; i < N; i++) {
        Node *n = (Node *)megh_arena_alloc(arena, sizeof(Node));
        n->id = i;
    }
    megh_arena_destroy(arena);
    uint64_t t3 = megh_time_ns();

    double malloc_ms = (double)(t1 - t0) / 1e6;
    double arena_ms = (double)(t3 - t2) / 1e6;
    printf("1,000,000 x 32B allocations:\n");
    printf("  malloc/free : %.2f ms\n", malloc_ms);
    printf("  Meghil Arena : %.2f ms (%.2fx faster)\n", arena_ms,
           malloc_ms / (arena_ms > 0.001 ? arena_ms : 0.001));
    return 0;
}
