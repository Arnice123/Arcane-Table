// Spike S5: the safety core shared by both sandboxes.
//
// Every limit is enforced here, on the plain lua_State, through the Lua C API:
// the allocator (memory cap), the count hook (time budget, call depth), the library
// whitelist, the read-only proxies, the string and pattern guards, and text-only load.
// The raw and sol2 sandboxes only add their API bindings and their call path on top,
// so both are protected by identical code. That is the point of the comparison:
// sol2 is a convenience layer, not a different security model.
//
// RULE FOR EVERY lua_CFunction IN THIS SPIKE: Lua is built as C, so errors are
// longjmp. A function that can raise a Lua error (luaL_check*, luaL_error, lua_call,
// any allocation) must not have a C++ object with a destructor alive at that point.
#pragma once

#include <lua.hpp>

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

#include "sandbox.hpp"

namespace arcane::spike::s5 {

namespace api {
struct Fixture;
}

class LuaGuard {
public:
    using Clock = std::chrono::steady_clock;

    // Creates the state, opens the whitelisted libraries and installs every guard.
    // Throws std::runtime_error if Lua can't be set up.
    LuaGuard(const SandboxLimits& limits, api::Fixture& fixture);
    ~LuaGuard();

    LuaGuard(const LuaGuard&) = delete;
    LuaGuard& operator=(const LuaGuard&) = delete;

    lua_State* state() const { return L_; }
    const SandboxLimits& limits() const { return limits_; }
    api::Fixture& fixture() const { return fixture_; }
    std::size_t memory_in_use() const { return used_; }

    // Pops the value on top of the stack and makes it visible to every plugin loaded
    // afterwards under `name`. Tables are wrapped in a read-only proxy; a userdata's
    // metatable is locked so getmetatable() can't reach it.
    void publish(const char* name);

    // Compiles the source (text only) into a fresh environment and runs its main chunk
    // under the limits. Shared by both sandboxes: loading is not what the spike compares.
    RunResult load_plugin(std::string_view plugin, std::string_view source);

    // Removes the plugin's environment and runs a full GC (protected).
    void unload(std::string_view plugin);

    // Pushes the plugin's environment table, or nil. Raw lookups only, no metamethods.
    void push_env(std::string_view plugin);

    // A call is bracketed like this:
    //   t0 = begin_call();  ...lua_pcall or sol::protected_function...;  end_call();
    //   result = finish_call(t0, status, message);
    // begin_call arms the deadline and turns the memory cap on; end_call turns both off
    // again, so host-side work (sol2 references, reading the error) can never be refused
    // memory outside a protected call, which would abort the process.
    Clock::time_point begin_call();
    void end_call();
    RunResult finish_call(Clock::time_point t0, int lua_status, std::string message);

    // Pops the error value and returns it as text, without metamethods or allocation.
    static std::string take_error(lua_State* L);

    // Runs fn(L) with ctx as its only argument inside lua_pcall. Returns the Lua status
    // and leaves the error value (if any) on the stack.
    int protect(lua_CFunction fn, void* ctx);

    // The guard that owns L (works from any coroutine: it's the allocator's userdata).
    static LuaGuard& from(lua_State* L);

    // Worst-case step estimate for a Lua pattern on a subject of n bytes. 0 = no
    // backtracking quantifiers. Exposed so tests can check the heuristic directly.
    static double pattern_cost(std::string_view pattern, std::size_t n, bool can_anchor);

private:
    static void* allocate(void* ud, void* ptr, std::size_t osize, std::size_t nsize);
    static void hook(lua_State* L, lua_Debug* ar);
    static int setup(lua_State* L);

    lua_State* L_ = nullptr;
    SandboxLimits limits_;
    api::Fixture& fixture_;

    std::size_t used_ = 0;
    bool in_call_ = false;
    bool timed_out_ = false;       // sticky for the rest of the call
    bool memory_refused_ = false;  // sticky for the rest of the call
    Clock::time_point deadline_{};

    friend struct GuardAccess;
};

}  // namespace arcane::spike::s5
