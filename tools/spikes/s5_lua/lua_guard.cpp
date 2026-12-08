// Spike S5: the safety core. See lua_guard.hpp for the overview and the longjmp rule.
#include "lua_guard.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <stdexcept>

#include "api_fixture.hpp"

namespace arcane::spike::s5 {

namespace {

// Registry keys.
constexpr const char* kTemplate = "arcane.s5.template";  // what every new plugin env starts with
constexpr const char* kEnvs = "arcane.s5.envs";          // plugin name -> env table
constexpr const char* kEnvMeta = "arcane.s5.envmeta";    // metatable shared by all envs
constexpr const char* kForbidden = "arcane.s5.forbidden";  // names that raise [denied]

// Names a plugin can never reach. Reading one raises a [denied] error (instead of
// returning nil) so the hostile suite gets a typed result, not "attempt to index nil".
constexpr const char* kForbiddenNames[] = {
    "os",       "io",      "debug",   "package",    "require",  "dofile",
    "loadfile", "collectgarbage",     "rawset",     "warn",     "module",
    "setfenv",  "getfenv", "loadstring",            "newproxy", "jit",      "ffi",
};

// Base functions copied as they are. pcall, xpcall, setmetatable, load and print are
// replaced by guarded versions below; everything else in the base library is left out.
constexpr const char* kBaseWhitelist[] = {
    "assert", "error",    "ipairs",   "next",     "pairs",  "rawequal", "rawget",
    "rawlen", "select",   "getmetatable",         "tonumber", "tostring", "type", "_VERSION",
};

// pcall, xpcall, coroutine.resume and coroutine.close catch errors. Without these
// wrappers a plugin could catch the timeout or out-of-memory error and keep running.
// After the inner call returns, fatal() says whether a limit was hit during it; if so
// the error is raised again. Written in Lua so the wrappers stay yieldable.
constexpr char kWrappersSource[] = R"lua(
local raw_pcall, raw_xpcall, raw_resume, raw_close, fatal = ...
local error = error
local function pass(...)
  local why = fatal()
  if why then error(why, 0) end
  return ...
end
return
  function(...) return pass(raw_pcall(...)) end,
  function(...) return pass(raw_xpcall(...)) end,
  function(...) return pass(raw_resume(...)) end,
  function(...) return pass(raw_close(...)) end
)lua";

int deny(lua_State* L, const char* what) { return luaL_error(L, "[denied] %s", what); }

struct LoadCtx {
    LuaGuard* guard;
    std::string_view plugin;
    std::string_view source;
};

struct NameCtx {
    LuaGuard* guard;
    std::string_view plugin;
};

}  // namespace

// Static C functions that need the guard's private state.
struct GuardAccess {
    // ---- read-only proxies ---------------------------------------------------------

    static int proxy_newindex(lua_State* L) {
        const char* key = lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : "(non-string key)";
        return luaL_error(L, "[denied] cannot change '%s': shared tables are read-only", key);
    }

    static int proxy_next(lua_State* L) {
        lua_settop(L, 2);
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_pushvalue(L, 2);
        if (lua_next(L, -2) != 0) return 2;
        lua_pushnil(L);
        return 1;
    }

    // pairs(proxy) iterates the real table without ever handing it to the plugin.
    static int proxy_pairs(lua_State* L) {
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_pushcclosure(L, &proxy_next, 1);
        lua_pushvalue(L, 1);
        lua_pushnil(L);
        return 3;
    }

    static int proxy_len(lua_State* L) {
        lua_pushinteger(L, static_cast<lua_Integer>(lua_rawlen(L, lua_upvalueindex(1))));
        return 1;
    }

