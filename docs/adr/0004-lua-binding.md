# ADR 0004: Lua plugin sandbox and binding library

- **Status:** Accepted
- **Date:** 2026-12-07
- **Story:** ARCH-06, spike S5
- **Decision log:** D-02 (Lua binding)

## Context

Plugins are Lua scripts written by other people. Design doc §4.6.3 says they must be sandboxed:
no files, no processes, no freezing the app, no eating all the memory. It lists the limits: a
whitelist of standard libraries, the engine's own seeded RNG, an instruction-count time budget per
handler (50 ms UI, 250 ms rules), a memory cap per plugin (e.g. 64 MB), recursion and stack limits,
guards on `string.rep` and pattern blowups, a separate `_ENV` per plugin with read-only shared API
tables, and `pcall` around every entry point.

Two questions:

1. Can these limits actually be enforced, and where do they leak?
2. Is sol2 worth its cost compared with the raw Lua C API?

All the limits are enforced through the C API (allocator, hook, library opening) whichever binding
is used, so question 2 is about cost and interference, not about which is safer.

## Options

1. **Raw Lua C API** for the API bindings and calls.
2. **sol2** for the API bindings and calls, on top of the same C API safety core.

(LuaJIT was not considered: its hooks don't fire inside JIT-compiled code, and it is stuck on Lua 5.1
semantics. The design doc assumes standard Lua.)

## Method

- `tools/spikes/s5_lua/`. One safety core (`lua_guard.cpp`) used by both implementations; each
  implementation only adds its bindings for a fake API (`token` with `hp`/`name`/`move`, `engine`
  with `roll`/`noop`/`version`) and its call path.
- **Hostile suite:** 31 scripts in `hostile/`, each with an expected typed result. Each runs in a
  fresh sandbox under the "rules" limits (250 ms, 64 MB, depth 200, 4 MB strings). After each attack
  the runner unloads it and runs `support/victim.lua` in the same state, which fails if anything
  leaked (globals, replaced library functions, changed API tables, reachable metatables).
  One ctest per implementation and script, so CI runs all 62 on every compiler.
- **Benchmarks:** Google Benchmark, Release, median of 5.
- Built and run with warnings as errors on GCC 13 and Clang 18, and under AddressSanitizer +
  UBSan (GCC). Windows MinGW: hostile suite and benchmarks run locally (Release). MSVC: CI.

### Tested versions and licenses

| Library | Version | License | Notes |
|---|---|---|---|
| Lua | 5.5.1 (vcpkg baseline) | MIT | Built as C, so Lua errors are `longjmp` |
| sol2 | 3.5.0 (released Feb 2025) | MIT | Lua 5.5 support only through vcpkg's patch `lua-5.5.diff` (a variation of upstream PR #1723) |
| Google Benchmark | 1.10.0 (vcpkg baseline) | Apache-2.0 | Benchmarks only |

## How each limit is enforced

