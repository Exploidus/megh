# megh

Zero-dependency C11 foundation library for Linux, Windows, and macOS.

## Single-header usage

Copy `megh.h` into your project and define `MEGH_IMPLEMENTATION` in one `.c` file:

```c
#define MEGH_IMPLEMENTATION
#include "megh.h"

int main(void) {
    MeghArena *arena = megh_arena_create(64 * 1024);

    MEGH_SCRATCH_SCOPE(arena) {
        MeghStr8 msg = megh_str8_fmt(arena, "megh %d.%d.%d", 0, 1, 0);
        printf("%.*s\n", (int)msg.len, msg.data);
    }

    megh_arena_destroy(arena);
    return 0;
}
```

Link `-pthread` on POSIX or `-lws2_32` on Windows.

## Modules

- **Memory**: `MeghArena` / `MEGH_SCRATCH_SCOPE` (chunked linear), `MeghVmArena` (`mmap` / `VirtualAlloc`), `MeghPool` / `MeghHandle` (generation-indexed)
- **Containers & Strings**: `MeghStr8` (fat-pointer slices), `MeghVec(T)`, `MeghMap` (open-addressing)
- **Concurrency**: `MeghRing` (lock-free SPSC), `MeghThread`, `MeghChan`, `MeghThreadPool`
- **Networking**: `MeghSock` (TCP/UDP), `megh_poll`, `MeghEventLoop` (`epoll` / `kqueue` / `WSAPoll`)
- **OS & App**: `megh_file_*`, `megh_dir_list`, `megh_proc_run`, `megh_json_parse`, `megh_cli_parse`, `MeghHttpRouter`, `MEGH_LOG_*`, `MEGH_TEST_*`

## Build & Test

```sh
# Make
make test

# CMake
cmake -B build && cmake --build build

# clib
clib install Exploidus/megh
```

Regenerate `megh.h` after editing `include/` or `src/`:

```sh
python3 scripts/amalgamate.py
```

## Benchmark (`examples/bench_arena.c`)

1,000,000 x 32-byte allocations (Windows MinGW GCC `-O2`):

```
malloc/free : 54.14 ms
Megh Arena  : 10.22 ms (5.30x faster)
```

## License

MIT — see [LICENSE](LICENSE).