    // Replaces the table at idx with an empty proxy whose metatable reads through to it.
    // Note: only one level deep. A nested table inside a published table would be
    // reachable and writable; the fake API has none, the real API must proxy them too.
    static void make_readonly(lua_State* L, int idx) {
        idx = lua_absindex(L, idx);
        lua_newtable(L);  // proxy
        lua_newtable(L);  // its metatable
        lua_pushvalue(L, idx);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, &proxy_newindex);
        lua_setfield(L, -2, "__newindex");
        lua_pushvalue(L, idx);
        lua_pushcclosure(L, &proxy_pairs, 1);
        lua_setfield(L, -2, "__pairs");
        lua_pushvalue(L, idx);
        lua_pushcclosure(L, &proxy_len, 1);
        lua_setfield(L, -2, "__len");
        lua_pushliteral(L, "locked");
        lua_setfield(L, -2, "__metatable");
        lua_setmetatable(L, -2);
        lua_replace(L, idx);
    }

    // ---- plugin environment ----------------------------------------------------------

    // __index of every plugin env: forbidden names raise, anything else is just nil.
    static int env_index(lua_State* L) {
        if (lua_type(L, 2) == LUA_TSTRING) {
            lua_getfield(L, LUA_REGISTRYINDEX, kForbidden);
            lua_pushvalue(L, 2);
            if (lua_rawget(L, -2) != LUA_TNIL) {
                return luaL_error(L, "[denied] '%s' is not available to plugins", lua_tostring(L, 2));
            }
        }
        lua_pushnil(L);
        return 1;
    }

    // Each plugin gets its own load(): text only, size-capped, and loaded code runs in
    // the plugin's own env by default (plain load would give it the real globals).
    // Upvalue 1: the plugin's env.
    static int plugin_load(lua_State* L) {
        LuaGuard& g = LuaGuard::from(L);
        if (lua_type(L, 1) != LUA_TSTRING) return deny(L, "load() only accepts source text");
        std::size_t len = 0;
        const char* src = lua_tolstring(L, 1, &len);
        if (len > g.limits_.max_string_bytes) return deny(L, "load(): source is too large");
        if (len > 0 && src[0] == LUA_SIGNATURE[0]) return deny(L, "load(): binary chunks are not allowed");
        const char* chunkname = luaL_optstring(L, 2, "=(load)");
        const char* mode = luaL_optstring(L, 3, "t");
        if (std::strchr(mode, 'b') != nullptr) return deny(L, "load(): only text chunks may be loaded");
        const bool has_env = lua_gettop(L) >= 4;  // like load(): an explicit nil counts

        if (luaL_loadbufferx(L, src, len, chunkname, "t") != LUA_OK) {
            luaL_pushfail(L);
            lua_insert(L, -2);
            return 2;  // nil, message
        }
        if (has_env) {
            lua_pushvalue(L, 4);
        } else {
            lua_pushvalue(L, lua_upvalueindex(1));
        }
        if (lua_setupvalue(L, -2, 1) == nullptr) lua_pop(L, 1);
        return 1;
    }

    // print() goes to the host log, prefixed with the plugin name. Upvalue 1: the name.
    static int plugin_print(lua_State* L) {
        const int n = lua_gettop(L);
        luaL_Buffer b;
        luaL_buffinit(L, &b);
        luaL_addchar(&b, '[');
        lua_pushvalue(L, lua_upvalueindex(1));
        luaL_addvalue(&b);
        luaL_addstring(&b, "] ");
        for (int i = 1; i <= n; ++i) {
            if (i > 1) luaL_addchar(&b, '\t');
            luaL_tolstring(L, i, nullptr);
            luaL_addvalue(&b);
        }
        luaL_pushresult(&b);
        std::size_t len = 0;
        const char* text = lua_tolstring(L, -1, &len);
        LuaGuard::from(L).fixture_.add_log(std::string_view(text, len));
        return 0;
    }

    // ---- guarded standard functions ----------------------------------------------------

    // setmetatable() without __gc: a finalizer runs at an unpredictable time (maybe
    // during another plugin's call, maybe in lua_close), and Lua turns errors raised in
    // it into warnings, so the time limit can't stop it. Upvalue 1: the original.
    // Lua only honours __gc if it is present when setmetatable() is called, so checking
    // here is enough.
    static int safe_setmetatable(lua_State* L) {
        if (lua_type(L, 2) == LUA_TTABLE) {
            lua_pushliteral(L, "__gc");
            if (lua_rawget(L, 2) != LUA_TNIL) return deny(L, "finalizers (__gc) are not allowed in plugins");
            lua_pop(L, 1);
        }
        // Calling the original C function directly, on this same stack frame, is fine
        // because it uses no upvalues of its own.
        return lua_tocfunction(L, lua_upvalueindex(1))(L);
    }

    // string.rep with a size check before anything is allocated. Upvalue 1: the original.
    static int safe_rep(lua_State* L) {
        std::size_t len = 0;
        std::size_t sep_len = 0;
        luaL_checklstring(L, 1, &len);
        const lua_Integer n = luaL_checkinteger(L, 2);
        luaL_optlstring(L, 3, "", &sep_len);
        if (n > 0) {
            const double total = static_cast<double>(len) * static_cast<double>(n) +
                                 static_cast<double>(sep_len) * static_cast<double>(n - 1);
            const double cap = static_cast<double>(LuaGuard::from(L).limits_.max_string_bytes);
            if (total > cap) {
                return luaL_error(L, "[denied] string.rep would build %f bytes (limit %f)",
                                  static_cast<lua_Number>(total), static_cast<lua_Number>(cap));
            }
        }
        return lua_tocfunction(L, lua_upvalueindex(1))(L);
    }

    // string.find / match / gmatch / gsub with a backtracking estimate first.
    // The count hook can't interrupt a C function, so a pattern that would run for
    // minutes has to be refused before it starts. Upvalue 1: the original,
    // upvalue 2: 0 find, 1 match, 2 gmatch, 3 gsub.
    static int safe_pattern(lua_State* L) {
        const lua_Integer kind = lua_tointeger(L, lua_upvalueindex(2));
        std::size_t subject_len = 0;
        std::size_t pattern_len = 0;
        luaL_checklstring(L, 1, &subject_len);
        const char* pattern = luaL_checklstring(L, 2, &pattern_len);
        const bool plain_find = kind == 0 && lua_toboolean(L, 4);
        if (!plain_find) {
            lua_Integer init = 1;
            if (kind != 3) init = luaL_optinteger(L, 3, 1);
            const auto slen = static_cast<lua_Integer>(subject_len);
            if (init < 0) init = slen + init + 1;
            if (init < 1) init = 1;
            const std::size_t n = init > slen ? 0 : static_cast<std::size_t>(slen - init + 1);
            const LuaGuard& g = LuaGuard::from(L);
            const double cost = LuaGuard::pattern_cost(std::string_view(pattern, pattern_len), n, kind != 2);
            if (cost > g.limits_.pattern_budget) {
                return luaL_error(L,
                                  "[denied] pattern is too expensive for a %I-byte subject "
                                  "(estimated %f steps, budget %f)",
                                  static_cast<lua_Integer>(n), static_cast<lua_Number>(cost),
                                  static_cast<lua_Number>(g.limits_.pattern_budget));
            }
        }
        return lua_tocfunction(L, lua_upvalueindex(1))(L);
    }

    // math.random backed by the engine's seeded RNG.
    static int math_random(lua_State* L) {
        api::Rng& rng = LuaGuard::from(L).fixture_.rng;
        const int n = lua_gettop(L);
        if (n == 0) {
            lua_pushnumber(L, static_cast<lua_Number>(rng.unit()));
            return 1;
        }
        lua_Integer lo = 1;
        lua_Integer hi = 0;
        if (n == 1) {
            hi = luaL_checkinteger(L, 1);
        } else {
            lo = luaL_checkinteger(L, 1);
            hi = luaL_checkinteger(L, 2);
        }
        luaL_argcheck(L, lo <= hi, n, "interval is empty");
        const std::uint64_t range = static_cast<std::uint64_t>(hi) - static_cast<std::uint64_t>(lo);
        const std::uint64_t r = range == UINT64_MAX ? rng.next() : rng.next() % (range + 1);
        lua_pushinteger(L, static_cast<lua_Integer>(static_cast<std::uint64_t>(lo) + r));
        return 1;
    }

    // Returns the reason a limit was hit during this call, or nil. Used by the wrappers.
    static int fatal(lua_State* L) {
        const LuaGuard& g = LuaGuard::from(L);
        if (g.timed_out_) {
            lua_pushliteral(L, "[timeout] time budget exceeded");
        } else if (g.memory_refused_) {
            lua_pushliteral(L, "not enough memory");
        } else {
            lua_pushnil(L);
        }
        return 1;
    }

    // ---- protected bodies run through LuaGuard::protect ----------------------------------

    // Builds a fresh env for the plugin whose name is at name_idx, and pushes it.
    static void push_new_env(lua_State* L, int name_idx) {
        lua_newtable(L);
        const int env = lua_gettop(L);
        lua_getfield(L, LUA_REGISTRYINDEX, kTemplate);
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            lua_pushvalue(L, -2);
            lua_insert(L, -2);
            lua_rawset(L, env);
        }
        lua_pop(L, 1);
        lua_pushvalue(L, env);
        lua_setfield(L, env, "_G");
        lua_pushvalue(L, env);
        lua_pushcclosure(L, &plugin_load, 1);
        lua_setfield(L, env, "load");
        lua_pushvalue(L, name_idx);
        lua_pushcclosure(L, &plugin_print, 1);
        lua_setfield(L, env, "print");
        lua_getfield(L, LUA_REGISTRYINDEX, kEnvMeta);
        lua_setmetatable(L, env);
    }

    static int load_body(lua_State* L) {
        const auto* c = static_cast<const LoadCtx*>(lua_touserdata(L, 1));
        const SandboxLimits& lim = c->guard->limits_;
        if (c->source.size() > lim.max_string_bytes) return deny(L, "plugin source is too large");
        if (!c->source.empty() && c->source[0] == LUA_SIGNATURE[0]) {
            return deny(L, "binary chunks are not allowed");
        }
        lua_pushlstring(L, c->plugin.data(), c->plugin.size());
        const int name_idx = lua_gettop(L);
        const char* chunkname = lua_pushfstring(L, "=%s", lua_tostring(L, name_idx));
        if (luaL_loadbufferx(L, c->source.data(), c->source.size(), chunkname, "t") != LUA_OK) {
            return lua_error(L);  // syntax error: message is on top
        }
        const int fn = lua_gettop(L);

        push_new_env(L, name_idx);
        const int env = lua_gettop(L);
        lua_pushvalue(L, env);
        if (lua_setupvalue(L, fn, 1) == nullptr) lua_pop(L, 1);  // _ENV is upvalue 1

        lua_getfield(L, LUA_REGISTRYINDEX, kEnvs);
        lua_pushvalue(L, name_idx);
        lua_pushvalue(L, env);
        lua_rawset(L, -3);
        lua_pop(L, 1);

        lua_pushvalue(L, fn);
        lua_call(L, 0, 0);  // the plugin's main chunk, under the limits
        return 0;
    }

    static int unload_body(lua_State* L) {
        const auto* c = static_cast<const NameCtx*>(lua_touserdata(L, 1));
        lua_getfield(L, LUA_REGISTRYINDEX, kEnvs);
        lua_pushlstring(L, c->plugin.data(), c->plugin.size());
        lua_pushnil(L);
        lua_rawset(L, -3);
        lua_pop(L, 1);
        lua_gc(L, LUA_GCCOLLECT);
        return 0;
    }
};

