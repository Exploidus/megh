#include "megh.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_arena_and_temp(void) {
    MeghArena *arena = megh_arena_create(4096);
    assert(arena != NULL);

    int *nums = megh_push_array(arena, int, 100);
    assert(nums != NULL);
    for (int i = 0; i < 100; i++) {
        nums[i] = i * 2;
    }
    assert(nums[50] == 100);

    size_t used_before = arena->total_used;
    MEGH_SCRATCH_SCOPE(arena) {
        char *tmp = (char *)megh_arena_alloc(arena, 2048);
        assert(tmp != NULL);
        memset(tmp, 'A', 2048);
        assert(arena->total_used > used_before);
    }
    assert(arena->total_used == used_before);

    megh_arena_reset(arena);
    assert(arena->total_used == 0);
    megh_arena_destroy(arena);
}

static void test_pool_use_after_free_safety(void) {
    MeghArena *arena = megh_arena_create(8192);
    typedef struct Entity {
        int hp;
        float x;
    } Entity;

    MeghPool *pool = megh_pool_create(arena, sizeof(Entity), 16);
    assert(pool != NULL);

    Entity *e1 = NULL;
    MeghHandle h1 = megh_pool_alloc(pool, (void **)&e1);
    assert(e1 != NULL);
    e1->hp = 100;
    e1->x = 42.5f;
    assert(megh_pool_alive_count(pool) == 1);

    Entity *fetched = (Entity *)megh_pool_get(pool, h1);
    assert(fetched == e1 && fetched->hp == 100);

    assert(megh_pool_free(pool, h1));
    assert(megh_pool_alive_count(pool) == 0);
    /* Stale handle must return NULL instead of dangling memory */
    assert(megh_pool_get(pool, h1) == NULL);
    assert(!megh_pool_free(pool, h1));

    Entity *e2 = NULL;
    MeghHandle h2 = megh_pool_alloc(pool, (void **)&e2);
    assert(e2 != NULL);
    assert(h2.gen > h1.gen);
    assert(megh_pool_get(pool, h1) == NULL);
    assert(megh_pool_get(pool, h2) == e2);

    megh_arena_destroy(arena);
}

static void test_str8_and_vec_and_map(void) {
    MeghArena *arena = megh_arena_create(16384);

    MeghStr8 s = MEGH_STR("  hello megh world  ");
    MeghStr8 trimmed = megh_str8_trim(s);
    assert(megh_str8_eq(trimmed, MEGH_STR("hello megh world")));
    assert(megh_str8_starts_with(trimmed, MEGH_STR("hello")));
    assert(megh_str8_ends_with(trimmed, MEGH_STR("world")));
    assert(megh_str8_find(trimmed, MEGH_STR("megh")) == 6);
    assert(megh_str8_eq(megh_str8_slice(trimmed, 6, 10), MEGH_STR("megh")));

    MeghStr8 formatted = megh_str8_fmt(arena, "v%d.%d.%d", 0, 1, 0);
    assert(megh_str8_eq(formatted, MEGH_STR("v0.1.0")));

    MeghVec(int) vec = NULL;
    for (int i = 0; i < 64; i++) {
        megh_vec_push(arena, vec, i * 10);
    }
    assert(megh_vec_len(vec) == 64);
    assert(vec[63] == 630);
    assert(megh_vec_pop(vec) == 630);
    assert(megh_vec_len(vec) == 63);

    MeghMap *map = megh_map_create(arena, 8);
    for (int i = 0; i < 50; i++) {
        MeghStr8 key = megh_str8_fmt(arena, "key_%d", i);
        assert(megh_map_set(map, key, (void *)(uintptr_t)(i + 1)));
    }
    assert(megh_map_len(map) == 50);

    bool found = false;
    void *v = megh_map_get(map, MEGH_STR("key_25"), &found);
    assert(found && (uintptr_t)v == 26);

    assert(megh_map_remove(map, MEGH_STR("key_25")));
    assert(megh_map_len(map) == 49);
    v = megh_map_get(map, MEGH_STR("key_25"), &found);
    assert(!found && v == NULL);

    megh_arena_destroy(arena);
}

static void *producer_thread(void *arg) {
    MeghChan *ch = (MeghChan *)arg;
    for (uintptr_t i = 1; i <= 1000; i++) {
        assert(megh_chan_send(ch, (void *)i));
    }
    megh_chan_close(ch);
    return NULL;
}

static void test_ring_and_threads_and_channel(void) {
    MeghArena *arena = megh_arena_create(8192);
    MeghRing *ring = megh_ring_create(arena, 64);
    assert(ring != NULL);

    for (uintptr_t i = 1; i <= 32; i++) {
        assert(megh_ring_push(ring, (void *)i));
    }
    assert(megh_ring_len(ring) == 32);
    for (uintptr_t i = 1; i <= 32; i++) {
        void *item = NULL;
        assert(megh_ring_pop(ring, &item));
        assert((uintptr_t)item == i);
    }
    assert(megh_ring_len(ring) == 0);
    megh_arena_destroy(arena);

    MeghChan *ch = megh_chan_create(16);
    MeghThread *t = megh_thread_spawn(producer_thread, ch);
    assert(t != NULL);

    uintptr_t sum = 0;
    void *item = NULL;
    while (megh_chan_recv(ch, &item)) {
        sum += (uintptr_t)item;
    }
    megh_thread_join(t);
    megh_chan_destroy(ch);
    assert(sum == (1000 * 1001) / 2);
}

static void test_file_io(void) {
    MeghArena *arena = megh_arena_create(4096);
    const char *path = "megh_test_tmp.txt";
    MeghStr8 payload = MEGH_STR("megh-c11-zero-bloat\n");
    assert(megh_file_write_all(path, payload));

    bool ok = false;
    MeghStr8 read_back = megh_file_read_all(arena, path, &ok);
    assert(ok);
    assert(megh_str8_eq(read_back, payload));
    remove(path);
    megh_arena_destroy(arena);
}

int main(void) {
    test_arena_and_temp();
    test_pool_use_after_free_safety();
    test_str8_and_vec_and_map();
    test_ring_and_threads_and_channel();
    test_file_io();
    printf("All megh C11 tests passed cleanly.\n");
    return 0;
}
