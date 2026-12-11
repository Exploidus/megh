#if !defined(_WIN32)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#endif

#include "megh.h"

#include <errno.h>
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
#include <dirent.h>
#include <pthread.h>
#include <sys/mman.h>
#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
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
    bool ok = (written == data.len) && (fflush(f) == 0);
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

uint64_t megh_time_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq = {0};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t q = (uint64_t)now.QuadPart;
    uint64_t f = (uint64_t)freq.QuadPart;
    return (q / f) * 1000000000ULL + ((q % f) * 1000000000ULL) / f;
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
    for (int i = 0; i < 8; i++) {
        size_t head1 = atomic_load_explicit(&ring->head, memory_order_acquire);
        size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
        size_t head2 = atomic_load_explicit(&ring->head, memory_order_acquire);
        if (head1 == head2) {
            size_t len = tail - head1;
            return len <= ring->capacity ? len : ring->capacity;
        }
    }
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    size_t len = tail - head;
    return len <= ring->capacity ? len : 0;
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

/*
 * Virtual-Memory Backed Arena (mmap / VirtualAlloc)
 */

static size_t megh__os_page_size(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize ? (size_t)si.dwPageSize : 4096;
#else
    long ps = sysconf(_SC_PAGESIZE);
    return ps > 0 ? (size_t)ps : 4096;
#endif
}

MeghVmArena *megh_vm_arena_create(size_t reserve_size) {
    size_t ps = megh__os_page_size();
    size_t cap = MEGH_ALIGN_UP(reserve_size ? reserve_size : ps * 16, ps);
    uint8_t *base = NULL;
#ifdef _WIN32
    base = (uint8_t *)VirtualAlloc(NULL, cap, MEM_RESERVE, PAGE_NOACCESS);
#else
    void *p = mmap(NULL, cap, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p != MAP_FAILED) {
        base = (uint8_t *)p;
    }
#endif
    if (!base) {
        return NULL;
    }
    MeghVmArena *arena = (MeghVmArena *)calloc(1, sizeof(MeghVmArena));
    if (!arena) {
#ifdef _WIN32
        VirtualFree(base, 0, MEM_RELEASE);
#else
        munmap(base, cap);
#endif
        return NULL;
    }
    arena->base = base;
    arena->reserved = cap;
    arena->page_size = ps;
    return arena;
}

void megh_vm_arena_destroy(MeghVmArena *arena) {
    if (!arena) {
        return;
    }
    if (arena->base) {
#ifdef _WIN32
        VirtualFree(arena->base, 0, MEM_RELEASE);
#else
        munmap(arena->base, arena->reserved);
#endif
    }
    free(arena);
}

void *megh_vm_arena_alloc(MeghVmArena *arena, size_t size, size_t align) {
    if (!arena || !arena->base || size == 0) {
        return NULL;
    }
    if (align == 0 || (align & (align - 1)) != 0) {
        align = sizeof(void *);
    }
    size_t aligned = MEGH_ALIGN_UP(arena->used, align);
    if (aligned > arena->reserved || size > arena->reserved - aligned) {
        return NULL;
    }
    size_t new_used = aligned + size;
    if (new_used > arena->committed) {
        size_t new_commit = MEGH_ALIGN_UP(new_used, arena->page_size);
        if (new_commit > arena->reserved) {
            new_commit = arena->reserved;
        }
#ifdef _WIN32
        if (!VirtualAlloc(arena->base + arena->committed,
                          new_commit - arena->committed,
                          MEM_COMMIT, PAGE_READWRITE)) {
            return NULL;
        }
#else
        if (mprotect(arena->base + arena->committed,
                     new_commit - arena->committed,
                     PROT_READ | PROT_WRITE) != 0) {
            return NULL;
        }
#endif
        arena->committed = new_commit;
    }
    void *ptr = arena->base + aligned;
    memset(ptr, 0, size);
    arena->used = new_used;
    return ptr;
}

void megh_vm_arena_reset(MeghVmArena *arena) {
    if (arena) {
        arena->used = 0;
    }
}

/*
 * Fixed Worker Thread Pool
 */

typedef struct MeghPoolTask {
    MeghTaskFn fn;
    void *arg;
} MeghPoolTask;

struct MeghThreadPool {
    MeghChan *queue;
    MeghThread **workers;
    size_t num_workers;
    size_t pending;
#ifdef _WIN32
    SRWLOCK lock;
    CONDITION_VARIABLE idle_cv;
#else
    pthread_mutex_t lock;
    pthread_cond_t idle_cv;
#endif
};