// ---- LuaGuard -----------------------------------------------------------------------------

LuaGuard& LuaGuard::from(lua_State* L) {
    void* ud = nullptr;
    lua_getallocf(L, &ud);
    return *static_cast<LuaGuard*>(ud);
}

// The memory cap. Lua calls this for every allocation, resize and free.
// When ptr is null, osize is a type tag, not a size.
// The cap applies only while plugin code runs (begin_call .. end_call). Host-side work
// between calls is never refused: a refusal outside lua_pcall would abort the process.
void* LuaGuard::allocate(void* ud, void* ptr, std::size_t osize, std::size_t nsize) {
    auto* g = static_cast<LuaGuard*>(ud);
    const std::size_t old_size = ptr != nullptr ? osize : 0;
    if (nsize == 0) {
        std::free(ptr);
        g->used_ -= old_size;
        return nullptr;
    }
    if (g->in_call_ && nsize > old_size && g->used_ - old_size + nsize > g->limits_.memory_bytes) {
        g->memory_refused_ = true;  // Lua will run an emergency GC and may retry
        return nullptr;
    }
    void* p = std::realloc(ptr, nsize);
    if (p == nullptr) return nullptr;
    g->used_ = g->used_ - old_size + nsize;
    return p;
}

// The time budget and the call-depth limit. Runs every hook_instructions VM instructions,
// in every coroutine (new coroutines inherit the hook from the thread that creates them).
void LuaGuard::hook(lua_State* L, lua_Debug*) {
    LuaGuard& g = from(L);
    if (!g.in_call_) return;
    if (g.timed_out_ || Clock::now() >= g.deadline_) {
        g.timed_out_ = true;  // sticky: every later tick in this call raises again
        luaL_error(L, "[timeout] time budget of %d ms exceeded", static_cast<int>(g.limits_.time_budget_ms));
        return;
    }
    if (g.limits_.max_call_depth > 0) {
        lua_Debug frame;
        if (lua_getstack(L, g.limits_.max_call_depth, &frame) != 0) {
            luaL_error(L, "call depth limit (%d) exceeded", g.limits_.max_call_depth);
        }
    }
}

