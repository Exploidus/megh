#include "megh.h"

#include <assert.h>
#include <stdatomic.h>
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

    /* Overflow & alignment guards */
    assert(megh_arena_create(SIZE_MAX) == NULL);
    assert(megh_arena_alloc(arena, SIZE_MAX - 3) == NULL);
    assert(megh_push_array(arena, uint64_t, ((size_t)1 << 61) + 2) == NULL);
    assert(megh_push_array(arena, int, 0) == NULL);
    assert(megh_arena_alloc_aligned(arena, 8, 24) == NULL);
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

    MeghVec(int) empty_vec = NULL;
    assert(megh_vec_pop(empty_vec) == 0);
    megh_vec_push(arena, empty_vec, 42);
    assert(megh_vec_pop(empty_vec) == 42);
    assert(megh_vec_pop(empty_vec) == 0);

    MeghVec(long double) ld_vec = NULL;
    megh_vec_push(arena, ld_vec, 1.5L);
    assert(((uintptr_t)ld_vec % 16) == 0);

    bool push_ok = false;
    MeghVec(int) try_vec = NULL;
    megh_vec_try_push(arena, try_vec, 7, &push_ok);
    assert(push_ok && megh_vec_len(try_vec) == 1 && try_vec[0] == 7);
    MeghVec(int) oom_vec = NULL;
    megh_vec_try_push(NULL, oom_vec, 9, &push_ok);
    assert(!push_ok && oom_vec == NULL);

    MeghArena *a = arena;
    MEGH_SCRATCH_SCOPE(a) {
        char *scratch = (char *)megh_arena_alloc(a, 16);
        assert(scratch != NULL);
    }

    assert(megh_map_create(arena, SIZE_MAX) == NULL);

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
    bool written = megh_file_write_all(path, payload);
    assert(written);

    bool ok = false;
    MeghStr8 read_back = megh_file_read_all(arena, path, &ok);
    assert(ok);
    assert(megh_str8_eq(read_back, payload));
    remove(path);
    megh_arena_destroy(arena);
}

static void *tcp_client_worker(void *arg) {
    uint16_t port = (uint16_t)(uintptr_t)arg;
    MeghSock c = megh_tcp_connect("127.0.0.1", port);
    assert(c.valid);
    const char *msg = "ping-megh";
    assert(megh_sock_write(c, msg, strlen(msg)) == (ptrdiff_t)strlen(msg));
    char buf[32];
    ptrdiff_t n = megh_sock_read(c, buf, sizeof(buf));
    assert(n == (ptrdiff_t)strlen(msg));
    assert(memcmp(buf, msg, (size_t)n) == 0);
    megh_sock_close(c);
    return NULL;
}

static void test_sockets_tcp_udp_and_poll(void) {
    assert(megh_net_init());

    /* TCP listen + poll + accept + echo roundtrip */
    MeghSock listener = megh_tcp_listen("127.0.0.1", 0, 8);
    assert(listener.valid);
    uint16_t tcp_port = megh_sock_local_port(listener);
    assert(tcp_port != 0);

    MeghThread *t = megh_thread_spawn(tcp_client_worker, (void *)(uintptr_t)tcp_port);
    assert(t != NULL);

    MeghPollFd pfd = {listener, MEGH_POLL_IN, 0};
    assert(megh_poll(&pfd, 1, 2000) > 0);
    assert((pfd.revents & MEGH_POLL_IN) != 0);

    MeghSock srv = megh_tcp_accept(listener);
    assert(srv.valid);
    char buf[32];
    ptrdiff_t n = megh_sock_read(srv, buf, sizeof(buf));
    assert(n > 0);
    assert(megh_sock_write(srv, buf, (size_t)n) == n);
    megh_sock_close(srv);
    megh_thread_join(t);
    megh_sock_close(listener);

    /* UDP loopback */
    MeghSock u_rx = megh_udp_open("127.0.0.1", 0);
    assert(u_rx.valid);
    uint16_t udp_port = megh_sock_local_port(u_rx);
    assert(udp_port != 0);
    MeghSock u_tx = megh_udp_open(NULL, 0);
    assert(u_tx.valid);
    assert(megh_udp_sendto(u_tx, "127.0.0.1", udp_port, "udp!", 4) == 4);
    MeghPollFd upfd = {u_rx, MEGH_POLL_IN, 0};
    assert(megh_poll(&upfd, 1, 2000) > 0);
    char ubuf[16];
    assert(megh_udp_recvfrom(u_rx, ubuf, sizeof(ubuf)) == 4);
    assert(memcmp(ubuf, "udp!", 4) == 0);
    megh_sock_close(u_tx);
    megh_sock_close(u_rx);

    megh_net_shutdown();
}

