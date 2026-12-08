// Spike S5: the fake game API both sandboxes expose.
// Plain C++, no Lua. Each sandbox binds these objects its own way (C API or sol2),
// and that binding code is what the spike compares.
#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace arcane::spike::s5::api {

// The engine's seeded RNG (section 4.6.3: plugins never see Lua's own math.random).
// SplitMix64: tiny, deterministic, good enough for dice.
struct Rng {
    std::uint64_t state = 0x5EEDu;

    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    // Uniform in [1, sides]. The modulo bias is negligible for dice-sized ranges.
    std::int64_t roll(std::uint64_t sides) { return static_cast<std::int64_t>(next() % sides) + 1; }

    // Uniform in [0, 1).
    double unit() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
};

struct Token {
    static constexpr std::int64_t kBoard = 10000;  // the board runs from -kBoard to +kBoard

    std::string name = "Goblin";
    int hp = 10;
    int x = 0;
    int y = 0;

    static bool on_board(std::int64_t nx, std::int64_t ny) {
        return nx >= -kBoard && nx <= kBoard && ny >= -kBoard && ny <= kBoard;
    }

    // Throws when the target is off the board. The sol2 binding relies on sol2 turning
    // the exception into a Lua error; the raw binding checks on_board() first instead,
    // because a C++ exception must never cross Lua's C code.
    void move(std::int64_t nx, std::int64_t ny) {
        if (!on_board(nx, ny)) throw std::out_of_range("move: target is off the board");
        x = static_cast<int>(nx);
        y = static_cast<int>(ny);
    }
};

struct Fixture {
    static constexpr int kApiVersion = 1;
    static constexpr std::int64_t kMaxSides = 1'000'000;
    static constexpr std::size_t kMaxLogLines = 1000;
    static constexpr std::size_t kMaxLogLineBytes = 1024;

    Token token;
    Rng rng;
    std::vector<std::string> log;  // what plugins print()
    std::size_t log_dropped = 0;

    static bool valid_sides(std::int64_t sides) { return sides >= 1 && sides <= kMaxSides; }

    // engine.roll for the sol2 binding (throws); the raw binding checks valid_sides() itself.
    std::int64_t roll_checked(std::int64_t sides) {
        if (!valid_sides(sides)) throw std::invalid_argument("roll: sides must be 1..1000000");
        return rng.roll(static_cast<std::uint64_t>(sides));
    }

    void add_log(std::string_view line) {
        if (log.size() >= kMaxLogLines) {
            ++log_dropped;
            return;
        }
        log.emplace_back(line.substr(0, kMaxLogLineBytes));
    }
};

}  // namespace arcane::spike::s5::api