static void *megh__pool_worker(void *arg) {
    MeghThreadPool *pool = (MeghThreadPool *)arg;
    void *raw = NULL;
    while (megh_chan_recv(pool->queue, &raw)) {
        MeghPoolTask *task = (MeghPoolTask *)raw;
        if (task) {
            if (task->fn) {
                task->fn(task->arg);
            }
            free(task);
        }
#ifdef _WIN32
        AcquireSRWLockExclusive(&pool->lock);
        if (pool->pending > 0) {
            pool->pending--;
        }
        if (pool->pending == 0) {
            WakeAllConditionVariable(&pool->idle_cv);
        }
        ReleaseSRWLockExclusive(&pool->lock);
#else
        pthread_mutex_lock(&pool->lock);
        if (pool->pending > 0) {
            pool->pending--;
        }
        if (pool->pending == 0) {
            pthread_cond_broadcast(&pool->idle_cv);
        }
        pthread_mutex_unlock(&pool->lock);
#endif
    }
    return NULL;
}

MeghThreadPool *megh_pool_exec_create(size_t num_workers, size_t queue_cap) {
    if (num_workers == 0) {
        num_workers = 1;
    }
    if (queue_cap == 0) {
        queue_cap = 64;
    }
    MeghThreadPool *pool = (MeghThreadPool *)calloc(1, sizeof(MeghThreadPool));
    if (!pool) {
        return NULL;
    }
    pool->queue = megh_chan_create(queue_cap);
    pool->workers = (MeghThread **)calloc(num_workers, sizeof(MeghThread *));
    if (!pool->queue || !pool->workers) {
        megh_chan_destroy(pool->queue);
        free(pool->workers);
        free(pool);
        return NULL;
    }
    pool->num_workers = num_workers;
#ifdef _WIN32
    InitializeSRWLock(&pool->lock);
    InitializeConditionVariable(&pool->idle_cv);
#else
    pthread_mutex_init(&pool->lock, NULL);
    pthread_cond_init(&pool->idle_cv, NULL);
#endif
    for (size_t i = 0; i < num_workers; i++) {
        pool->workers[i] = megh_thread_spawn(megh__pool_worker, pool);
        if (!pool->workers[i]) {
            megh_chan_close(pool->queue);
            for (size_t j = 0; j < i; j++) {
                megh_thread_join(pool->workers[j]);
            }
            megh_chan_destroy(pool->queue);
#ifdef _WIN32
            (void)0;
#else
            pthread_mutex_destroy(&pool->lock);
            pthread_cond_destroy(&pool->idle_cv);
#endif
            free(pool->workers);
            free(pool);
            return NULL;
        }
    }
    return pool;
}

bool megh_pool_exec_submit(MeghThreadPool *pool, MeghTaskFn fn, void *arg) {
    if (!pool || !fn) {
        return false;
    }
    MeghPoolTask *task = (MeghPoolTask *)malloc(sizeof(MeghPoolTask));
    if (!task) {
        return false;
    }
    task->fn = fn;
    task->arg = arg;
#ifdef _WIN32
    AcquireSRWLockExclusive(&pool->lock);
    pool->pending++;
    ReleaseSRWLockExclusive(&pool->lock);
#else
    pthread_mutex_lock(&pool->lock);
    pool->pending++;
    pthread_mutex_unlock(&pool->lock);
#endif
    if (!megh_chan_send(pool->queue, task)) {
#ifdef _WIN32
        AcquireSRWLockExclusive(&pool->lock);
        pool->pending--;
        ReleaseSRWLockExclusive(&pool->lock);
#else
        pthread_mutex_lock(&pool->lock);
        pool->pending--;
        pthread_mutex_unlock(&pool->lock);
#endif
        free(task);
        return false;
    }
    return true;
}

void megh_pool_exec_wait(MeghThreadPool *pool) {
    if (!pool) {
        return;
    }
#ifdef _WIN32
    AcquireSRWLockExclusive(&pool->lock);
    while (pool->pending > 0) {
        SleepConditionVariableSRW(&pool->idle_cv, &pool->lock, INFINITE, 0);
    }
    ReleaseSRWLockExclusive(&pool->lock);
#else
    pthread_mutex_lock(&pool->lock);
    while (pool->pending > 0) {
        pthread_cond_wait(&pool->idle_cv, &pool->lock);
    }
    pthread_mutex_unlock(&pool->lock);
#endif
}

void megh_pool_exec_destroy(MeghThreadPool *pool) {
    if (!pool) {
        return;
    }
    megh_pool_exec_wait(pool);
    megh_chan_close(pool->queue);
    for (size_t i = 0; i < pool->num_workers; i++) {
        megh_thread_join(pool->workers[i]);
    }
#ifndef _WIN32
    pthread_mutex_destroy(&pool->lock);
    pthread_cond_destroy(&pool->idle_cv);
#endif
    megh_chan_destroy(pool->queue);
    free(pool->workers);
    free(pool);
}

/*
 * Cross-Platform Subprocess & Directory Traversal
 */