static void pool_inc_task(void *arg) {
    atomic_int *counter = (atomic_int *)arg;
    atomic_fetch_add(counter, 1);
}

static void http_hello_handler(const MeghHttpReq *req, MeghArena *arena,
                               MeghStr8 *out_status, MeghStr8 *out_body,
                               void *user_data) {
    (void)req;
    (void)user_data;
    *out_status = MEGH_STR("200 OK");
    *out_body = megh_str8_dup(arena, MEGH_STR("hello megh"));
}

static void test_vm_arena_and_thread_pool(void) {
    MeghVmArena *vm = megh_vm_arena_create(1024 * 1024);
    assert(vm != NULL);
    int *nums = (int *)megh_vm_arena_alloc(vm, sizeof(int) * 2048, 16);
    assert(nums != NULL);
    nums[0] = 42;
    nums[2047] = 99;
    assert(nums[0] == 42 && nums[2047] == 99);
    megh_vm_arena_reset(vm);
    assert(vm->used == 0);
    megh_vm_arena_destroy(vm);

    MeghThreadPool *tp = megh_pool_exec_create(4, 32);
    assert(tp != NULL);
    atomic_int total = 0;
    for (int i = 0; i < 40; i++) {
        assert(megh_pool_exec_submit(tp, pool_inc_task, &total));
    }
    megh_pool_exec_wait(tp);
    assert(atomic_load(&total) == 40);
    megh_pool_exec_destroy(tp);
}

static void test_json_and_cli_parsers(void) {
    MeghArena *arena = megh_arena_create(8192);
    bool ok = false;
    MeghStr8 js = MEGH_STR(
        "{\"name\":\"megh\",\"ver\":1,\"ok\":true,\"items\":[10,20],\"nil\":null}");
    MeghJsonVal *root = megh_json_parse(arena, js, &ok);
    assert(ok && root != NULL && root->type == MEGH_JSON_OBJECT);
    const MeghJsonVal *name = megh_json_get(root, "name");
    assert(name && name->type == MEGH_JSON_STRING &&
           megh_str8_eq(name->as.str, MEGH_STR("megh")));
    const MeghJsonVal *ver = megh_json_get(root, "ver");
    assert(ver && ver->type == MEGH_JSON_NUMBER && ver->as.number == 1.0);
    const MeghJsonVal *items = megh_json_get(root, "items");
    assert(items && items->type == MEGH_JSON_ARRAY &&
           megh_vec_len(items->as.arr) == 2);

    MeghStr8 dumped = megh_json_stringify(arena, root);
    assert(dumped.len > 0);
    bool ok2 = false;
    MeghJsonVal *roundtrip = megh_json_parse(arena, dumped, &ok2);
    assert(ok2 && roundtrip != NULL && roundtrip->type == MEGH_JSON_OBJECT);
    assert(megh_str8_eq(megh_json_get(roundtrip, "name")->as.str,
                        MEGH_STR("megh")));

    /* Malformed JSON inputs must fail cleanly */
    const char *bad_json[] = {"", "   ", "{", "{\"a\":}", "[1,2", "\"unterminated",
                              "{\"a\":1} trailing", "123abc", "\"\\u12\""};
    for (size_t i = 0; i < MEGH_ARRAY_LEN(bad_json); i++) {
        bool bad_ok = true;
        MeghJsonVal *bv =
            megh_json_parse(arena, megh_str8_from_cstr(bad_json[i]), &bad_ok);
        assert(!bad_ok && bv == NULL);
    }

    /* Unicode \uXXXX + UTF-16 surrogate pair decoding */
    bool uok = false;
    MeghJsonVal *uval = megh_json_parse(
        arena, MEGH_STR("\"\\u0041\\u00e9\\uD83D\\uDE00\""), &uok);
    assert(uok && uval && uval->type == MEGH_JSON_STRING);
    assert(megh_str8_eq(uval->as.str,
                        MEGH_STR("A\xc3\xa9\xf0\x9f\x98\x80")));

    bool dok = false;
    MeghJsonVal *dval =
        megh_json_parse(arena, MEGH_STR("0.30000000000000004"), &dok);
    assert(dok && dval && dval->type == MEGH_JSON_NUMBER);
    MeghStr8 dstr = megh_json_stringify(arena, dval);
    assert(megh_str8_eq(dstr, MEGH_STR("0.30000000000000004")));

    char *argv_fake[] = {"prog", "--port=8080", "-vf", "--", "pos.txt"};
    MeghCliOpt opts[] = {
        {"port", 'p', true, NULL, false},
        {"verbose", 'v', false, NULL, false},
        {"force", 'f', false, NULL, false},
    };
    const char *err = NULL;
    const char *pos[4] = {0};
    size_t pos_count = 0;
    bool cli_ok = megh_cli_parse_pos(5, argv_fake, opts, MEGH_ARRAY_LEN(opts),
                                     pos, 4, &pos_count, &err);
    assert(cli_ok);
    assert(opts[0].present && strcmp(opts[0].value, "8080") == 0);
    assert(opts[1].present && opts[2].present);
    assert(pos_count == 1 && strcmp(pos[0], "pos.txt") == 0);
    megh_arena_destroy(arena);
}

