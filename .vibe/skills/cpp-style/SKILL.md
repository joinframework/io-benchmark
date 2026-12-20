---
name: cpp-style
description: C++20 style for io-benchmark. Load before editing or reviewing any .hpp or .cpp file, and when checking clang-format, includes, naming, classes, errors or Doxygen.
---

# C++ style

`.clang-format` is enforced (hook, or `clang-format-19`); never hand-format.

## Layout
- C++20, no extensions. Space before every `(` (`foo (a)`; except `operator~(T)`). Allman braces on every control statement, no one-line functions or lambdas. Constructor initializers one per line, leading comma. Digit separators `1'000'000`.
- Header: MIT license, `#ifndef IO_BENCH_<NAME>_HPP` (no `#pragma once`), content in indented `namespace bench` (`bench::reactor`, `bench::proactor` for the model scenarios).
- Include groups, in order: `// bench.`, `// Libraries.`, `// C++.`, `// C.` (kernel `<linux/...>` too); each group from the longest line to the shortest, never sorted alphabetically. `<common/...>` and `<adapters/...>` for the harness.
- Include what you use: include the header of every symbol used directly, never rely on transitive includes (standard headers above all).
- Header-only, classes implemented in class; the only source file besides the `bench_*.cpp` is the malloc interposer `common/alloc.cpp`. Helpers nest in the owning class; helper namespaces are `details`. Harness code lives in `benchmarks/common/`, one adapter header per library and model in `benchmarks/adapters/<reactor|proactor>/`; a `bench_*.cpp` only defines its benchmarks and registers them through the `IO_BENCH_ADAPTER (Adapter)` macro expanded by `IO_BENCH_ADAPTERS`.
- Each out-of-class definition (the functions of `alloc.cpp`) has this banner, `CLASS` left empty for a free function:

```cpp
// =========================================================================
//   CLASS     :
//   METHOD    : malloc
// =========================================================================
```

## Naming
- `PascalCase` types, enum classes and values, template parameters, aliases; `camelCase` functions and variables, accessors `get`/`set`/`is`/`has`.
- Members `_camelCase`, default-initialised when they have a sentinel (`int _fd = -1;`), no `m_`. `this->` only for base members (dependent bases in templates). Public constants `camelCase`, private `static constexpr` `_camelCase`; traits `snake_case_v`; macros `IO_BENCH_UPPER`.
- Bitmask enums: `enum class X : uint32_t`, values `1L << n`, full set of free bit operators.
- Adapters `<Library>[<Backend>]Adapter` (`LibevEpollAdapter`, `JoinIoUringSqpollAdapter`), `name` = `"<library>/<backend>"`; benchmark functions `BM_<Scenario>`, registered as `"<Model>/<Scenario>/<Variant>/<Adapter>"` with a named argument (`conns`, `burst`, ...): the names `plots/plot.py` parses.

## Classes
- Order: `public`, `protected`, `private`; constructors, special members, destructor, API.
- Accessors follow the order of the members they expose.
- Special members explicit (`= delete` copy then move, or `= default`); moved-from objects stay valid and empty. `explicit` single-argument constructors, `override` always, `virtual ~X` only on real bases, `final` on leaves.
- `noexcept` when it cannot throw, `constexpr` wherever possible, `[[maybe_unused]]` on unused parameters, `static_assert` with message. No `[[nodiscard]]`.

## Errors and idioms
- A failed syscall, an unexpected short transfer or a library error aborts the benchmark through `fatal (what, err)`: no exceptions, no error codes passed up. Capture `errno` right after the failing call.
- Named casts only: `static_cast` (common), `reinterpret_cast` at the OS boundary, rarely `const_cast`; no C casts or `dynamic_cast`. `nullptr`, never `NULL`. `uint8_t`, `size_t` unprefixed.
- The harness (`common/`) uses only the standard library, POSIX and Google Benchmark, never a measured library, Join included; adapters use their own library's API. No `std::function`, `std::mutex` or allocation on the per-operation path of the harness.
- Google Benchmark for registration, timing (`UseRealTime`), counters and repetitions; nothing hand-written that it already provides.

## Doxygen
- Every header declaration: `/**`, ` * @brief ...` (lowercase), then `@param`/`@return`/`@throw` lines, ` */`. One short line per tag, a noun phrase ending with a period, a few words; no rationale, no "when/until/by/so that" clause (it goes in the reply or commit). A comment moved or copied is rewritten to this rule. Wording: `create instance.`, `destroy instance.`, `copy constructor.`, `move assignment operator.`, `@param other other object to copy.`, `@return current object.`. Class members: `/// text.` above; enum values and plain struct fields: trailing `/**< ... */`.
- No comments inside function bodies; explanations belong in the README.