// Runs once, protected, while the state is created. Argument 1: the guard.
int LuaGuard::setup(lua_State* L) {
    // 1. Open ONLY the whitelisted libraries. Never "open all, then delete": a deleted
    //    library can still be reachable through package.loaded or a metatable.
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    luaL_requiref(L, LUA_COLIBNAME, luaopen_coroutine, 1);
    lua_settop(L, 1);

    // 2. Guard the real string table in place. String methods ("x"):rep(n) go through
    //    the string metatable to this table, so the guards must live here, not in a copy.
    lua_getglobal(L, LUA_STRLIBNAME);
    const int str = lua_gettop(L);
    lua_getfield(L, str, "rep");
    lua_pushcclosure(L, &GuardAccess::safe_rep, 1);
    lua_setfield(L, str, "rep");
    const char* pattern_fns[] = {"find", "match", "gmatch", "gsub"};
    for (int i = 0; i < 4; ++i) {
        lua_getfield(L, str, pattern_fns[i]);
        lua_pushinteger(L, i);
        lua_pushcclosure(L, &GuardAccess::safe_pattern, 2);
        lua_setfield(L, str, pattern_fns[i]);
    }
    lua_pushnil(L);
    lua_setfield(L, str, "dump");  // no bytecode in, no bytecode out

    // 3. Lock the string metatable: getmetatable("") would otherwise hand out its
    //    __index, which is the real string table every plugin shares.
    lua_pushliteral(L, "");
    lua_getmetatable(L, -1);
    lua_pushliteral(L, "locked");
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 2);

    // 4. The error-catching wrappers (see kWrappersSource).
    if (luaL_loadbufferx(L, kWrappersSource, sizeof(kWrappersSource) - 1, "=arcane.s5.wrappers", "t") != LUA_OK) {
        return lua_error(L);
    }
    lua_getglobal(L, "pcall");
    lua_getglobal(L, "xpcall");
    lua_getglobal(L, LUA_COLIBNAME);
    lua_getfield(L, -1, "resume");
    lua_getfield(L, -2, "close");
    lua_remove(L, -3);
    lua_pushcfunction(L, &GuardAccess::fatal);
    lua_call(L, 5, 4);
    const int wrapped_close = lua_gettop(L);
    const int wrapped_resume = wrapped_close - 1;
    const int wrapped_xpcall = wrapped_close - 2;
    const int wrapped_pcall = wrapped_close - 3;

    // 5. The template every plugin env is copied from.
    lua_newtable(L);
    const int tpl = lua_gettop(L);
    for (const char* name : kBaseWhitelist) {
        lua_getglobal(L, name);
        lua_setfield(L, tpl, name);
    }
    lua_getglobal(L, "setmetatable");
    lua_pushcclosure(L, &GuardAccess::safe_setmetatable, 1);
    lua_setfield(L, tpl, "setmetatable");
    lua_pushvalue(L, wrapped_pcall);
    lua_setfield(L, tpl, "pcall");
    lua_pushvalue(L, wrapped_xpcall);
    lua_setfield(L, tpl, "xpcall");

    for (const char* lib : {LUA_STRLIBNAME, LUA_TABLIBNAME, LUA_UTF8LIBNAME}) {
        lua_getglobal(L, lib);
        GuardAccess::make_readonly(L, -1);
        lua_setfield(L, tpl, lib);
    }

    // math: a copy with the engine's RNG and no randomseed.
    lua_newtable(L);
    lua_getglobal(L, LUA_MATHLIBNAME);
    lua_pushnil(L);
    while (lua_next(L, -2) != 0) {
        lua_pushvalue(L, -2);
        lua_insert(L, -2);
        lua_rawset(L, -5);
    }
    lua_pop(L, 1);
    lua_pushcfunction(L, &GuardAccess::math_random);
    lua_setfield(L, -2, "random");
    lua_pushnil(L);
    lua_setfield(L, -2, "randomseed");
    GuardAccess::make_readonly(L, -1);
    lua_setfield(L, tpl, LUA_MATHLIBNAME);

    // coroutine: a copy with the wrapped resume and close.
    lua_newtable(L);
    lua_getglobal(L, LUA_COLIBNAME);
    lua_pushnil(L);
    while (lua_next(L, -2) != 0) {
        lua_pushvalue(L, -2);
        lua_insert(L, -2);
        lua_rawset(L, -5);
    }
    lua_pop(L, 1);
    lua_pushvalue(L, wrapped_resume);
    lua_setfield(L, -2, "resume");
    lua_pushvalue(L, wrapped_close);
    lua_setfield(L, -2, "close");
    GuardAccess::make_readonly(L, -1);
    lua_setfield(L, tpl, LUA_COLIBNAME);

    lua_setfield(L, LUA_REGISTRYINDEX, kTemplate);

    // 6. Forbidden names, the shared env metatable, and the env registry.
    lua_newtable(L);
    for (const char* name : kForbiddenNames) {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, name);
    }
    lua_setfield(L, LUA_REGISTRYINDEX, kForbidden);

    lua_newtable(L);
    lua_pushcfunction(L, &GuardAccess::env_index);
    lua_setfield(L, -2, "__index");
    lua_pushliteral(L, "locked");  // so a plugin can't setmetatable(_ENV, ...)
    lua_setfield(L, -2, "__metatable");
    lua_setfield(L, LUA_REGISTRYINDEX, kEnvMeta);

    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, kEnvs);

    // 7. Defence in depth: plugins never see the real globals, but scrub them anyway.
    for (const char* name : {"dofile", "loadfile", "load", "rawset", "collectgarbage", "warn", "print"}) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }
    return 0;
}

