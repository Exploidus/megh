#ifndef MEGH_H
#define MEGH_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 
 *  Core Macros & Scope Guards
 */

#define MEGH_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MEGH_MIN(a, b) ((a) < (b) ? (a) : (b))
#define MEGH_MAX(a, b) ((a) > (b) ? (a) : (b))
#define MEGH_CLAMP(x, lo, hi) MEGH_MIN(MEGH_MAX((x), (lo)), (hi))
#define MEGH_ALIGN_UP(n, align) (((n) + ((align) - 1)) & ~((align) - 1))

/* Scope guard: runs `end` automatically when exiting the block. */
#define MEGH_SCOPE(begin_expr, end_expr)                                        \
    for (int _megh_once = ((begin_expr), 0); !_megh_once;                        \
         (_megh_once = 1), (end_expr))

#if defined(__GNUC__) || defined(__clang__)
#define MEGH_UNUSED __attribute__((unused))
#define MEGH_LIKELY(x) __builtin_expect(!!(x), 1)
#define MEGH_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define MEGH_UNUSED
#define MEGH_LIKELY(x) (x)
#define MEGH_UNLIKELY(x) (x)
#endif

/* 
 *  Arena & Scratch Allocators (Zero-Leak Linear Memory)
 */

typedef struct MeghArenaChunk MeghArenaChunk;

typedef struct MeghArena {
    MeghArenaChunk *head;
    MeghArenaChunk *current;
    size_t default_chunk_size;
    size_t total_allocated;
    size_t total_used;
} MeghArena;

typedef struct MeghTemp {
    MeghArena *arena;
    MeghArenaChunk *saved_chunk;
    size_t saved_pos;
    size_t saved_total_used;
} MeghTemp;

MeghArena *megh_arena_create(size_t initial_capacity);
void megh_arena_destroy(MeghArena *arena);
void megh_arena_reset(MeghArena *arena);
void *megh_arena_alloc_aligned(MeghArena *arena, size_t size, size_t align);
void *megh_arena_alloc(MeghArena *arena, size_t size);
void *megh_arena_alloc_zero(MeghArena *arena, size_t size);

#define megh_push_struct(arena, T)                                              \
    ((T *)megh_arena_alloc_zero((arena), sizeof(T)))
#define megh_push_array(arena, T, count)                                        \
    ((T *)megh_arena_alloc_zero((arena), sizeof(T) * (size_t)(count)))

MeghTemp megh_temp_begin(MeghArena *arena);
void megh_temp_end(MeghTemp temp);

#define MEGH_SCRATCH_SCOPE(arena)                                               \
    for (MeghTemp _megh_tmp = megh_temp_begin(arena); _megh_tmp.arena != NULL;     \
         megh_temp_end(_megh_tmp), _megh_tmp.arena = NULL)

/* 
 *  Generation-Indexed Handle Pool (Use-After-Free Safe)
 */

typedef struct MeghHandle {
    uint32_t index;
    uint32_t gen;
} MeghHandle;

#define MEGH_HANDLE_INVALID ((MeghHandle){0, 0})

typedef struct MeghPool MeghPool;

MeghPool *megh_pool_create(MeghArena *arena, size_t item_size, uint32_t capacity);
MeghHandle megh_pool_alloc(MeghPool *pool, void **out_ptr);
void *megh_pool_get(const MeghPool *pool, MeghHandle handle);
bool megh_pool_free(MeghPool *pool, MeghHandle handle);
uint32_t megh_pool_alive_count(const MeghPool *pool);

/* 
 * Fat-Pointer String Slices (Bounds-Checked, Non-Null-Terminated Safe)
 */

typedef struct MeghStr8 {
    const uint8_t *data;
    size_t len;
} MeghStr8;

#define MEGH_STR(lit) ((MeghStr8){(const uint8_t *)(lit), sizeof(lit) - 1})

