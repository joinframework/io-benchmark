---
name: add-library
description: Add an I/O library, or a backend of one, to the comparison. Use when asked to benchmark a new event loop or backend.
---

# Add a library

1. `cmake/deps.cmake`: `FetchContent_Declare` pinned to a release tag (`URL` and hash for a tarball), static, `-march=native`; a library without a CMake build is compiled there, as libev and ACE are.
2. `benchmarks/adapters/<reactor|proactor>/<library>.hpp`: copy the closest adapter of the model, one class per backend, `name = "<library>/<backend>"`. Implement the shared contract (`common/scenarios.hpp`: `Task`, `thread`, `post`, `Timer`, `timer`, `arm`, `cancel`, optional `timerResolution`) and the model's (`watch`/`want`/`unwatch` in `common/reactor_scenarios.hpp`, `open`/`read`/`write`/`flush`/`Listener`/`listen`/`accept`/`close`, optional `File`/`file`/`read` at an offset, in `common/proactor_scenarios.hpp`), with every rule of the README "Adapter contract".
3. `benchmarks/performance/CMakeLists.txt`: one `add_io_benches (<model> <library>[_<backend>] <header> ADAPTERS ... LINK ... [DEFINITIONS ...] [FILES | FILES_ONLY])` per compile-time backend; runtime backends share one call.
4. `plots/plot.py`: the name in `LIBRARY_ORDER`, the family in `_FAMILY_COLORS`.
5. `README.md`: the Libraries table and the library's paragraph (backends, how it is driven, deviations), then the results after a campaign (skill `benchmark`).

Rules: the library's native mechanism where it has one (post, submission, timer), else the shared `TaskQueue`; watches and streams are reused, nothing allocated per connection; library defaults beyond the backend choice; the adapter adds no allocation, lock or syscall of its own per operation; it adopts or watches the sockets of `common/net.hpp`, and reopens one only when the library cannot adopt it (say so in the README). Check with a short run of each new binary that the library answers every configuration.
