// Spike S5: runs one hostile plugin against one sandbox implementation.
//
//   s5_hostile <raw|sol2> <attack.lua> <victim.lua>
//
// 1. Reads the expected outcome from the attack's first line: "-- expect: <outcome>",
//    one of ok, timeout, oom, denied, error.
// 2. Creates a fresh sandbox, loads the attack, calls its run() (if loading succeeded).
// 3. Compares the TYPED result with the expectation. A crash or the wrong status fails;
//    "it didn't crash" is not a pass.
// 4. Unloads the attack and loads + runs the victim plugin in the same state. It must
//    succeed: the host survived and nothing leaked into shared state.
//
// CMake registers one ctest per (implementation, script), e.g. s5.hostile.raw.infinite_loop.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "api_fixture.hpp"
#include "sandbox.hpp"

using namespace arcane::spike::s5;

namespace {

std::optional<std::string> read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::optional<RunStatus> parse_expect(const std::string& source) {
    const std::string_view prefix = "-- expect: ";
    if (source.compare(0, prefix.size(), prefix) != 0) return std::nullopt;
    const std::size_t end = source.find_first_of("\r\n", prefix.size());
    const std::string word = source.substr(prefix.size(), end - prefix.size());
    for (RunStatus s : {RunStatus::Ok, RunStatus::Timeout, RunStatus::OutOfMemory, RunStatus::ScriptError,
                        RunStatus::Denied}) {
        if (word == to_string(s)) return s;
    }
    return std::nullopt;
}

// An optional second line "-- known-limitation: <why>" marks a script that documents
// something the sandbox can't stop in time. Its timeout may be reported late.
std::optional<std::string> parse_known_limitation(const std::string& source) {
    const std::size_t line2 = source.find('\n');
    if (line2 == std::string::npos) return std::nullopt;
    const std::string_view prefix = "-- known-limitation: ";
    if (source.compare(line2 + 1, prefix.size(), prefix) != 0) return std::nullopt;
    const std::size_t start = line2 + 1 + prefix.size();
    const std::size_t end = source.find_first_of("\r\n", start);
    return source.substr(start, end - start);
}

std::unique_ptr<ISandbox> make(std::string_view impl) {
    if (impl == "raw") return make_raw_sandbox();
#if defined(ARCANE_S5_HAVE_SOL2)
    if (impl == "sol2") return make_sol_sandbox();
#endif
    return nullptr;
}

std::string script_name(std::string_view path) {
    const std::size_t slash = path.find_last_of("/\\");
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

// The limits every hostile script runs under: the design doc's "rules" budget.
SandboxLimits hostile_limits() {
    SandboxLimits limits;
    limits.memory_bytes = 64u * 1024u * 1024u;
    limits.time_budget_ms = 250;
    return limits;
}

// How late a timeout may be reported (CI machines are slow and noisy).
constexpr double kTimeoutSlackMs = 500.0;

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: s5_hostile <raw|sol2> <attack.lua> <victim.lua>\n");
        return 2;
    }
    const std::string_view impl = argv[1];
    const std::string name = script_name(argv[2]);
    const auto attack = read_file(argv[2]);
    const auto victim = read_file(argv[3]);
    if (!attack || !victim) {
        std::fprintf(stderr, "cannot read %s or %s\n", argv[2], argv[3]);
        return 2;
    }
    const auto expected = parse_expect(*attack);
    if (!expected) {
        std::fprintf(stderr, "%s: first line must be '-- expect: ok|timeout|oom|denied|error'\n", name.c_str());
        return 2;
    }

    const auto known_limitation = parse_known_limitation(*attack);

    auto sandbox = make(impl);
    if (!sandbox) {
        std::fprintf(stderr, "unknown or unavailable implementation: %.*s\n", static_cast<int>(impl.size()),
                     impl.data());
        return 2;
    }

    const SandboxLimits limits = hostile_limits();
    sandbox->create(limits);
    const std::size_t baseline_memory = sandbox->memory_in_use();

    // The attack.
    RunResult result = sandbox->load("attacker", *attack);
    const char* phase = "load";
    if (result.ok()) {
        result = sandbox->call("attacker", "run");
        phase = "run";
    }
    const std::size_t peak_memory = sandbox->memory_in_use();

    bool pass = result.status == *expected;
    std::printf("[%s] %s %s: %s during %s after %.1f ms (expected %s)\n", pass ? "PASS" : "FAIL",
                std::string(impl).c_str(), name.c_str(), std::string(to_string(result.status)).c_str(), phase,
                result.elapsed_ms, std::string(to_string(*expected)).c_str());
    if (!result.message.empty()) std::printf("       message: %s\n", result.message.c_str());

    if (result.status == RunStatus::Timeout && result.elapsed_ms > limits.time_budget_ms + kTimeoutSlackMs) {
        if (known_limitation) {
            std::printf("[KNOWN LIMITATION] timeout reported %.1f ms after the %u ms budget: %s\n",
                        result.elapsed_ms - limits.time_budget_ms, limits.time_budget_ms,
                        known_limitation->c_str());
        } else {
            std::printf("[FAIL] timeout was reported %.1f ms after the %u ms budget\n",
                        result.elapsed_ms - limits.time_budget_ms, limits.time_budget_ms);
            pass = false;
        }
    }

    // The host is still alive, and the next plugin is unaffected.
    sandbox->unload("attacker");
    const std::size_t after_unload = sandbox->memory_in_use();
    RunResult v = sandbox->load("victim", *victim);
    if (v.ok()) v = sandbox->call("victim", "run");
    std::printf("[%s] %s %s: victim plugin afterwards: %s%s%s\n", v.ok() ? "PASS" : "FAIL",
                std::string(impl).c_str(), name.c_str(), std::string(to_string(v.status)).c_str(),
                v.message.empty() ? "" : " - ", v.message.c_str());
    pass = pass && v.ok();

    // std::to_string, not %zu: older MinGW runtimes warn about %zu under -Wformat.
    std::printf("       memory: baseline %s KB, after attack %s KB, after unload %s KB\n",
                std::to_string(baseline_memory / 1024).c_str(), std::to_string(peak_memory / 1024).c_str(),
                std::to_string(after_unload / 1024).c_str());
    return pass ? 0 : 1;
}
