// Spike S5: call overhead, property access, hook cost and startup, raw vs sol2.
// Run a Release build by hand (not in CI: CI timings are too noisy):
//   s5_bench --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
// Benchmarks are named <what>/<impl>, e.g. lua_calls_host/sol2.
#include <benchmark/benchmark.h>

#include <memory>
#include <string>

#include "api_fixture.hpp"
#include "sandbox.hpp"

using namespace arcane::spike::s5;

namespace {

using Factory = std::unique_ptr<ISandbox> (*)();

constexpr int kLoop = 100000;  // iterations inside each Lua loop benchmark

constexpr char kBenchPlugin[] = R"lua(
local N = 100000
function noop() end
function lua_calls_host()
  for i = 1, N do engine.noop() end
end
function roll_dice()
  for i = 1, N do engine.roll(6) end
end
function property_access()
  for i = 1, N do token.hp = token.hp + 1 end
  token.hp = 10
end
function pure_loop()
  local x = 0
  for i = 1, N * 10 do x = x + i end
  return x
end
)lua";

// The limits for benchmarks: a time budget far above any benchmark's run time, so the
// hook still runs (that's part of the real cost) but never fires.
SandboxLimits bench_limits(std::uint32_t hook_instructions) {
    SandboxLimits limits;
    limits.time_budget_ms = hook_instructions == 0 ? 0 : 60000;  // 0 = no hook at all
    limits.hook_instructions = hook_instructions == 0 ? 1000 : hook_instructions;
    return limits;
}

std::unique_ptr<ISandbox> ready(Factory make, benchmark::State& state, std::uint32_t hook = 1000) {
    auto sb = make();
    sb->create(bench_limits(hook));
    const RunResult r = sb->load("bench", kBenchPlugin);
    if (!r.ok()) state.SkipWithError(("load failed: " + r.message).c_str());
    return sb;
}

void run_or_skip(ISandbox& sb, benchmark::State& state, const char* fn) {
    const RunResult r = sb.call("bench", fn);
    if (!r.ok()) state.SkipWithError((std::string(fn) + " failed: " + r.message).c_str());
}

// Per Lua-loop iteration, in nanoseconds.
void per_item(benchmark::State& state, double items_per_call) {
    // kIsRate divides by the run time, kInvert flips it: time per item. Dividing the
    // item count by 1e9 first turns seconds into nanoseconds.
    const double items = static_cast<double>(state.iterations()) * items_per_call;
    state.counters["ns_per_op"] =
        benchmark::Counter(items / 1e9, benchmark::Counter::kIsRate | benchmark::Counter::kInvert);
}

// C++ calls a Lua function: what every rule hook and UI callback pays.
void host_calls_lua(benchmark::State& state, Factory make) {
    auto sb = ready(make, state);
    for (auto _ : state) run_or_skip(*sb, state, "noop");
}

// Lua calls a bound C++ function: what every API call from a plugin pays.
void lua_calls_host(benchmark::State& state, Factory make) {
    auto sb = ready(make, state);
    for (auto _ : state) run_or_skip(*sb, state, "lua_calls_host");
    per_item(state, kLoop);
}

// Same, through a function that does real work (RNG + argument check).
void roll_dice(benchmark::State& state, Factory make) {
    auto sb = ready(make, state);
    for (auto _ : state) run_or_skip(*sb, state, "roll_dice");
    per_item(state, kLoop);
}

// Read and write token.hp: one get and one set per Lua iteration.
void property_access(benchmark::State& state, Factory make) {
    auto sb = ready(make, state);
    for (auto _ : state) run_or_skip(*sb, state, "property_access");
    per_item(state, kLoop);
}

// What enforcing the time limit costs. Arg = hook interval in instructions, 0 = no hook.
void hook_cost(benchmark::State& state, Factory make) {
    auto sb = ready(make, state, static_cast<std::uint32_t>(state.range(0)));
    for (auto _ : state) run_or_skip(*sb, state, "pure_loop");
    per_item(state, kLoop * 10.0);
}

// A 200-line plugin: tables, closures and a few API calls in the main chunk.
std::string make_200_line_plugin() {
    std::string src = "local M = {}\n";
    for (int i = 0; i < 196; ++i) {
        src += "M.f" + std::to_string(i) + " = function(a) return a * " + std::to_string(i) +
               " + engine.version end\n";
    }
    src += "M.state = { hp = token.hp, name = token.name }\n";
    src += "function on_turn() return M.f1(2) end\n";
    src += "return M\n";
    return src;
}

// Per-plugin startup cost: a new state, the API bound, a 200-line plugin loaded.
void create_and_load(benchmark::State& state, Factory make) {
    const std::string plugin = make_200_line_plugin();
    std::size_t bytes = 0;
    for (auto _ : state) {
        auto sb = make();
        sb->create(bench_limits(1000));
        const RunResult r = sb->load("p", plugin);
        if (!r.ok()) state.SkipWithError(("load failed: " + r.message).c_str());
        bytes = sb->memory_in_use();
    }
    state.counters["lua_KB"] = static_cast<double>(bytes) / 1024.0;
}

// Baseline memory of an empty sandbox (state + libraries + API, no plugin).
void empty_state(benchmark::State& state, Factory make) {
    std::size_t bytes = 0;
    for (auto _ : state) {
        auto sb = make();
        sb->create(bench_limits(1000));
        bytes = sb->memory_in_use();
    }
    state.counters["lua_KB"] = static_cast<double>(bytes) / 1024.0;
}

void register_all(const std::string& impl, Factory make) {
    benchmark::RegisterBenchmark("host_calls_lua/" + impl, host_calls_lua, make);
    benchmark::RegisterBenchmark("lua_calls_host/" + impl, lua_calls_host, make)->Unit(benchmark::kMillisecond);
    benchmark::RegisterBenchmark("roll_dice/" + impl, roll_dice, make)->Unit(benchmark::kMillisecond);
    benchmark::RegisterBenchmark("property_access/" + impl, property_access, make)->Unit(benchmark::kMillisecond);
    benchmark::RegisterBenchmark("hook_cost/" + impl, hook_cost, make)
        ->Arg(0)
        ->Arg(100)
        ->Arg(1000)
        ->Arg(10000)
        ->Unit(benchmark::kMillisecond);
    benchmark::RegisterBenchmark("empty_state/" + impl, empty_state, make)->Unit(benchmark::kMicrosecond);
    benchmark::RegisterBenchmark("create_and_load/" + impl, create_and_load, make)->Unit(benchmark::kMicrosecond);
}

}  // namespace

int main(int argc, char** argv) {
    register_all("raw", &make_raw_sandbox);
#if defined(ARCANE_S5_HAVE_SOL2)
    register_all("sol2", &make_sol_sandbox);
#endif
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