LuaGuard::LuaGuard(const SandboxLimits& limits, api::Fixture& fixture) : limits_(limits), fixture_(fixture) {
#if LUA_VERSION_NUM >= 505
    L_ = lua_newstate(&LuaGuard::allocate, this, luaL_makeseed(nullptr));
#else
    L_ = lua_newstate(&LuaGuard::allocate, this);
#endif
    if (L_ == nullptr) throw std::runtime_error("Lua: could not create a state");

    if (protect(&LuaGuard::setup, this) != LUA_OK) {
        std::string message = take_error(L_);
        lua_close(L_);
        L_ = nullptr;
        throw std::runtime_error("Lua sandbox setup failed: " + message);
    }

    if (limits_.time_budget_ms > 0) {
        const int every = limits_.hook_instructions > 0 ? static_cast<int>(limits_.hook_instructions) : 1;
        lua_sethook(L_, &LuaGuard::hook, LUA_MASKCOUNT, every);
    }
}

LuaGuard::~LuaGuard() {
    if (L_ != nullptr) {
        in_call_ = false;
        lua_close(L_);
    }
}

int LuaGuard::protect(lua_CFunction fn, void* ctx) {
    lua_pushcfunction(L_, fn);
    lua_pushlightuserdata(L_, ctx);
    return lua_pcall(L_, 1, 0, 0);
}

