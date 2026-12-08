# ADR 0003: Dependency manager and where Qt comes from

- **Status:** Accepted
- **Date:** 2026-11-25
- **Story:** ARCH-06, spike S10
- **Decision log:** D-01

## Context

Until now every library was installed by hand on the developer's machine. That fails for a second
contributor and for CI, where every run starts on a blank machine. The project needs a file that
says which libraries, at which versions, are needed, and a tool that fetches and builds them for
anyone, on every compiler the team uses (MinGW 64-bit, MSVC, GCC).

Qt is a special case: it is large, and building it from source is slow. Design doc §10.2 already
says Qt comes from the official installer locally and from aqtinstall in CI.

## Options

1. **vcpkg, manifest mode, for everything except Qt.** (The design doc's lean.)
2. **vcpkg for everything, Qt included.**
3. **Conan.** Not trialled; see "Options not evaluated".

### Options not evaluated

Conan was not trialled in this spike. It is a mature, capable tool. The decision below rests on
vcpkg meeting the requirements and on the design doc already leaning to it (D-01), not on a
comparison. Revisit only if vcpkg fails a requirement.

## Method

- `vcpkg.json` at the repo root, `builtin-baseline` = `bbce5bf199a8c7d91822219515cb6c937ad98e39`.
  Core dependencies: `sqlite3`, `lua`, `catch2`. A `spikes` feature: `sol2`, `protobuf`,
  `flatbuffers`, `benchmark`.
- CMake presets set the vcpkg toolchain file (applied before `project()`) and a triplet per
  compiler: `x64-linux`, `x64-mingw-dynamic` (target and host), `x64-windows`. The existing
  presets (`dev-debug`, `dev-asan`, `release`, `spikes-release`, `dev-fuzz`, `ci-*`) were kept and
  now go through vcpkg; MinGW presets (`dev-mingw-*`, `ci-windows-mingw`) were added.
- `cmake/ArcaneDeps.cmake` is the only place that calls `find_package` for third-party
  libraries; everything else links `Arcane::*` targets.
- `tools/spikes/s10_deps/deps_smoke` prints each library's version and runs a trivial call;
  ctest runs it on every CI job.
- GitHub Actions: Ubuntu 24.04 GCC, Windows MinGW (Qt's own MinGW), Windows MSVC (optional).
  vcpkg is checked out (shallow) at the baseline commit. Qt via `jurplel/install-qt-action`
  (aqtinstall). CI builds Debug with warnings as errors, spikes included, and runs Qt tests with
  `QT_QPA_PLATFORM=offscreen` because the runners have no display.
- Binary cache: vcpkg `files` provider in a folder, saved and restored with `actions/cache`.
  (vcpkg's GitHub Actions cache backend `x-gha` has been removed from vcpkg, so it was not an option.)
- Cold run = all `vcpkg-*` caches deleted first. Warm run = immediate re-run with no changes.

### Tested versions

| Tool | Local (Windows) | CI |
|---|---|---|
| vcpkg tool | ________ (`vcpkg version`) | same baseline |
| CMake | ________ (`cmake --version`) | runner image default |
| Qt | 6.11.2, `mingw_64` kit, official installer | 6.11.2 via aqtinstall (pinned commit, see problem 6) |
| Compiler | MinGW-w64 GCC 13.1.0 (`C:\Qt\Tools\mingw1310_64`) | GCC ____ (Ubuntu 24.04), MinGW ____, MSVC ____ |

Library versions resolved by the baseline are listed in `docs/dependencies.md`.

## Results

### Local (Windows ____, MinGW 64-bit)

| Measure | Value |
|---|---|
| vcpkg first install, `dev-mingw-spikes` (all core + spike libraries, Debug and Release) | **31 min** |
| vcpkg re-install with everything already built | under 1 s |
| `deps_smoke` (C2, C3) | Passed: SQLite, Lua, Protobuf, FlatBuffers and sol2 all link and run |
| Full test suite after the change | 13/13 pass (after the Qt DLL fix below) |
| Clean machine to green build (newcomer target: 30 min) | Not measured end to end. The vcpkg step alone (31 min) is already over the target on this machine. |
| Machine | CPU ________, cores ____, RAM ____ |

The repository was inside a OneDrive-synced folder during this measurement, which can slow builds.
The 31 minutes should be treated as an upper bound until re-measured outside OneDrive.

### CI (from each job's run summary)

| Job | Cold total | Warm total | vcpkg install, cold | vcpkg install, warm | Qt provisioning | Cache size |
|---|---|---|---|---|---|---|
| linux-gcc | not recorded¹ | 1 min 44 s | ~12 min | 9 s² | 64 s | 180 MB |
| windows-mingw | not recorded¹ | 2 min 20 s | ~20 min | 15 s² | 70 s | 119 MB |
| windows-msvc | not recorded¹ | 2 min 10 s | ~16 min | 24 s² | 61 s | 183 MB |

Warm numbers are from run 47993168018 (re-run with no changes, exact cache hit on all three jobs).
"Warm total" is the job time up to the timing step, so it leaves out checkout set-up and the
post-job steps. Warm build times: 24 s (Linux), 40 s (MinGW), 25 s (MSVC).

¹ The cold runs were the first runs of the workflow, which failed later in the job for unrelated
reasons (Qt install, test PATH, warnings), so there is no clean cold job total. The cold vcpkg
times come from those runs' logs. In every job, Protobuf (with Abseil) took most of the time:
8.3 min of 12 on Linux, 14 of 20 on MinGW, 12 of 16 on MSVC.

² Configure step including the vcpkg install. With an exact cache hit, vcpkg only restores the
packages from the cache.

GitHub's cache storage limit per repository: 10 GB (oldest entries are evicted when it is full).
Total of our caches: 3.23 GB. This includes the Qt caches and older entries from the first runs.

### Qt through vcpkg (checkpoint C7, optional)

| Measure | Value |
|---|---|
| Ports requested | `qtbase` |
| Result | finished in ___ min / stopped at 45 min / not run |

### Problems found while setting up (newcomer issues)

1. **A 32-bit MinGW was first on PATH.** `C:\mingw32\bin` (GCC `i686-w64-mingw32`, plus its own
   CMake and Ninja) was in the system `Path`, ahead of Qt's 64-bit MinGW in the user `Path`.
   vcpkg's SQLite build failed with it. Fixed by removing `C:\mingw32\bin` from the system `Path`.
   This may also explain the earlier `SetThreadDescription` error.
2. **`QT_ROOT_DIR` pointed at a folder that didn't exist** (`6.11.0` instead of the installed
   `6.11.2`). CMake reported "Could not find Qt6Config.cmake". The failed configure cached the bad
   path, so a `--fresh` configure was needed after fixing the variable.
3. **`ui.smoke` failed with `0xc0000135` (DLL not found)** for `Qt6Core.dll` and `Qt6Widgets.dll`
   when run from a plain terminal. Fixed by giving the test
   `PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>` through `ENVIRONMENT_MODIFICATION`.
4. **Root `CMakeLists.txt` must include `ArcaneDeps` before `add_subdirectory(tools/spikes)`**,
   otherwise configure fails with "Unknown CMake command arcane_find_spike_dependencies".
5. **Command Prompt vs PowerShell** syntax (`%VAR%` vs `$env:VAR`) and `setx` only affecting new
   windows caused confusion when checking environment variables.

### Problems found in CI

6. **aqtinstall 3.3.0 cannot install Qt 6.11 on Windows** ("Failed to locate XML data"): Qt split
   its repository folders per compiler. Fixed by pinning aqtinstall to the commit that adds support
   (`aqtsource` in `ci.yml`). Remove the pin once an aqtinstall release includes it.
7. **`msvc-dev-cmd` overwrites `VCPKG_ROOT`** with Visual Studio's bundled vcpkg. The workflow keeps
   its own checkout path in `ARCANE_VCPKG_ROOT` and sets `VCPKG_ROOT` again after that step.
8. **Git Bash's MinGW runtime DLLs shadowed Qt's** on the Windows MinGW job, so tests failed with
   `0xc0000139`. The test step puts Qt's MinGW `bin` folder first on PATH.
9. **Warnings as errors differ per compiler.** MSVC reported warnings that GCC does not
   (C4101, C4127, C4267). The warning policy now turns off unused-variable/parameter warnings
   everywhere and MSVC's narrowing-conversion warnings (C4267, C4244), so all three compilers
   follow the same rules.
10. **An empty cache was saved** once, which would have blocked the real one under the same key.
    The cache is now only saved when configure actually ran, and the key was bumped to `v2`.

## Analysis

- **Warm CI is fast enough for every PR.** Each job finishes in about 2 minutes. vcpkg adds only
  9–24 s; the largest warm cost is Qt provisioning (about 1 min per job), not vcpkg.
- **Cold CI is acceptable because it is rare.** 12–20 min of vcpkg install happens only after a
  baseline bump or a `vcpkg.json` change, and each such PR pays it once.
- **Caches fit.** The vcpkg caches are 119–183 MB per job, and all caches together are 3.23 GB of
  the 10 GB limit.
- **The local first install (31 min) misses the 30-minute newcomer target.** It is a one-time cost,
  mostly Protobuf and Abseil from the spike feature, which the default (non-spikes) presets do not
  install. If it becomes a problem: a release-only triplet (skips Debug libraries), or a shared
  read-only binary cache for contributors.

vcpkg met every functional requirement on Windows MinGW: one manifest, pinned versions, the same
compiler as Qt, and no hand-installed libraries. Every problem found locally was machine setup
(PATH, environment variables), not vcpkg. The main cost is the first install time, driven mostly by
Protobuf and its Abseil dependency, which only the spikes need for now.

## Decision

1. **Dependency manager:** vcpkg in manifest mode, with a pinned `builtin-baseline`.
2. **Qt:** not from vcpkg. The official installer locally, aqtinstall in CI. Qt's MinGW is used for
   the MinGW triplet so Qt and the vcpkg libraries share a compiler.

## Consequences

- Every new library is added to `vcpkg.json` **and** `docs/dependencies.md` in the same PR,
  and found only in `cmake/ArcaneDeps.cmake`.
- **Contributor setup** (documented in `tools/spikes/s10_deps/README.md`):
  - `VCPKG_ROOT` → a vcpkg checkout outside the repo.
  - `QT_ROOT_DIR` → the Qt kit folder that contains `lib\cmake\Qt6\Qt6Config.cmake`
    (for example `C:\Qt\6.11.2\mingw_64`).
  - Qt's MinGW (`C:\Qt\Tools\mingw1310_64\bin`) and Ninja first on PATH; no other MinGW ahead of
    them in the system `Path`. Check with `gcc -dumpmachine` → `x86_64-w64-mingw32`.
  - Keep the repo outside OneDrive.
- **Tests that use Qt on Windows** need Qt's `bin` folder on their PATH through
  `ENVIRONMENT_MODIFICATION`, as `ui.smoke` now does.
- **Missing packages:** if a library is not in the vcpkg catalog, first choice is an overlay port
  in `ports/` in this repo (`VCPKG_OVERLAY_PORTS`); vendoring the source under `third_party/` is the
  fallback for tiny header-only code.
- **Baseline updates:** `____` (owner) bumps the baseline `____` (e.g. once per milestone), in its
  own PR, with `docs/dependencies.md` updated and a cold CI run recorded.
- **Lua 5.5:** the baseline gives Lua 5.5.1. vcpkg patches sol2 for 5.5; ADR 0004 (S5) must
  confirm it, or pin Lua 5.4 with an `overrides` entry.
- **Test framework:** Catch2 is in the manifest provisionally. TESTCI-01 decides; this ADR does not.
- Any MinGW upgrade in Qt means a new `tools_mingw*` name in CI and a cold cache.