static void test_dir_proc_http_and_logger(void) {
    MeghArena *arena = megh_arena_create(16384);
    bool dir_ok = false;
    MeghVec(MeghDirEntry) entries = megh_dir_list(arena, ".", &dir_ok);
    assert(dir_ok && megh_vec_len(entries) > 0);

#ifdef _WIN32
    const char *cmd[] = {"cmd", "/c", "echo", "megh_proc_ok", NULL};
#else
    const char *cmd[] = {"echo", "megh_proc_ok", NULL};
#endif
    MeghStr8 out = {NULL, 0};
    int code = -1;
    bool proc_ok = megh_proc_run(cmd, arena, &out, &code);
    assert(proc_ok);
    assert(code == 0 && megh_str8_find(out, MEGH_STR("megh_proc_ok")) >= 0);

    MeghStr8 raw_req = MEGH_STR(
        "GET /ping HTTP/1.1\r\nHost: localhost\r\nX-Test: 1\r\n\r\n");
    MeghHttpReq req;
    assert(megh_http_parse_request(arena, raw_req, &req));
    assert(megh_str8_eq(req.method, MEGH_STR("GET")));
    assert(megh_str8_eq(req.path, MEGH_STR("/ping")));

    MeghHttpRouter *router = megh_http_router_create(arena);
    megh_http_route(router, "GET", "/ping", http_hello_handler, NULL);
    MeghStr8 resp = {NULL, 0};
    assert(megh_http_dispatch(router, &req, arena, &resp));
    assert(megh_str8_find(resp, MEGH_STR("200 OK")) >= 0);
    assert(megh_str8_find(resp, MEGH_STR("hello megh")) >= 0);

    /* Unmatched route returns false */
    MeghHttpReq req_404;
    assert(megh_http_parse_request(
        arena, MEGH_STR("GET /nope HTTP/1.1\r\nHost: localhost\r\n\r\n"),
        &req_404));
    MeghStr8 resp_404 = {NULL, 0};
    assert(!megh_http_dispatch(router, &req_404, arena, &resp_404));

    /* Query string strips cleanly on route match */
    MeghHttpReq req_q;
    assert(megh_http_parse_request(
        arena, MEGH_STR("GET /ping?x=1 HTTP/1.1\r\nHost: localhost\r\n\r\n"),
        &req_q));
    MeghStr8 resp_q = {NULL, 0};
    assert(megh_http_dispatch(router, &req_q, arena, &resp_q));

    /* Content-Length & Transfer-Encoding: chunked (with trailer) */
    MeghHttpReq req_cl;
    assert(megh_http_parse_request(
        arena,
        MEGH_STR("POST /data HTTP/1.1\r\nContent-Length: 5\r\n\r\nhelloEXTRA"),
        &req_cl));
    assert(megh_str8_eq(req_cl.body, MEGH_STR("hello")));

    MeghHttpReq req_chunked;
    assert(megh_http_parse_request(
        arena,
        MEGH_STR("POST /chunk HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
                 "5\r\nhello\r\n6\r\n world\r\n0\r\nX-Trailer: 1\r\n\r\n"),
        &req_chunked));
    assert(megh_str8_eq(req_chunked.body, MEGH_STR("hello world")));

    /* Malformed / smuggling HTTP requests must fail cleanly */
    MeghHttpReq bad_req;
    assert(!megh_http_parse_request(arena, MEGH_STR(""), &bad_req));
    assert(!megh_http_parse_request(arena, MEGH_STR("GARBAGE"), &bad_req));
    assert(!megh_http_parse_request(arena, MEGH_STR("GET /onlytwo"), &bad_req));
    assert(!megh_http_parse_request(
        arena, MEGH_STR("GET / HTTP/9.9\r\nHost: a\r\n\r\n"), &bad_req));
    assert(!megh_http_parse_request(
        arena, MEGH_STR("POST / HTTP/1.1\r\nContent-Length : 5\r\n\r\nhello"),
        &bad_req));
    assert(!megh_http_parse_request(
        arena,
        MEGH_STR("POST / HTTP/1.1\r\nContent-Length: 5\r\nContent-Length: 3\r\n\r\nhello"),
        &bad_req));
    assert(!megh_http_parse_request(
        arena,
        MEGH_STR("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\nContent-Length: 3\r\n\r\n0\r\n\r\n"),
        &bad_req));
    assert(!megh_http_parse_request(
        arena, MEGH_STR("POST / HTTP/1.1\r\nContent-Length: 99\r\n\r\nhi"),
        &bad_req));
    assert(!megh_http_parse_request(
        arena,
        MEGH_STR("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhi"),
        &bad_req));

    megh_log_set_level(MEGH_LOG_WARN);
    MEGH_LOG_INFO("suppressed info %d", 1);
    megh_arena_destroy(arena);
}

