# Spike S5: Lua sandbox (raw C API vs sol2)

Two questions (ARCH-06):

1. Can the plugin limits in design doc §4.6.3 actually be enforced, and where do they leak?
2. Is sol2's convenience worth its cost compared with the raw Lua C API?

The answer goes into `docs/adr/0004-lua-binding.md`.

## What's here

| File | What it is |
|---|---|
| `sandbox.hpp` | The interface both sandboxes implement: limits, typed result, `ISandbox` |
| `api_fixture.hpp` | The fake game API (`Token`, the engine's seeded RNG), plain C++ |
| `lua_guard.hpp/.cpp` | **The safety core, shared by both**: allocator cap, count hook, library whitelist, read-only proxies, string/pattern guards, text-only `load`, error-catching wrappers |
| `raw_sandbox.cpp/.hpp` | API bindings and call path with the plain C API |
| `sol_sandbox.cpp/.hpp` | The same with sol2 |
| `hostile/*.lua` | The attack scripts. First line: `-- expect: ok/timeout/oom/denied/error` |
| `support/victim.lua` | Runs after every attack in the same state; fails if anything leaked |
| `hostile_test.cpp` | The runner: one ctest per implementation and script |
| `bench_lua.cpp` | Google Benchmark: call cost, property access, hook cost, startup |

Why a shared core: every limit is enforced through the C API (allocator, hook,
library opening). sol2 sits on top of the same `lua_State`. So the comparison is not
"which is safer" but "does the convenience layer cost anything, or get in the way?"

## Setup

Nothing new to install. Lua comes from the core dependencies and sol2 and Google
Benchmark from the `spikes` vcpkg feature, all added in S10. Add one line to
`tools/spikes/CMakeLists.txt`:

```cmake
add_subdirectory(s5_lua)
```

Without the spike libraries (a non-spikes preset), only the raw sandbox and its tests
are built.

## Running the checkpoints

```powershell
cmake --preset dev-mingw-spikes
cmake --build --preset dev-mingw-spikes      # or: cmake --build build/dev-mingw-spikes
ctest --test-dir build/dev-mingw-spikes -R s5 --output-on-failure
```

| Step | Test(s) | You should see |
|---|---|---|
| **L1** | `s5.hostile.raw.basic_arithmetic` | A raw state runs a plugin |
| **L2** | `s5.hostile.raw.basic_whitelist`, `use_os`, `use_io`, `use_debug`, `use_require` | `os`, `io`, `debug`, `dofile`... are absent / denied |
| **L3** | `s5.hostile.raw.infinite_loop` | Timeout, host survives |
| **L4** | `s5.hostile.raw.alloc_bomb` | OutOfMemory at the cap |
| **L5** | `ctest -R s5.hostile.raw` | Whole suite passes on raw |
| **L6** | `ctest -R s5.hostile.sol2` | Same suite passes on sol2 |
| **L7** | `s5_bench` (below) | The benchmarks run |

Each test prints its typed result, how long it took, the message, whether the victim
plugin ran afterwards, and memory before/after. To see it for one script:

```powershell
ctest --test-dir build/dev-mingw-spikes -R s5.hostile.sol2.pcall_swallow -V
```

The suite also runs in CI with everything else (`ctest --preset ci-*`), so the limits are
checked on GCC, MinGW and MSVC on every push.

## Benchmarks (L7)

Use a **Release** build and run by hand, with nothing else heavy running:

```powershell
cmake --preset dev-mingw-release -DARCANE_BUILD_SPIKES=ON -DVCPKG_MANIFEST_FEATURES=spikes
cmake --build build/dev-mingw-release --target s5_bench
build/dev-mingw-release/tools/spikes/s5_lua/s5_bench --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

(Or use the `spikes-release` preset if that's set up for your platform.)

Read the `_median` rows. `ns_per_op` is nanoseconds per Lua-loop iteration, even
though Google Benchmark prints an `s` after it. `hook_cost/<impl>/0` is the same loop
with the time limit off, so `hook_cost/x/1000` divided by `hook_cost/x/0` is what the
time limit costs.

## Compile time, size and lines of code

Compile time (Release), one translation unit at a time:

```powershell
cmake --build build/dev-mingw-release --target s5_raw s5_sol s5_guard   # warm up
Measure-Command { cmake --build build/dev-mingw-release --target s5_raw --clean-first }
```

`--clean-first` rebuilds everything the target depends on, so for clean numbers delete
the one object file instead and time the rebuild (`tools/spikes/s5_lua/CMakeFiles/s5_sol.dir/sol_sandbox.cpp.obj`).

Size: the size of `libs5_raw.a` vs `libs5_sol.a` (MinGW), or `s5_raw.lib` vs
`s5_sol.lib` (MSVC).

Lines of code (non-blank, non-comment):

```powershell
(Get-Content raw_sandbox.cpp | Where-Object { $_ -notmatch '^\s*(//|$)' }).Count
(Get-Content sol_sandbox.cpp | Where-Object { $_ -notmatch '^\s*(//|$)' }).Count
```

## Things this spike deliberately decides (see ADR 0004)

- **Reading a forbidden name raises `[denied]`** instead of returning `nil`, so the
  hostile suite gets a typed result. Feature checks like `if os then` therefore fail
  in plugins. The plugin API docs must say so.
- **`load()` takes source text only.** Binary chunks and reader functions are refused.
- **No `__gc` in plugin metatables.** Finalizers run outside any time budget.
- **`pcall`, `xpcall`, `coroutine.resume` and `coroutine.close` are wrapped**, so a
  plugin can't catch the timeout or out-of-memory error and keep going.
- **The memory cap applies only while plugin code runs.** A refusal outside a protected
  call would abort the process (sol2 creates registry references outside `lua_pcall`).
- **One Lua state can hold several plugins** (each in its own environment), but the
  memory cap is per state. The real plugin system should use one state per plugin.
