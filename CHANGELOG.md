# Changelog

## v1.0.0 (2026-12-11)

Initial stable release of `megh`, a zero-dependency C11 foundation library for Linux, Windows, and macOS.

### Features
- **Memory**: `MeghArena`, `MEGH_SCRATCH_SCOPE`, `MeghVmArena` (`mmap` / `VirtualAlloc`), `MeghPool` / `MeghHandle` (generation-indexed)
- **Containers & Strings**: `MeghStr8`, `MeghVec(T)` (with C++ `decltype` cast support), `MeghMap`
- **Concurrency**: `MeghRing` (lock-free SPSC), `MeghThread`, `MeghChan`, `MeghThreadPool`
- **Networking**: `MeghSock` (TCP/UDP), `megh_poll`, `MeghEventLoop` (`epoll` on Linux, `kqueue` on macOS/BSD, `WSAPoll` on Windows)
- **OS & App**: `megh_file_*`, `megh_dir_list`, `megh_proc_run`, `megh_json_parse` / `megh_json_stringify`, `megh_cli_parse`, `MeghHttpRouter` (`Content-Length` + `Transfer-Encoding: chunked`), `MEGH_LOG_*`, `MEGH_TEST_*`
- **Packaging & Testing**: Single-header `megh.h`, CMake, Make, `clib.json`, `pkg-config`, libFuzzer target (`tests/fuzz_parsers.c`), and CI across Linux (GCC/Clang ASan+UBSan+TSan, C++17), macOS, and Windows.