static void test_event_loop_and_parser_fuzz(void) {
    assert(megh_net_init());
    MeghSock listener = megh_tcp_listen("127.0.0.1", 0, 4);
    assert(listener.valid);
    uint16_t port = megh_sock_local_port(listener);
    MeghSock client = megh_tcp_connect("127.0.0.1", port);
    assert(client.valid);
    MeghSock server = megh_tcp_accept(listener);
    assert(server.valid);

    MeghEventLoop *loop = megh_loop_create(16);
    assert(loop != NULL);
    int marker = 77;
    assert(megh_loop_add(loop, server, MEGH_POLL_IN, &marker));
    assert(megh_sock_write(client, "ping", 4) == 4);

    MeghLoopEvent evs[4];
    int n = megh_loop_wait(loop, evs, 4, 1000);
    assert(n == 1 && evs[0].sock.fd == server.fd &&
           evs[0].user_data == &marker && (evs[0].revents & MEGH_POLL_IN));
    assert(megh_loop_mod(loop, server, MEGH_POLL_OUT, &marker));
    assert(megh_loop_del(loop, server));
    megh_loop_destroy(loop);

    megh_sock_close(server);
    megh_sock_close(client);
    megh_sock_close(listener);
    megh_net_shutdown();

    /* Deterministic mutated input stress test for JSON & HTTP parsers */
    MeghArena *arena = megh_arena_create(32 * 1024);
    uint8_t buf[128];
    uint32_t rng = 0x9e3779b9u;
    for (int iter = 0; iter < 1500; iter++) {
        size_t len = (size_t)(rng % sizeof(buf));
        for (size_t i = 0; i < len; i++) {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            buf[i] = (uint8_t)(rng & 0xffu);
        }
        MEGH_SCRATCH_SCOPE(arena) {
            MeghStr8 in = {buf, len};
            bool ok = false;
            MeghJsonVal *jv = megh_json_parse(arena, in, &ok);
            if (ok && jv) {
                (void)megh_json_stringify(arena, jv);
            }
            MeghHttpReq hr;
            (void)megh_http_parse_request(arena, in, &hr);
        }
    }
    megh_arena_destroy(arena);
}

int main(void) {
    MEGH_TEST_BEGIN();
    MEGH_TEST("arena_and_temp");
    test_arena_and_temp();
    MEGH_TEST("pool_use_after_free_safety");
    test_pool_use_after_free_safety();
    MEGH_TEST("str8_vec_map");
    test_str8_and_vec_and_map();
    MEGH_TEST("ring_threads_channel");
    test_ring_and_threads_and_channel();
    MEGH_TEST("file_io");
    test_file_io();
    MEGH_TEST("sockets_tcp_udp_poll");
    test_sockets_tcp_udp_and_poll();
    MEGH_TEST("vm_arena_and_thread_pool");
    test_vm_arena_and_thread_pool();
    MEGH_TEST("json_and_cli_parsers");
    test_json_and_cli_parsers();
    MEGH_TEST("dir_proc_http_logger");
    test_dir_proc_http_and_logger();
    MEGH_TEST("event_loop_and_parser_fuzz");
    test_event_loop_and_parser_fuzz();
    MEGH_ASSERT_EQ(1, 1);
    MEGH_TEST_SUMMARY();
    printf("All megh C11 tests passed cleanly.\n");
    return 0;
}
