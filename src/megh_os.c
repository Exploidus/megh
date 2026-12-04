#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "megh.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

/* 
 * File I/O & High-Resolution Timer
 */

MeghStr8 megh_file_read_all(MeghArena *arena, const char *path, bool *out_ok) {
    if (out_ok) {
        *out_ok = false;
    }
    if (!arena || !path) {
        return (MeghStr8){NULL, 0};
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return (MeghStr8){NULL, 0};
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return (MeghStr8){NULL, 0};
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return (MeghStr8){NULL, 0};
    }
    rewind(f);

    size_t len = (size_t)sz;
    uint8_t *buf = (uint8_t *)megh_arena_alloc(arena, len + 1);
    if (!buf) {
        fclose(f);
        return (MeghStr8){NULL, 0};
    }
    size_t read_bytes = len > 0 ? fread(buf, 1, len, f) : 0;
    fclose(f);
    if (read_bytes != len) {
        return (MeghStr8){NULL, 0};
    }
    buf[len] = '\0';
    if (out_ok) {
        *out_ok = true;
    }
    return (MeghStr8){buf, len};
}

bool megh_file_write_all(const char *path, MeghStr8 data) {
    if (!path) {
        return false;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        return false;
    }
    size_t written =
        (data.len > 0 && data.data) ? fwrite(data.data, 1, data.len, f) : 0;
    fclose(f);
    return written == data.len;
}