void LuaGuard::publish(const char* name) {
    if (lua_type(L_, -1) == LUA_TTABLE) {
        GuardAccess::make_readonly(L_, -1);
    } else if (lua_type(L_, -1) == LUA_TUSERDATA && lua_getmetatable(L_, -1) != 0) {
        lua_pushliteral(L_, "locked");
        lua_setfield(L_, -2, "__metatable");
        lua_pop(L_, 1);
    }
    lua_getfield(L_, LUA_REGISTRYINDEX, kTemplate);
    lua_insert(L_, -2);
    lua_setfield(L_, -2, name);
    lua_pop(L_, 1);
}

void LuaGuard::push_env(std::string_view plugin) {
    lua_getfield(L_, LUA_REGISTRYINDEX, kEnvs);
    lua_pushlstring(L_, plugin.data(), plugin.size());
    lua_rawget(L_, -2);
    lua_remove(L_, -2);
}

RunResult LuaGuard::load_plugin(std::string_view plugin, std::string_view source) {
    LoadCtx ctx{this, plugin, source};
    const auto t0 = begin_call();
    const int status = protect(&GuardAccess::load_body, &ctx);
    end_call();
    std::string message = status == LUA_OK ? std::string() : take_error(L_);
    return finish_call(t0, status, std::move(message));
}

void LuaGuard::unload(std::string_view plugin) {
    NameCtx ctx{this, plugin};
    if (protect(&GuardAccess::unload_body, &ctx) != LUA_OK) lua_pop(L_, 1);
}

