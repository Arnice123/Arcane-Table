#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>
#include <bit>

namespace arcane::spike::s4 {
	using Uuid = std::array<std::uint8_t, 16>;

	struct Move { 
		std::int32_t x; 
		std::int32_t y;
		bool operator==(const Move&) const = default;
	};

	struct SetHp { 
		std::int32_t hp; 
		bool operator==(const SetHp&) const = default;
	};

	struct TokenState {
		std::string name;
		std::int32_t x; std::int32_t y;
		std::int32_t hp; std::int32_t max_hp;
		std::int32_t layer; 
		std::int32_t size; 
		Uuid owner_id; 
		std::uint32_t color; 
		std::uint32_t flags; 
		float rotation; 
		bool visible;
		bool operator==(const TokenState&) const = default;
	};

	struct PluginBlob {
		std::string format;
		std::vector<std::uint8_t> bytes;
		bool operator==(const PluginBlob&) const = default;
	};

	using PatchBody = std::variant<Move, SetHp, TokenState, PluginBlob>;

	struct NeutralPatch {
		Uuid entity_id;
		std::uint64_t rev;
		PatchBody body;
		bool operator==(const NeutralPatch&) const = default;
	};

	struct NeutralDelta {
		std::uint64_t rev;
		std::vector<NeutralPatch> patches;
		bool operator==(const NeutralDelta&) const = default;
	};

	struct Rng {
		std::uint64_t state = 0x5EEDu;

		std::uint64_t next() {
			std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
			z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
			z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
			return z ^ (z >> 31);
		}

		std::int32_t range(std::int64_t lo, std::int64_t hi) {
			return static_cast<std::int32_t>(lo + static_cast<std::int64_t>(next() % (hi - lo + 1)));
		}

		std::uint8_t byte() {
			return static_cast<std::uint8_t>(next());
		}

		std::uint32_t u32() {
			return static_cast<std::uint32_t>(next());
		}

		std::size_t index(std::size_t lSize) {
			return static_cast<std::size_t>(next() % lSize);
		}

		bool mostly_true() {
			return next() % 10 != 0;
		}

		Uuid uuid() {
			Uuid temp{};
			for (std::size_t i = 0; i < 16; ++i) {
				temp[i] = byte();
			}
			temp[6] = static_cast<std::uint8_t>((temp[6] & 0x0F) | 0x70);
			temp[8] = static_cast<std::uint8_t>((temp[8] & 0x3F) | 0x80);
			return temp;
		}
	};

	const std::vector<std::string> kUnicodeNames = {
	"Drag\u00F3n",                                 // Dragón
	"\u00C9l\u00E9mentaire",                       // Élémentaire
	"\u039A\u03CD\u03BA\u03BB\u03C9\u03C8",        // Κύκλωψ
	"Gobelin \u2726",                              // Gobelin ✦
	"Oni \u9B3C",                                  // Oni 鬼
	"Wyrm \U0001F409",                             // Wyrm 🐉
	};

	const std::array<float, 4> rots = { 0, 90, 180, 270 };

	NeutralDelta make_single_move_delta();
	NeutralDelta make_batch_delta();
	NeutralDelta make_snapshot();
	NeutralDelta make_plugin_blob_delta();

	struct Checksum {
		std::uint64_t h = 0xcbf29ce484222325;

		void add(std::uint64_t);		
	};	

	std::uint64_t checksum(const NeutralDelta&);
};