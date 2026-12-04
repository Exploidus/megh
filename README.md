# megh

Minimal C11 systems foundation. Zero external dependencies, works on Linux, Windows, and macOS.

## Modules

- `MeghArena` / `MEGH_SCRATCH_SCOPE`: chunked linear & scoped temp allocators
- `MeghPool` / `MeghHandle`: generation-indexed handle pool (prevents use-after-free)
- `MeghStr8`: fat-pointer string slices (`megh_str8_slice`, `megh_str8_fmt`, `megh_str8_trim`)
- `MeghVec(T)` / `MeghMap`: arena-backed dynamic arrays & open-addressing hash map
- `MeghRing`: lock-free SPSC ring buffer (`<stdatomic.h>`)
- `MeghThread` / `MeghChan`: Win32 + POSIX threads and bounded channels

## Build & Test

```sh
# Linux / macOS (GCC or Clang with ASan + UBSan)
cc -std=c11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude \
   src/megh_core.c src/megh_os.c tests/test_megh.c -pthread -o build_test && ./build_test

# Windows (MinGW GCC)
gcc -std=c11 -O2 -Wall -Wextra -Werror -Iinclude \
    src/megh_core.c src/megh_os.c tests/test_megh.c -o build_test.exe && build_test.exe
```

## Example

```c
#include "megh.h"
#include <stdio.h>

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

## Benchmark (`examples/bench_arena.c`)

1,000,000 x 32-byte allocations (Windows MinGW GCC `-O2`):

```
malloc/free : 54.14 ms
Meghil Arena : 10.22 ms (5.30x faster)
```