| Limit (§4.6.3) | Mechanism |
|---|---|
| Library whitelist | Libraries opened one by one (`luaL_requiref`): base, string, table, math, utf8, coroutine. Never "open all, then delete". Each plugin env is a copy of a template; the real globals are never reachable. |
| Removed functions | `os`, `io`, `debug`, `package`, `require`, `dofile`, `loadfile`, `collectgarbage`, `rawset`, `warn` are absent. Reading one raises `[denied]` (the env's `__index`). `string.dump` and `math.randomseed` are removed. |
| `load` text only | Per-plugin `load()`: source text only (no reader functions), mode forced to `"t"`, binary chunks refused, size-capped, and the loaded code gets the plugin's own env by default. |
| Engine RNG | `math.random` replaced by the engine's seeded RNG. |
| Time budget | Count hook every N instructions checks a deadline and raises `[timeout]`. The flag is sticky for the rest of the call. Coroutines inherit the hook. |
| Catching the limit errors | `pcall`, `xpcall`, `coroutine.resume`, `coroutine.close` are wrapped: if a limit was hit during the inner call, the error is raised again. These four are the only error-catching entry points in the whitelisted libraries. |
| Memory cap | Custom allocator, per state. It refuses growth past the cap **only while plugin code runs**: a refusal outside `lua_pcall` would abort the process. |
| Recursion | The hook checks the call depth (`lua_getstack` at the limit); Lua's own stack limit is the backstop. |
| `string.rep` | Size checked before anything is allocated. Installed in the real string table, because `("x"):rep(n)` reaches it through the string metatable. |
| Pattern blowups | `find`/`match`/`gmatch`/`gsub` estimate the worst-case backtracking first and refuse above a budget (see "What we could not stop"). |
| Read-only shared tables | Libraries and the API are empty proxies (`__index` to the real table, `__newindex` raises, `__pairs`/`__len` forward, `__metatable` locked). `rawset` is removed. The string metatable and userdata metatables are locked. |
| Separate `_ENV` | One env per plugin with a locked metatable (no `setmetatable(_ENV, ...)`). |
| Finalizers | `setmetatable` refuses a metatable with `__gc`: finalizers run at unpredictable times and their errors become warnings, so no budget applies. |

## Results

### Hostile suite

All 31 scripts give the expected typed result on both implementations, and the victim plugin runs
cleanly after every one.

| Platform | raw | sol2 |
|---|---|---|
| Linux GCC 13 (local Debug, Release, ASan+UBSan; and CI) | 31/31 | 31/31 |
| Linux Clang 18 (Debug) | 31/31 | 31/31 (after a workaround, below) |
| Windows MinGW, local (Release, GCC 13.1) | 31/31 | 31/31 |
| Windows MinGW (CI, Debug, warnings as errors) | 31/31 | 31/31 |
| Windows MSVC (CI, Debug, warnings as errors) | 31/31 | 31/31 |

Timeouts are reported within 0.1 ms of the 250 ms budget (`infinite_loop`, `tail_call_loop`,
`coroutine_loop`, `pcall_swallow`, `xpcall_swallow`, `top_level_loop`), except `sort_stall` (below).
The memory bombs stop at the 64 MB cap in about 30 ms, and unloading the plugin brings the state back
to its baseline (about 30 KB).

### Benchmarks

Release builds, median of 5, hook every 1000 instructions. Windows: the developer machine
(4 cores / 8 threads at 2.5 GHz, MinGW GCC 13.1, `dev-mingw-spikes`). Linux: a 2-core Xeon at 2.1 GHz,
GCC 13 (reference only).

| Benchmark | Windows raw | Windows sol2 | sol2 / raw | Linux raw | Linux sol2 |
|---|---|---|---|---|---|
| C++ calls a Lua function (per call) | 242 ns | 634 ns | 2.6× | 190 ns | 566 ns |
| Lua calls a bound C++ function (per call) | 55 ns | 61 ns | 1.1× | 43 ns | 53 ns |
| `engine.roll(6)` (per call) | 71 ns | 98 ns | 1.4× | 56 ns | 78 ns |
| `token.hp = token.hp + 1` (one get + one set) | 186 ns | 362 ns | 1.9× | 159 ns | 312 ns |
| Empty sandbox: create time | 75 µs | 152 µs¹ | 2.0× | 58 µs | 96 µs |
| Empty sandbox: Lua memory | 23 KB | 31 KB | 1.4× | 23 KB | 31 KB |
| Create + load a 200-line plugin: time | 0.75 ms | 1.7 ms¹ | 2.3× | 0.58 ms | 0.63 ms |
| Create + load a 200-line plugin: Lua memory | 117 KB | 128 KB | 1.1× | 117 KB | 128 KB |

¹ Noisy on Windows (run-to-run variation 20–34%, against under 10% for every other row), most
likely OneDrive or antivirus activity. Treat the two sol2 startup times as approximate.

For scale: a 50 ms UI budget is 50,000,000 ns. A handler making 1,000 API calls spends about
0.06 ms (raw) or 0.1 ms (sol2) on call overhead.

The sol2 call cost includes looking the function up and creating registry references on every
call. A real plugin host would cache the `sol::protected_function` per entry point, which removes
most of that difference.

### What the time limit costs

Pure Lua loop, ns per iteration (Release, median of 5):

| Hook | Windows raw | Windows sol2 | Linux raw | Linux sol2 |
|---|---|---|---|---|
| Off | 5.2 | 5.0 | 4.9 | 4.7 |
| Every 100 instructions | 13.1 | 12.8 | 11.8 | 12.1 |
| Every 1000 | 12.0 | 12.0 | 11.4 | 11.0 |
| Every 10000 | 12.0 | 12.6 | 11.7 | 11.6 |

**The count hook makes pure-Lua code about 2.4× slower on both platforms, and the interval doesn't matter.** While any
count hook is set, the Lua VM goes through its hook-check path on every instruction; the interval
only changes how often the hook *function* runs. Code that mostly calls the API is affected much
less. Both implementations pay exactly the same, because the hook is in the shared core.

### Compile time, size, lines of code

Linux reference (GCC 13 Release, one translation unit):

| | raw | sol2 |
|---|---|---|
| Compile time | 1.1 s | 5.5 s |
| Code size (text + data) | 4.7 KB | 123 KB |
| Lines of binding + call code (non-blank, non-comment) | 134 | 76 |
| Shared safety core (both) | `lua_guard.cpp`, compiled once: 1.5 s | same |


### Problems and surprises found

1. **sol2 3.5.0's member-variable binding does not compile with Clang 18**
   (`function_types.hpp:110`, "address of overloaded function 'call' does not match"). GCC is
   fine. Worked around by binding properties with lambdas (`sol::property`). Any use of
   `&Type::member` in a sol2 usertype will hit this on Clang.
2. **sol2 with safeties on rejects integral floats.** `engine.roll(6.0)` and `token:move(2.0, 3.0)`
   fail under sol2 ("not a numeric type that fits exactly an integer") but work with the raw API
   and with Lua's own functions (`string.rep("a", 2.0)`). Plugin authors would hit this whenever
   arithmetic produces a float. Turning off `SOL_SAFE_NUMERICS` would instead silently truncate 6.5.
3. **sol2 doesn't lock usertype metatables.** `getmetatable(token)` would hand out sol2's
   metatable, and `getmetatable(token).__gc(token)` style attacks become possible. The shared core
   locks it with `__metatable` through the C API; this must be done for every usertype.
4. **sol2 does registry work outside `lua_pcall`.** If the memory cap could refuse it, Lua would
   panic and abort the process. Hence the cap applies only while plugin code runs.
5. **sol2's error messages from C++ exceptions have no script position** (`move: target is off
   the board`, vs the raw `attacker:7: move: (1000000000, 0) is off the board`).
6. sol2 turned a C++ exception thrown in a bound function into an ordinary Lua error correctly, and
   did not interfere with the allocator, the hook or the coroutine limits.
7. `string.rep("x", n)` copies its input once per repetition, so building a big string from a
   one-character string is slow in a Debug build. Not a limit problem (the size guard bounds it),
   but it changed how `alloc_bomb.lua` had to be written to hit the memory cap before the time limit.

## What we could not stop

1. **C functions run to completion.** The hook only fires between Lua instructions.
   - `table.sort` without a comparator compares numbers or strings entirely in C. Sorting 1M numbers
     overran the 250 ms budget by about 0.24 s (Release) to 0.7 s (Debug) before the timeout could
     fire (`sort_stall.lua`, accepted as a known limitation). Bounded only by the memory cap.
   - Pattern matching is guarded only by an **estimate**. It counts quantifiers (`*`, `+`, `-`, `?`)
     and refuses when `n^(q+1)` (unanchored) exceeds the budget (1e8). Measured unguarded:
     `.-b` over 20 KB ran 1.2 s, over 50 KB 7.9 s; `a?`×26 + `a`×26 ran 5.4 s. All are refused now.
     The estimate **over-refuses**: `gsub("%s+", " ")` on 25 KB (0.6 ms in reality) is refused
     (`pattern_false_positive.lua`). And it can't be proven to catch everything.
   - Budget 1e8 still allows up to roughly 0.3–0.6 s of real matching on this machine: more than the
     50 ms UI budget. The budget should follow the handler's time budget.
2. **The time limit costs 2.4× on pure-Lua code** (above). Not a leak, but a real cost.
3. **The memory cap is per Lua state**, not per plugin, when several plugins share a state.
4. **The emergency GC can blur OutOfMemory.** After a refusal Lua runs a full GC and retries; if
   that succeeds but the call later fails for another reason, it's still reported as OutOfMemory.
   Only happens at the cap.
5. A plugin can mislabel its own failure as Denied with `error("[denied]")`. Harmless.

## Analysis

- **Question 1:** every §4.6.3 limit is enforceable for Lua code, through the C API, and holds in
  every hostile script on both implementations. The leaks are all C functions that run long
  without calling back into Lua: patterns (guarded by an imperfect estimate) and `table.sort`
  (unguarded). Both are bounded but not by the time budget.
- **Question 2:** sol2 did not weaken or interfere with any safety mechanism. Its costs are:
  - speed: 1.1–2.6× per call on Windows (1.2–3× on Linux), from tens to hundreds of nanoseconds. Against a 50 ms budget this is
    noise unless a handler makes tens of thousands of API calls;
  - build: 5× compile time and 25× code size for a two-object API, and both grow with the API;
  - friction: a Clang compile bug, integral floats rejected, metatables that must be locked by hand;
  - maintenance: last release Feb 2025, and Lua 5.5 support only through a vcpkg patch.
  Its benefit is less, simpler binding code (76 vs 134 lines here), which grows with the size of the
  real API: dozens of types, not two.

## Decision

1. **Safety core: the raw Lua C API**, as in `lua_guard.cpp`. Every limit (allocator, hook,
   whitelist, proxies, guards, wrappers) lives there, whatever the bindings use.
2. **Bindings and calls: sol2**, on top of that core.
   - **Easier and safer to write for contributors new to Lua.** The raw API means managing the
     Lua stack by hand and obeying the longjmp rule: no C++ object with a destructor may be alive
     when a Lua error can be raised. Breaking that rule leaks or corrupts memory, with no compiler
     warning, and tests are unlikely to catch it. sol2 does the stack work, the type checks and the
     error handling.
   - **The binding code is where the codebase will grow.** The safety core is written, tested and
     rarely changes. The API will grow to dozens of types; sol2 needed 76 lines against raw's 134
     for two.
   - **Its costs are acceptable.** It is 1.1–2.6× slower per call, but that is tens to hundreds of
     nanoseconds against a 50 ms budget. Compile time and binary size are larger but only affect
     the plugin module. It passed every hostile script on GCC, Clang, MinGW and MSVC, and did not
     interfere with any limit.
   - **Its quirks are known and handled** (see Consequences).
3. **Lua version: 5.5.1, from the vcpkg baseline.** sol2 with vcpkg's Lua 5.5 patch passed
   everything on all compilers, so no pin is needed. **Fallback:** if a sol2 or Lua update breaks
   it, pin Lua to 5.4 with an `overrides` entry in `vcpkg.json`.

## Consequences

- One Lua state per plugin in the real plugin system, so the memory cap is really per plugin.
- The plugin API docs must say that reading `os`, `io`, `debug` etc. raises an error (so
  `if os then` doesn't work), that `load` accepts text only, and that metatables can't have `__gc`.
- Every API table must be published through the read-only proxy, including nested tables (the
  spike's proxy is one level deep). Every userdata metatable must be locked.
- **Rules for sol2 code in the plugin system:**
  - Bind data members with `sol::property` and lambdas, never `&Type::member`: sol2 3.5.0's
    member-variable binding doesn't compile on Clang 18.
  - Lock every usertype's metatable through the safety core (`LuaGuard::publish`), as the spike does.
  - Cache a `sol::protected_function` per plugin entry point, instead of looking it up on every call.
  - Look functions up with `raw_get`, outside the call bracket (`begin_call`/`end_call`), as the
    spike does: sol2's registry work must never be refused by the memory cap.
  - Integral floats (`engine.roll(6.0)`) are rejected with safeties on. Numeric API parameters
    should accept them: take a `double` and check it is a whole number in range, through one
    shared helper. Don't turn off `SOL_SAFE_NUMERICS`, which would silently truncate `6.5`.
  - Keep `SOL_ALL_SAFETIES_ON=1`.
- sol2 is now a core dependency of the plugin module, not only a spike library: move it from the
  `spikes` feature to `dependencies` in `vcpkg.json` (and `docs/dependencies.md`) when the plugin
  epic starts.
- **Follow-up work for the plugin epic:**
  - Arm the time limit from a **watchdog** instead of a permanent count hook: run with no hook and
    have a timer call `lua_sethook(L, hook, LUA_MASKCOUNT, 1)` at the deadline (the technique
    `lua.c` uses for Ctrl-C). Removes the 2.4× cost; the depth limit then relies on Lua's own stack
    limit plus the memory cap.
  - Replace the pattern estimate with a **step counter inside Lua's matcher** (a small patch to
    `lstrlib.c` as a vcpkg overlay port), which stops any pattern after N steps with no false
    positives.
  - Guard `table.sort` (refuse large tables without a comparator, or always sort through a Lua
    comparator so the hook can fire).
  - A pattern budget derived from the handler's time budget.
  - Auto-disable a plugin after repeated failures (§4.6.3), not part of this spike.