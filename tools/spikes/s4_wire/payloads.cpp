#include "payloads.hpp"

namespace arcane::spike::s4 {

    NeutralDelta make_single_move_delta() {
        Rng rng{ 0x5EED0001 };
        PatchBody single_mv = Move{-3, 7 };

        NeutralPatch patch;
        patch.entity_id = rng.uuid();
        patch.rev = 1;
        patch.body = single_mv;

        NeutralDelta changelog;
        changelog.rev = 1;
        changelog.patches.push_back(patch);
        return changelog;
    }

    NeutralDelta make_batch_delta() {
        Rng rng{ 0x5EED0002 };
        std::array<Uuid, 10> uuids{};
        for (std::size_t i = 0; i < 10; ++i) {
            uuids[i] = rng.uuid();
        }

        std::int32_t mvCount = rng.range(30, 40);
        std::int32_t hpCount = 50 - mvCount;

        NeutralDelta changelog;

        std::uint64_t i = 1;
        while ((mvCount > 0 || hpCount > 0) && i < 51) {
            bool mv = static_cast<bool>(rng.range(0, 1));
            NeutralPatch patch;
            patch.entity_id = uuids[rng.index(10)];
            
            if (mv) {             
                PatchBody mv_change = Move{ rng.range(-5000, 5000), rng.range(-5000, 5000) };
                patch.body = mv_change;
                mvCount--;
            }
            else {
                PatchBody hp_change = SetHp{ rng.range(0, 200) };
                patch.body = hp_change;
                hpCount--;
            }
            changelog.patches.push_back(patch);       
            patch.rev = i;
            changelog.rev = i++;
        }
        return changelog;
    }

    NeutralDelta make_snapshot() {
        Rng rng{ 0x5EED0003 };
        std::array<Uuid, 4> playerIds{};
        for (std::size_t i = 0; i < 4; ++i) {
            playerIds[i] = rng.uuid();
        }

        NeutralDelta changelog;
        for (std::size_t i = 1; i < 1001; ++i) {
            NeutralPatch patch;
            patch.entity_id = rng.uuid();
            patch.rev = i;

            TokenState s{};
            s.name = kUnicodeNames[rng.index(kUnicodeNames.size())];
            s.x = rng.range(-5000, 5000);
            s.y = rng.range(-5000, 5000);
            s.hp = rng.range(0, 200);
            s.max_hp = rng.range(s.hp, 200);
            s.layer = rng.range(0, 3);
            s.size = rng.range(1, 4);
            s.owner_id = playerIds[rng.index(4)];
            s.color = rng.u32();
            s.flags = rng.u32();
            s.rotation = rots[rng.index(rots.size())];
            s.visible = rng.mostly_true();

            patch.body = s;
            changelog.patches.push_back(patch);
            changelog.rev = i;
        }
        return changelog;
    }

    NeutralDelta make_plugin_blob_delta() {
        Rng rng{ 0x5EED0004 };
        PluginBlob blob;
        blob.format = "msgpack";
        blob.bytes.reserve(1024);
        for (std::size_t i = 0; i < 1024; ++i) {
            blob.bytes.push_back(rng.byte());
        }

        NeutralPatch patch;
        patch.entity_id = rng.uuid();
        patch.rev = 1;
        patch.body = blob;

        NeutralDelta changelog;
        changelog.rev = 1;
        changelog.patches.push_back(patch);
        return changelog;
    }


    void Checksum::add(std::uint64_t value) {
        for (std::size_t i = 0; i < sizeof(value); ++i) {
            uint8_t byte = (value >> (i * 8)) & 0xFF;
            h = h ^ byte;
            h = h * 0x100000001b3;
        }
    }

    template<class... Ts>
    struct overloaded : Ts... {
        using Ts::operator()...;
    };

    std::uint64_t checksum(const NeutralDelta& delta) {
        Checksum res;
        res.add(delta.rev);
        res.add(static_cast<std::uint64_t>(delta.patches.size()));

        auto add_float = [&](float i) {res.add(static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(i)));};
        auto add_uint_or_bool = [&](auto i) {res.add(static_cast<std::uint64_t>(i));};
        auto add_int32 = [&](std::int32_t i) {res.add(static_cast<std::uint64_t>(static_cast<std::int64_t>(i)));};
        auto add_string = [&](std::string s) {
            res.add(static_cast<std::uint64_t>(s.size()));
            for (unsigned char byte : s) {
                res.add(byte);
            }
        };
        auto add_uuid = [&](Uuid u) {
            for (const auto& byte : u) {
                res.add(byte);
            }
        };

        for (const auto& patch : delta.patches) {
            for (const auto& ent_byte : patch.entity_id) {
                res.add(ent_byte);
            }
            res.add(patch.rev);
            std::visit(overloaded{
                [&](Move mv) {add_int32(mv.x); add_int32(mv.y); },
                [&](SetHp hp) {add_int32(hp.hp);},
                [&](TokenState ts) {
                    add_string(ts.name); add_int32(ts.x); add_int32(ts.y); add_int32(ts.hp); add_int32(ts.max_hp); add_int32(ts.layer); add_int32(ts.size);
                    add_uuid(ts.owner_id); add_uint_or_bool(ts.color); add_uint_or_bool(ts.flags); add_float(ts.rotation); add_uint_or_bool(ts.visible);},
                [&](PluginBlob pb) {
                    add_string(pb.format); 
                    for (unsigned char byte : pb.bytes) {
                        res.add(byte);
                    }
                }
                }, patch.body);            
        }
        return res.h;
    }

}