// Spike S5: the API bindings and call path written with sol2.
// sol2 is a thin layer over the same lua_State: the allocator, hook, whitelist and
// guards come from LuaGuard unchanged. Only the binding and calling code differ from
// raw_sandbox.cpp. SOL_ALL_SAFETIES_ON is set by CMake (argument type checks on).
#include "sol_sandbox.hpp"

#include <sol/sol.hpp>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

#include "api_fixture.hpp"
#include "lua_guard.hpp"

namespace arcane::spike::s5 {

namespace {

class SolSandbox final : public ISandbox {
public:
    std::string_view name() const override { return "sol2"; }

    void create(const SandboxLimits& limits) override {
        guard_.reset();
        fixture_ = api::Fixture{};
        guard_ = std::make_unique<LuaGuard>(limits, fixture_);
        sol::state_view lua(guard_->state());

        // new_usertype also sets a global "Token" in the real globals. Plugins never see
        // the real globals, so it stays out of their reach.
        //
        // Properties are lambdas, not member pointers (&api::Token::hp): sol2 3.5.0's
        // member-variable binding does not compile with Clang 18
        // (function_types.hpp:110, "address of overloaded function 'call'").
        lua.new_usertype<api::Token>(
            "Token", sol::no_constructor,
            "name", sol::property([](const api::Token& t) { return t.name; }),
            "hp", sol::property([](const api::Token& t) { return t.hp; },
                                [](api::Token& t, std::int64_t hp) {
                                    if (hp < -1000000 || hp > 1000000) throw std::out_of_range("hp out of range");
                                    t.hp = static_cast<int>(hp);
                                }),
            "x", sol::property([](const api::Token& t) { return t.x; }),
            "y", sol::property([](const api::Token& t) { return t.y; }),
            "move", &api::Token::move);  // throws when off the board

        // A pointer, so plugins act on the host's Token. sol2 does not lock usertype
        // metatables; publish() sets __metatable through the C API.
        sol::stack::push(guard_->state(), &fixture_.token);
        guard_->publish("token");

        sol::table engine = lua.create_table();
        engine["version"] = api::Fixture::kApiVersion;
        engine.set_function("roll", [this](std::int64_t sides) { return fixture_.roll_checked(sides); });
        engine.set_function("noop", [] {});
        sol::stack::push(guard_->state(), engine);
        guard_->publish("engine");
    }

    RunResult load(std::string_view plugin, std::string_view source) override {
        return guard_->load_plugin(plugin, source);
    }

    RunResult call(std::string_view plugin, std::string_view function) override {
        lua_State* L = guard_->state();

        // The lookup happens before begin_call(): sol2 creates registry references here,
        // outside lua_pcall, and the memory cap must not be able to refuse them.
        guard_->push_env(plugin);
        sol::object env_obj = sol::stack::pop<sol::object>(L);
        if (env_obj.get_type() != sol::type::table) {
            return refused("no plugin named '" + std::string(plugin) + "'");
        }
        sol::table env = env_obj.as<sol::table>();
        sol::object fn_obj = env.raw_get<sol::object>(function);  // raw: no __index
        if (fn_obj.get_type() != sol::type::function) {
            return refused("plugin has no function '" + std::string(function) + "'");
        }
        sol::protected_function fn = fn_obj.as<sol::protected_function>();

        const auto t0 = guard_->begin_call();
        sol::protected_function_result result = fn();
        guard_->end_call();

        if (result.valid()) return guard_->finish_call(t0, LUA_OK, {});
        sol::error err = result;
        return guard_->finish_call(t0, static_cast<int>(result.status()), err.what());
    }

    void unload(std::string_view plugin) override { guard_->unload(plugin); }

    std::size_t memory_in_use() const override { return guard_ ? guard_->memory_in_use() : 0; }

    api::Fixture& fixture() override { return fixture_; }

private:
    RunResult refused(std::string message) {
        const auto t0 = guard_->begin_call();
        guard_->end_call();
        return guard_->finish_call(t0, LUA_ERRRUN, std::move(message));
    }

    api::Fixture fixture_;             // declared first: must outlive the Lua state
    std::unique_ptr<LuaGuard> guard_;
};

}  // namespace

std::unique_ptr<ISandbox> make_sol_sandbox() { return std::make_unique<SolSandbox>(); }

}  // namespace arcane::spike::s5
