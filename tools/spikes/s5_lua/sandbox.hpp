// Spike S5: the interface both Lua sandboxes implement.
// The hostile test runner and the benchmarks only talk to ISandbox, so the raw C API
// version and the sol2 version are measured by exactly the same code.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace arcane::spike::s5 {

namespace api {
struct Fixture;
}

// Limits from design doc section 4.6.3. One set per Lua state.
struct SandboxLimits {
    std::size_t memory_bytes = 64u * 1024u * 1024u;  // allocator refuses past this
    std::uint32_t time_budget_ms = 50;               // per call; 0 = no time limit (benchmarks only)
    int max_call_depth = 200;                        // Lua call frames; 0 = Lua's own limit only
    std::size_t max_string_bytes = 4u * 1024u * 1024u;  // string.rep, load() source size
    std::uint32_t hook_instructions = 1000;          // the time check runs every N VM instructions
    double pattern_budget = 1e8;  // worst-case backtracking steps a pattern call may cost
};

enum class RunStatus { Ok, Timeout, OutOfMemory, ScriptError, Denied };

inline std::string_view to_string(RunStatus s) {
    switch (s) {
        case RunStatus::Ok: return "ok";
        case RunStatus::Timeout: return "timeout";
        case RunStatus::OutOfMemory: return "oom";
        case RunStatus::ScriptError: return "error";
        case RunStatus::Denied: return "denied";
    }
    return "?";
}

struct RunResult {
    RunStatus status = RunStatus::Ok;
    std::string message;  // the error text, if any
    double elapsed_ms = 0.0;

    bool ok() const { return status == RunStatus::Ok; }
};

class ISandbox {
public:
    virtual ~ISandbox() = default;

    virtual std::string_view name() const = 0;  // "raw" or "sol2"

    // Creates a fresh, isolated Lua state with the whitelisted libraries and the fake API.
    // Calling it again throws the old state away.
    virtual void create(const SandboxLimits& limits) = 0;

    // Loads a plugin's source text into its own environment and runs its main chunk
    // (under the limits). A plugin of the same name is replaced.
    virtual RunResult load(std::string_view plugin, std::string_view source) = 0;

    // Calls a global function the plugin defined, with the limits enforced for this call.
    // Always protected: a failure here never crashes the host.
    // (The plan's interface had no plugin argument; one state can hold several plugins,
    // so the call has to say which one.)
    virtual RunResult call(std::string_view plugin, std::string_view function) = 0;

    // Drops the plugin's environment and runs a full garbage collection.
    virtual void unload(std::string_view plugin) = 0;

    // Bytes currently allocated by this Lua state (the allocator's own counter).
    virtual std::size_t memory_in_use() const = 0;

    // The fake game objects this sandbox exposes, so tests can check what plugins did.
    virtual api::Fixture& fixture() = 0;
};

std::unique_ptr<ISandbox> make_raw_sandbox();
#if defined(ARCANE_S5_HAVE_SOL2)
std::unique_ptr<ISandbox> make_sol_sandbox();
#endif

}  // namespace arcane::spike::s5