uint64_t megh_time_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq = {0};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)((now.QuadPart * 1000000000ULL) / (uint64_t)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

/* 
 *  Lock-Free SPSC Ring Buffer (C11 Atomics)
 */

struct MeghRing {
    void **slots;
    size_t mask;
    size_t capacity;
    _Alignas(64) atomic_size_t head;
    _Alignas(64) atomic_size_t tail;
};

MeghRing *megh_ring_create(MeghArena *arena, size_t capacity_pow2) {
    if (!arena || capacity_pow2 < 2 ||
        (capacity_pow2 & (capacity_pow2 - 1)) != 0) {
        return NULL;
    }
    MeghRing *r = (MeghRing *)megh_arena_alloc_aligned(arena, sizeof(MeghRing), 64);
    if (!r) {
        return NULL;
    }
    memset(r, 0, sizeof(*r));
    r->slots = megh_push_array(arena, void *, capacity_pow2);
    if (!r->slots) {
        return NULL;
    }
    r->capacity = capacity_pow2;
    r->mask = capacity_pow2 - 1;
    atomic_init(&r->head, 0);
    atomic_init(&r->tail, 0);
    return r;
}

bool megh_ring_push(MeghRing *ring, void *item) {
    if (!ring) {
        return false;
    }
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    if (tail - head >= ring->capacity) {
        return false;
    }
    ring->slots[tail & ring->mask] = item;
    atomic_store_explicit(&ring->tail, tail + 1, memory_order_release);
    return true;
}

bool megh_ring_pop(MeghRing *ring, void **out_item) {
    if (!ring) {
        return false;
    }
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (head == tail) {
        return false;
    }
    if (out_item) {
        *out_item = ring->slots[head & ring->mask];
    }
    atomic_store_explicit(&ring->head, head + 1, memory_order_release);
    return true;
}

size_t megh_ring_len(const MeghRing *ring) {
    if (!ring) {
        return 0;
    }
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    return tail - head;
}

/* 
 *  Cross-Platform Threads & Go-Style Bounded Channels
 */

struct MeghThread {
    MeghThreadFn fn;
    void *arg;
    void *result;
#ifdef _WIN32
    HANDLE handle;
#else
    pthread_t handle;
#endif
};

#ifdef _WIN32
static DWORD WINAPI megh__win_thread_entry(LPVOID param) {
    MeghThread *t = (MeghThread *)param;
    t->result = t->fn(t->arg);
    return 0;
}
#else
static void *megh__posix_thread_entry(void *param) {
    MeghThread *t = (MeghThread *)param;
    t->result = t->fn(t->arg);
    return NULL;
}
#endif

MeghThread *megh_thread_spawn(MeghThreadFn fn, void *arg) {
    if (!fn) {
        return NULL;
    }
    MeghThread *t = (MeghThread *)calloc(1, sizeof(MeghThread));
    if (!t) {
        return NULL;
    }
    t->fn = fn;
    t->arg = arg;
#ifdef _WIN32
    t->handle = CreateThread(NULL, 0, megh__win_thread_entry, t, 0, NULL);
    if (!t->handle) {
        free(t);
        return NULL;
    }
#else
    if (pthread_create(&t->handle, NULL, megh__posix_thread_entry, t) != 0) {
        free(t);
        return NULL;
    }
#endif
    return t;
}

void *megh_thread_join(MeghThread *thread) {
    if (!thread) {
        return NULL;
    }
#ifdef _WIN32
    WaitForSingleObject(thread->handle, INFINITE);
    CloseHandle(thread->handle);
#else
    pthread_join(thread->handle, NULL);
#endif
    void *res = thread->result;
    free(thread);
    return res;
}

struct MeghChan {
    void **buf;
    size_t capacity;
    size_t head;
    size_t tail;
    size_t count;
    bool closed;
#ifdef _WIN32
    SRWLOCK lock;
    CONDITION_VARIABLE not_empty;
    CONDITION_VARIABLE not_full;
#else
    pthread_mutex_t lock;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
#endif
};

MeghChan *megh_chan_create(size_t capacity) {
    size_t cap = capacity == 0 ? 1 : capacity;
    MeghChan *ch = (MeghChan *)calloc(1, sizeof(MeghChan));
    if (!ch) {
        return NULL;
    }
    ch->buf = (void **)calloc(cap, sizeof(void *));
    if (!ch->buf) {
        free(ch);
        return NULL;
    }
    ch->capacity = cap;
#ifdef _WIN32
    InitializeSRWLock(&ch->lock);
    InitializeConditionVariable(&ch->not_empty);
    InitializeConditionVariable(&ch->not_full);
#else
    pthread_mutex_init(&ch->lock, NULL);
    pthread_cond_init(&ch->not_empty, NULL);
    pthread_cond_init(&ch->not_full, NULL);
#endif
    return ch;
}

void megh_chan_destroy(MeghChan *chan) {
    if (!chan) {
        return;
    }
#ifndef _WIN32
    pthread_mutex_destroy(&chan->lock);
    pthread_cond_destroy(&chan->not_empty);
    pthread_cond_destroy(&chan->not_full);
#endif
    free(chan->buf);
    free(chan);
}

bool megh_chan_send(MeghChan *chan, void *item) {
    if (!chan) {
        return false;
    }
#ifdef _WIN32
    AcquireSRWLockExclusive(&chan->lock);
    while (chan->count == chan->capacity && !chan->closed) {
        SleepConditionVariableSRW(&chan->not_full, &chan->lock, INFINITE, 0);
    }
    if (chan->closed) {
        ReleaseSRWLockExclusive(&chan->lock);
        return false;
    }
    chan->buf[chan->tail] = item;
    chan->tail = (chan->tail + 1) % chan->capacity;
    chan->count++;
    WakeConditionVariable(&chan->not_empty);
    ReleaseSRWLockExclusive(&chan->lock);
#else
    pthread_mutex_lock(&chan->lock);
    while (chan->count == chan->capacity && !chan->closed) {
        pthread_cond_wait(&chan->not_full, &chan->lock);
    }
    if (chan->closed) {
        pthread_mutex_unlock(&chan->lock);
        return false;
    }
    chan->buf[chan->tail] = item;
    chan->tail = (chan->tail + 1) % chan->capacity;
    chan->count++;
    pthread_cond_signal(&chan->not_empty);
    pthread_mutex_unlock(&chan->lock);
#endif
    return true;
}

bool megh_chan_recv(MeghChan *chan, void **out_item) {
    if (!chan) {
        return false;
    }
#ifdef _WIN32
    AcquireSRWLockExclusive(&chan->lock);
    while (chan->count == 0 && !chan->closed) {
        SleepConditionVariableSRW(&chan->not_empty, &chan->lock, INFINITE, 0);
    }
    if (chan->count == 0 && chan->closed) {
        ReleaseSRWLockExclusive(&chan->lock);
        return false;
    }
    void *item = chan->buf[chan->head];
    chan->head = (chan->head + 1) % chan->capacity;
    chan->count--;
    WakeConditionVariable(&chan->not_full);
    ReleaseSRWLockExclusive(&chan->lock);
#else
    pthread_mutex_lock(&chan->lock);
    while (chan->count == 0 && !chan->closed) {
        pthread_cond_wait(&chan->not_empty, &chan->lock);
    }
    if (chan->count == 0 && chan->closed) {
        pthread_mutex_unlock(&chan->lock);
        return false;
    }
    void *item = chan->buf[chan->head];
    chan->head = (chan->head + 1) % chan->capacity;
    chan->count--;
    pthread_cond_signal(&chan->not_full);
    pthread_mutex_unlock(&chan->lock);
#endif
    if (out_item) {
        *out_item = item;
    }
    return true;
}

void megh_chan_close(MeghChan *chan) {
    if (!chan) {
        return;
    }
#ifdef _WIN32
    AcquireSRWLockExclusive(&chan->lock);
    chan->closed = true;
    WakeAllConditionVariable(&chan->not_empty);
    WakeAllConditionVariable(&chan->not_full);
    ReleaseSRWLockExclusive(&chan->lock);
#else
    pthread_mutex_lock(&chan->lock);
    chan->closed = true;
    pthread_cond_broadcast(&chan->not_empty);
    pthread_cond_broadcast(&chan->not_full);
    pthread_mutex_unlock(&chan->lock);
#endif
}