LuaGuard::Clock::time_point LuaGuard::begin_call() {
    timed_out_ = false;
    memory_refused_ = false;
    const auto now = Clock::now();
    deadline_ = limits_.time_budget_ms > 0 ? now + std::chrono::milliseconds(limits_.time_budget_ms)
                                           : Clock::time_point::max();
    in_call_ = true;
    return now;
}

void LuaGuard::end_call() { in_call_ = false; }

RunResult LuaGuard::finish_call(Clock::time_point t0, int lua_status, std::string message) {
    in_call_ = false;
    RunResult r;
    r.elapsed_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    r.message = std::move(message);
    if (lua_status == LUA_OK) {
        r.status = RunStatus::Ok;
    } else if (timed_out_) {
        r.status = RunStatus::Timeout;
    } else if (lua_status == LUA_ERRMEM || memory_refused_) {
        // Caveat: if Lua's emergency GC freed enough after a refusal and the call then
        // failed for another reason, this still says OutOfMemory. Only happens at the cap.
        r.status = RunStatus::OutOfMemory;
    } else if (r.message.find("[denied]") != std::string::npos) {
        // A plugin can fake this with error("[denied]"). Harmless: it only mislabels
        // its own failure.
        r.status = RunStatus::Denied;
    } else {
        r.status = RunStatus::ScriptError;
    }
    return r;
}

std::string LuaGuard::take_error(lua_State* L) {
    std::string text;
    switch (lua_type(L, -1)) {
        case LUA_TSTRING: {
            std::size_t len = 0;
            const char* s = lua_tolstring(L, -1, &len);
            text.assign(s, len);
            break;
        }
        case LUA_TNIL: text = "(error with no message)"; break;
        default: text = std::string("(error object of type ") + luaL_typename(L, -1) + ")"; break;
    }
    lua_pop(L, 1);
    return text;
}

// A deliberately simple, pessimistic estimate. Every *, +, - or ? after a single-character
// class is counted as a backtracking quantifier q; the worst case for a subject of n bytes
// is then about n^q tries per start position, and an unanchored search tries n start
// positions: n^(q+1). It over-estimates many ordinary patterns ("%w+=%w+" never really
// backtracks that much) and does not model back-references. See ADR 0004.
double LuaGuard::pattern_cost(std::string_view p, std::size_t n, bool can_anchor) {
    std::size_t i = 0;
    bool anchored = false;
    if (can_anchor && !p.empty() && p[0] == '^') {
        anchored = true;
        i = 1;
    }
    int quantifiers = 0;
    while (i < p.size()) {
        const char c = p[i];
        if (c == '(' || c == ')') {
            ++i;
            continue;
        }
        if (c == '$' && i + 1 == p.size()) {
            ++i;
            continue;
        }
        if (c == '%' && i + 1 < p.size()) {
            const char d = p[i + 1];
            if (d == 'b') {  // %bxy: balanced match, no quantifier allowed
                i += 4;
                continue;
            }
            if (d == 'f') {  // %f[set]: frontier
                i += 2;
                if (i < p.size() && p[i] == '[') {
                    ++i;
                    if (i < p.size() && p[i] == '^') ++i;
                    if (i < p.size() && p[i] == ']') ++i;
                    while (i < p.size() && p[i] != ']') i += (p[i] == '%') ? 2 : 1;
                    ++i;
                }
                continue;
            }
            if (d >= '0' && d <= '9') {  // back-reference
                i += 2;
                continue;
            }
            i += 2;  // %a, %d, %., ...
        } else if (c == '[') {
            ++i;
            if (i < p.size() && p[i] == '^') ++i;
            if (i < p.size() && p[i] == ']') ++i;
            while (i < p.size() && p[i] != ']') i += (p[i] == '%') ? 2 : 1;
            ++i;
        } else {
            ++i;  // a literal character or '.'
        }
        // '?' counts too: "a?a?a?...aaa" doubles the work with each one (found while
        // testing: 26 of them ran for 5 s inside one string.find).
        if (i < p.size() && (p[i] == '*' || p[i] == '+' || p[i] == '-' || p[i] == '?')) {
            ++quantifiers;
            ++i;
        }
    }
    if (quantifiers == 0) return 0.0;
    const double base = n > 0 ? static_cast<double>(n) : 1.0;
    return std::pow(base, quantifiers + (anchored ? 0 : 1));
}

}  // namespace arcane::spike::s5