MeghStr8 megh_str8_from_cstr(const char *cstr);
const char *megh_str8_to_cstr(MeghArena *arena, MeghStr8 s);
MeghStr8 megh_str8_dup(MeghArena *arena, MeghStr8 s);
MeghStr8 megh_str8_fmt(MeghArena *arena, const char *fmt, ...);
MeghStr8 megh_str8_slice(MeghStr8 s, size_t start, size_t end);
bool megh_str8_eq(MeghStr8 a, MeghStr8 b);
bool megh_str8_starts_with(MeghStr8 s, MeghStr8 prefix);
bool megh_str8_ends_with(MeghStr8 s, MeghStr8 suffix);
ptrdiff_t megh_str8_find(MeghStr8 haystack, MeghStr8 needle);
MeghStr8 megh_str8_trim(MeghStr8 s);

/* 
 * Type-Safe Dynamic Array (Arena-Backed)
 */

typedef struct MeghVecHeader {
    MeghArena *arena;
    size_t len;
    size_t cap;
} MeghVecHeader;

#define MeghVec(T) T *

void *megh__vec_grow(void *vec, MeghArena *arena, size_t elem_size,
                    size_t add_count);

#define megh_vec_hdr(v) (((MeghVecHeader *)(v)) - 1)
#define megh_vec_len(v) ((v) ? megh_vec_hdr(v)->len : 0)
#define megh_vec_cap(v) ((v) ? megh_vec_hdr(v)->cap : 0)
#define megh_vec_push(arena, v, val)                                            \
    do {                                                                       \
        if (!(v) || megh_vec_len(v) >= megh_vec_cap(v)) {                        \
            (v) = megh__vec_grow((v), (arena), sizeof(*(v)), 1);                \
        }                                                                      \
        (v)[megh_vec_hdr(v)->len++] = (val);                                    \
    } while (0)
#define megh_vec_pop(v)                                                         \
    ((v) && megh_vec_hdr(v)->len > 0 ? (v)[--megh_vec_hdr(v)->len] : (v)[0])
#define megh_vec_clear(v)                                                       \
    do {                                                                       \
        if (v)                                                                 \
            megh_vec_hdr(v)->len = 0;                                           \
    } while (0)

/* 
 * Open-Addressing Arena HashMap
 */

typedef struct MeghMap MeghMap;

MeghMap *megh_map_create(MeghArena *arena, size_t initial_buckets);
bool megh_map_set(MeghMap *map, MeghStr8 key, void *value);
void *megh_map_get(const MeghMap *map, MeghStr8 key, bool *out_found);
bool megh_map_remove(MeghMap *map, MeghStr8 key);
size_t megh_map_len(const MeghMap *map);

/* 
 * Cross-Platform File I/O, Threads, Lock-Free Ring & Channels
 */

MeghStr8 megh_file_read_all(MeghArena *arena, const char *path, bool *out_ok);
bool megh_file_write_all(const char *path, MeghStr8 data);
uint64_t megh_time_ns(void);

typedef struct MeghRing MeghRing;

MeghRing *megh_ring_create(MeghArena *arena, size_t capacity_pow2);
bool megh_ring_push(MeghRing *ring, void *item);
bool megh_ring_pop(MeghRing *ring, void **out_item);
size_t megh_ring_len(const MeghRing *ring);

typedef struct MeghThread MeghThread;
typedef void *(*MeghThreadFn)(void *arg);

MeghThread *megh_thread_spawn(MeghThreadFn fn, void *arg);
void *megh_thread_join(MeghThread *thread);

typedef struct MeghChan MeghChan;

MeghChan *megh_chan_create(size_t capacity);
void megh_chan_destroy(MeghChan *chan);
bool megh_chan_send(MeghChan *chan, void *item);
bool megh_chan_recv(MeghChan *chan, void **out_item);
void megh_chan_close(MeghChan *chan);

#ifdef __cplusplus
}
#endif

#endif /* MEGH_H */