bool megh_proc_run(const char *const *argv, MeghArena *arena,
                   MeghStr8 *out_stdout, int *out_exit_code) {
    if (!argv || !argv[0]) {
        return false;
    }
    if (out_stdout) {
        *out_stdout = (MeghStr8){NULL, 0};
    }
    if (out_exit_code) {
        *out_exit_code = -1;
    }
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = {sizeof(SECURITY_ATTRIBUTES), NULL, TRUE};
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    size_t cmd_len = 1;
    for (size_t i = 0; argv[i]; i++) {
        cmd_len += strlen(argv[i]) + 4;
    }
    char *cmdline = (char *)calloc(1, cmd_len);
    if (!cmdline) {
        CloseHandle(rd);
        CloseHandle(wr);
        return false;
    }
    size_t pos = 0;
    for (size_t i = 0; argv[i]; i++) {
        if (i > 0) {
            cmdline[pos++] = ' ';
        }
        bool need_quote = strchr(argv[i], ' ') != NULL || argv[i][0] == '\0';
        if (need_quote) {
            cmdline[pos++] = '"';
        }
        size_t alen = strlen(argv[i]);
        memcpy(cmdline + pos, argv[i], alen);
        pos += alen;
        if (need_quote) {
            cmdline[pos++] = '"';
        }
    }

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    BOOL ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    free(cmdline);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return false;
    }

    size_t cap = 4096, total = 0;
    char *buf = (char *)malloc(cap);
    if (buf) {
        DWORD n = 0;
        while (ReadFile(rd, buf + total, (DWORD)(cap - total - 1), &n, NULL) && n > 0) {
            total += (size_t)n;
            if (cap - total < 1024) {
                char *nb = (char *)realloc(buf, cap * 2);
                if (!nb) {
                    break;
                }
                buf = nb;
                cap *= 2;
            }
        }
    }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (out_exit_code) {
        *out_exit_code = (int)code;
    }
    if (out_stdout && arena && buf) {
        uint8_t *copy = (uint8_t *)megh_arena_alloc(arena, total + 1);
        if (copy) {
            memcpy(copy, buf, total);
            copy[total] = '\0';
            *out_stdout = (MeghStr8){copy, total};
        }
    }
    free(buf);
    return true;
#else
    int pfd[2];
    if (pipe(pfd) != 0) {
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t cap = 4096, total = 0;
    char *buf = (char *)malloc(cap);
    if (buf) {
        for (;;) {
            ssize_t n = read(pfd[0], buf + total, cap - total - 1);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                break;
            }
            total += (size_t)n;
            if (cap - total < 1024) {
                char *nb = (char *)realloc(buf, cap * 2);
                if (!nb) {
                    break;
                }
                buf = nb;
                cap *= 2;
            }
        }
    }
    close(pfd[0]);
    int status = 0;
    pid_t wrc;
    do {
        wrc = waitpid(pid, &status, 0);
    } while (wrc < 0 && errno == EINTR);
    if (wrc < 0) {
        free(buf);
        return false;
    }
    if (out_exit_code) {
        *out_exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    if (out_stdout && arena && buf) {
        uint8_t *copy = (uint8_t *)megh_arena_alloc(arena, total + 1);
        if (copy) {
            memcpy(copy, buf, total);
            copy[total] = '\0';
            *out_stdout = (MeghStr8){copy, total};
        }
    }
    free(buf);
    return true;
#endif
}

MeghVec(MeghDirEntry) megh_dir_list(MeghArena *arena, const char *path,
                                    bool *out_ok) {
    if (out_ok) {
        *out_ok = false;
    }
    if (!arena || !path) {
        return NULL;
    }
    MeghVec(MeghDirEntry) entries = NULL;
#ifdef _WIN32
    size_t plen = strlen(path);
    char *pattern = (char *)megh_arena_alloc(arena, plen + 4);
    if (!pattern) {
        return NULL;
    }
    snprintf(pattern, plen + 4, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
            continue;
        }
        size_t nlen = strlen(fd.cFileName);
        char *name_copy = (char *)megh_arena_alloc(arena, nlen + 1);
        if (!name_copy) {
            FindClose(h);
            return NULL;
        }
        memcpy(name_copy, fd.cFileName, nlen + 1);
        MeghDirEntry e;
        e.name = name_copy;
        e.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.size = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
        megh_vec_push(arena, entries, e);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(path);
    if (!d) {
        return NULL;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        size_t nlen = strlen(de->d_name);
        char *name_copy = (char *)megh_arena_alloc(arena, nlen + 1);
        if (!name_copy) {
            closedir(d);
            return NULL;
        }
        memcpy(name_copy, de->d_name, nlen + 1);
        size_t full_len = strlen(path) + nlen + 2;
        char *full = (char *)megh_arena_alloc(arena, full_len);
        bool is_dir = false;
        uint64_t fsize = 0;
        if (full) {
            snprintf(full, full_len, "%s/%s", path, de->d_name);
            struct stat st;
            if (stat(full, &st) == 0) {
                is_dir = S_ISDIR(st.st_mode);
                fsize = (uint64_t)st.st_size;
            }
        }
        MeghDirEntry e;
        e.name = name_copy;
        e.is_dir = is_dir;
        e.size = fsize;
        megh_vec_push(arena, entries, e);
    }
    closedir(d);
#endif
    if (out_ok) {
        *out_ok = true;
    }
    return entries;
}
