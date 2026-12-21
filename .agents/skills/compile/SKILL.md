---
name: compile
description: Configure and build io-benchmark. Use to compile a change or fix build errors.
---

# Compile

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j --target <target>
```

Targets: `bench_<reactor|proactor>_<pingpong|pump|churn|disk|post|timer|mixed|idle>_<library>[_<backend>]` (e.g. `bench_proactor_idle_join_io_uring`; disk is proactor only, built for the adapters declared with `FILES` or `FILES_ONLY`), in `build/benchmarks/performance/` (list: `cmake --build build --target help | grep bench_`). Flags: `-O3 -march=native -Wall -Wextra`; fix warnings in the harness and adapters, never silence them. liburing >= 2.3 must be installed (`pkg-config --modversion liburing`).

Dependencies come from `cmake/deps.cmake`: Join from `main`, the others at a release. An existing tree may already point Join to a local checkout: check `grep FETCHCONTENT_SOURCE_DIR_JOIN <tree>/CMakeCache.txt`. To build against another checkout, use another tree: `cmake -B <scratchpad>/build-<name> -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_SOURCE_DIR_JOIN=<path>`. A build error inside a dependency is that library's defect: report it with its `path:line`.

## Report

Targets built, Join source (commit or local path), first error in full on failure.
