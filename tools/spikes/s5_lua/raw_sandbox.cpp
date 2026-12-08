// Spike S5: the API bindings and call path written against the plain Lua C API.
// The limits themselves are in lua_guard.cpp; this file is what sol2 would replace.
#include "raw_sandbox.hpp"

#include <cstring>
#include <memory>
#include <string>

#include "api_fixture.hpp"
#include "lua_guard.hpp"

namespace arcane::spike::s5 {

namespace {

// ---- Token: a full userdata holding a Token* (the host owns the Token) ----------------------
// All functions below follow the longjmp rule: no C++ object with a destructor is alive
// when a luaL_* function can raise.

constexpr const char* kTokenMeta = "arcane.s5.Token";

api::Token* check_token(lua_State* L, int idx) {
    return *static_cast<api::Token**>(luaL_checkudata(L, idx, kTokenMeta));
}

bool key_is(const char* key, std::size_t len, const char* literal) {
    return len == std::strlen(literal) && std::memcmp(key, literal, len) == 0;
}

int token_move(lua_State* L) {
    api::Token* t = check_token(L, 1);
    const lua_Integer x = luaL_checkinteger(L, 2);
    const lua_Integer y = luaL_checkinteger(L, 3);
    // Check first: Token::move throws, and a C++ exception must never cross Lua's C code.
    if (!api::Token::on_board(x, y)) return luaL_error(L, "move: (%I, %I) is off the board", x, y);
    t->move(x, y);
    return 0;
}

int token_index(lua_State* L) {
    const api::Token* t = check_token(L, 1);
    std::size_t len = 0;
    const char* key = luaL_checklstring(L, 2, &len);
    if (key_is(key, len, "hp")) {
        lua_pushinteger(L, t->hp);
    } else if (key_is(key, len, "name")) {
        lua_pushlstring(L, t->name.data(), t->name.size());
    } else if (key_is(key, len, "x")) {
        lua_pushinteger(L, t->x);
    } else if (key_is(key, len, "y")) {
        lua_pushinteger(L, t->y);
    } else if (key_is(key, len, "move")) {
        lua_pushcfunction(L, &token_move);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

int token_newindex(lua_State* L) {
    api::Token* t = check_token(L, 1);
    std::size_t len = 0;
    const char* key = luaL_checklstring(L, 2, &len);
    if (key_is(key, len, "hp")) {
        const lua_Integer hp = luaL_checkinteger(L, 3);
        luaL_argcheck(L, hp >= -1000000 && hp <= 1000000, 3, "hp out of range");
        t->hp = static_cast<int>(hp);
        return 0;
    }
    return luaL_error(L, "token.%s is read-only", key);
}

void push_token(lua_State* L, api::Token* token) {
    *static_cast<api::Token**>(lua_newuserdatauv(L, sizeof(api::Token*), 0)) = token;
    if (luaL_newmetatable(L, kTokenMeta) != 0) {
        lua_pushcfunction(L, &token_index);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, &token_newindex);
        lua_setfield(L, -2, "__newindex");
        // __metatable is set by LuaGuard::publish, the same way as for sol2's usertype.
    }
    lua_setmetatable(L, -2);
}

// ---- engine ----------------------------------------------------------------------------------

int engine_roll(lua_State* L) {
    const lua_Integer sides = luaL_checkinteger(L, 1);
    luaL_argcheck(L, api::Fixture::valid_sides(sides), 1, "sides must be 1..1000000");
    lua_pushinteger(L, LuaGuard::from(L).fixture().rng.roll(static_cast<std::uint64_t>(sides)));
    return 1;
}

int engine_noop(lua_State*) { return 0; }

void push_engine(lua_State* L) {
    lua_createtable(L, 0, 3);
    lua_pushcfunction(L, &engine_roll);
    lua_setfield(L, -2, "roll");
    lua_pushcfunction(L, &engine_noop);
    lua_setfield(L, -2, "noop");
    lua_pushinteger(L, api::Fixture::kApiVersion);
    lua_setfield(L, -2, "version");
}

// ---- call path -------------------------------------------------------------------------------

struct CallCtx {
    LuaGuard* guard;
    std::string_view plugin;
    std::string_view function;
};

// Everything, including the lookup, runs inside lua_pcall.
int call_body(lua_State* L) {
    const auto* c = static_cast<const CallCtx*>(lua_touserdata(L, 1));
    c->guard->push_env(c->plugin);
    if (!lua_istable(L, -1)) {
        lua_pushlstring(L, c->plugin.data(), c->plugin.size());
        return luaL_error(L, "no plugin named '%s'", lua_tostring(L, -1));
    }
    lua_pushlstring(L, c->function.data(), c->function.size());
    if (lua_rawget(L, -2) != LUA_TFUNCTION) {
        lua_pushlstring(L, c->function.data(), c->function.size());
        return luaL_error(L, "plugin has no function '%s'", lua_tostring(L, -1));
    }
    lua_call(L, 0, 0);
    return 0;
}

class RawSandbox final : public ISandbox {
public:
    std::string_view name() const override { return "raw"; }

    void create(const SandboxLimits& limits) override {
        guard_.reset();
        fixture_ = api::Fixture{};
        guard_ = std::make_unique<LuaGuard>(limits, fixture_);
        lua_State* L = guard_->state();
        push_token(L, &fixture_.token);
        guard_->publish("token");
        push_engine(L);
        guard_->publish("engine");
    }

    RunResult load(std::string_view plugin, std::string_view source) override {
        return guard_->load_plugin(plugin, source);
    }

    RunResult call(std::string_view plugin, std::string_view function) override {
        CallCtx ctx{guard_.get(), plugin, function};
        const auto t0 = guard_->begin_call();
        const int status = guard_->protect(&call_body, &ctx);
        guard_->end_call();
        std::string message = status == LUA_OK ? std::string() : LuaGuard::take_error(guard_->state());
        return guard_->finish_call(t0, status, std::move(message));
    }

    void unload(std::string_view plugin) override { guard_->unload(plugin); }

    std::size_t memory_in_use() const override { return guard_ ? guard_->memory_in_use() : 0; }

    api::Fixture& fixture() override { return fixture_; }

private:
    api::Fixture fixture_;             // declared first: must outlive the Lua state
    std::unique_ptr<LuaGuard> guard_;
};

}  // namespace

std::unique_ptr<ISandbox> make_raw_sandbox() { return std::make_unique<RawSandbox>(); }

}  // namespace arcane::spike::s5
