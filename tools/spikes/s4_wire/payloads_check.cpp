// Spike S4: stand-alone checks for Part 3 (payloads.hpp / payloads.cpp).
// Needs no Protobuf, FlatBuffers, CMake or test library. Build and run from the repo root:
//
//   g++ -std=c++20 -Wall -Wextra -I tools\spikes\s4_wire tools\spikes\s4_wire\payloads.cpp tools\spikes\s4_wire\payloads_check.cpp -o payloads_check.exe
//   payloads_check.exe
//
// [FAIL] lines are real problems. [INFO] lines print what your data looks like, so you can
// judge whether it's realistic; they never fail. Exit code 0 = no failures.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "payloads.hpp"

using namespace arcane::spike::s4;

namespace {

    int g_failures = 0;

    void check(bool ok, const std::string& what) {
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
        if (!ok) ++g_failures;
    }

    void info(const std::string& what) { std::printf("[INFO] %s\n", what.c_str()); }

    std::string str(long long v) { return std::to_string(v); }

    bool has_uuid7_labels(const Uuid& id) { return (id[6] >> 4) == 7 && (id[8] >> 6) == 2; }

    // Copies the delta, applies one change, and checks the checksum moved.
    void check_sensitive(const NeutralDelta& original, const std::string& what,
        const std::function<void(NeutralDelta&)>& change) {
        NeutralDelta copy = original;
        change(copy);
        if (copy == original) {
            check(false, "checksum sees a change to " + what + " (the change did nothing: check this test)");
            return;
        }
        check(checksum(copy) != checksum(original), "checksum sees a change to " + what);
    }

    template <class T>
    const T* first_body(const NeutralDelta& d) {
        for (const auto& p : d.patches) {
            if (const T* b = std::get_if<T>(&p.body)) return b;
        }
        return nullptr;
    }

    template <class T>
    NeutralPatch* first_patch_with(NeutralDelta& d) {
        for (auto& p : d.patches) {
            if (std::holds_alternative<T>(p.body)) return &p;
        }
        return nullptr;
    }

}  // namespace

int main() {
    const NeutralDelta single = make_single_move_delta();
    const NeutralDelta batch = make_batch_delta();
    const NeutralDelta snapshot = make_snapshot();
    const NeutralDelta blob = make_plugin_blob_delta();

    std::printf("== Deterministic: the same result on every call\n");
    check(make_single_move_delta() == single, "make_single_move_delta twice gives equal deltas");
    check(make_batch_delta() == batch, "make_batch_delta twice gives equal deltas");
    check(make_snapshot() == snapshot, "make_snapshot twice gives equal deltas");
    check(make_plugin_blob_delta() == blob, "make_plugin_blob_delta twice gives equal deltas");

    std::printf("\n== Shape of each message\n");
    check(single.patches.size() == 1, "single move has 1 patch (has " + str(static_cast<long long>(single.patches.size())) + ")");
    check(batch.patches.size() == 50, "batch has 50 patches (has " + str(static_cast<long long>(batch.patches.size())) + ")");
    check(snapshot.patches.size() == 1000, "snapshot has 1000 patches (has " + str(static_cast<long long>(snapshot.patches.size())) + ")");
    check(blob.patches.size() == 1, "plugin blob has 1 patch (has " + str(static_cast<long long>(blob.patches.size())) + ")");
    check(single.rev && batch.rev && snapshot.rev && blob.rev, "all four deltas have a non-zero rev");

    if (const Move* m = first_body<Move>(single)) {
        check(m->x == -3 && m->y == 7, "single move's body is Move{-3, 7} (is {" + str(m->x) + ", " + str(m->y) + "})");
    }
    else {
        check(false, "single move's body is a Move");
    }

    std::size_t moves = 0, hps = 0, other = 0;
    for (const auto& p : batch.patches) {
        if (std::holds_alternative<Move>(p.body)) ++moves;
        else if (std::holds_alternative<SetHp>(p.body)) ++hps;
        else ++other;
    }
    check(other == 0 && moves > 0 && hps > 0, "batch has only Move and SetHp bodies, some of each (" + str(static_cast<long long>(moves)) + " Move, " + str(static_cast<long long>(hps)) + " SetHp, " + str(static_cast<long long>(other)) + " other)");

    check(std::all_of(snapshot.patches.begin(), snapshot.patches.end(),
        [](const NeutralPatch& p) { return std::holds_alternative<TokenState>(p.body); }),
        "every snapshot patch is a TokenState");

    if (const PluginBlob* b = first_body<PluginBlob>(blob)) {
        check(b->format == "msgpack", "blob format is \"msgpack\" (is \"" + b->format + "\")");
        check(b->bytes.size() == 1024, "blob has 1024 bytes (has " + str(static_cast<long long>(b->bytes.size())) + ")");
        std::set<std::uint8_t> distinct(b->bytes.begin(), b->bytes.end());
        check(distinct.size() > 200, "blob bytes look random (" + str(static_cast<long long>(distinct.size())) + " different values out of 256)");
    }
    else {
        check(false, "plugin blob's body is a PluginBlob");
    }

    std::printf("\n== IDs\n");
    std::set<Uuid> snapshot_ids;
    bool all_labelled = true;
    for (const auto* d : { &single, &batch, &snapshot, &blob }) {
        for (const auto& p : d->patches) all_labelled = all_labelled && has_uuid7_labels(p.entity_id);
    }
    for (const auto& p : snapshot.patches) snapshot_ids.insert(p.entity_id);
    check(snapshot_ids.size() == snapshot.patches.size(), "all snapshot entity IDs are different (" + str(static_cast<long long>(snapshot_ids.size())) + " unique)");
    check(all_labelled, "every entity ID has the UUIDv7 version and variant bits");

    std::set<Uuid> owners;
    for (const auto& p : snapshot.patches) {
        if (const auto* t = std::get_if<TokenState>(&p.body)) owners.insert(t->owner_id);
    }
    info("snapshot has " + str(static_cast<long long>(owners.size())) + " different owner IDs (suggested: 4)");

    std::map<Uuid, std::vector<std::uint64_t>> revs_by_entity;
    for (const auto& p : batch.patches) revs_by_entity[p.entity_id].push_back(p.rev);
    bool revs_increase = true;
    for (const auto& [id, revs] : revs_by_entity) {
        for (std::size_t i = 1; i < revs.size(); ++i) revs_increase = revs_increase && revs[i] > revs[i - 1];
    }
    info("batch touches " + str(static_cast<long long>(revs_by_entity.size())) + " different entities (suggested: about 10)");
    info(std::string("in the batch, each entity's rev ") + (revs_increase ? "goes up every time it reappears" : "does NOT always go up when it reappears (optional realism)"));

    std::printf("\n== Value ranges in the snapshot (realism, never fails)\n");
    std::int32_t minx = INT32_MAX, maxx = INT32_MIN, minhp = INT32_MAX, maxhp = INT32_MIN;
    std::int32_t minl = INT32_MAX, maxl = INT32_MIN, mins = INT32_MAX, maxs = INT32_MIN;
    std::set<float> rotations;
    std::size_t visible = 0, hp_over_max = 0, non_ascii = 0, negative_x = 0;
    std::vector<std::string> sample_names;
    for (const auto& p : snapshot.patches) {
        const auto* t = std::get_if<TokenState>(&p.body);
        if (!t) continue;
        minx = std::min({ minx, t->x, t->y }); maxx = std::max({ maxx, t->x, t->y });
        minhp = std::min(minhp, t->hp); maxhp = std::max(maxhp, t->hp);
        minl = std::min(minl, t->layer); maxl = std::max(maxl, t->layer);
        mins = std::min(mins, t->size); maxs = std::max(maxs, t->size);
        rotations.insert(t->rotation);
        if (t->visible) ++visible;
        if (t->hp > t->max_hp) ++hp_over_max;
        if (t->x < 0) ++negative_x;
        const bool special = std::any_of(t->name.begin(), t->name.end(), [](char c) { return static_cast<unsigned char>(c) >= 0x80; });
        if (special) ++non_ascii;
        if (sample_names.size() < 5 || (special && sample_names.size() < 8)) sample_names.push_back(t->name);
    }
    info("x and y from " + str(minx) + " to " + str(maxx) + " (suggested -5000..5000); " + str(static_cast<long long>(negative_x)) + " tokens have negative x");
    info("hp from " + str(minhp) + " to " + str(maxhp) + "; " + str(static_cast<long long>(hp_over_max)) + " tokens have hp > max_hp (suggested: 0)");
    info("layer from " + str(minl) + " to " + str(maxl) + " (suggested 0..3); size from " + str(mins) + " to " + str(maxs) + " (suggested 1..4)");
    std::string rots;
    for (float r : rotations) rots += std::to_string(static_cast<int>(r)) + " ";
    info("rotations used: " + rots + "(suggested: 0 90 180 270)");
    info(str(static_cast<long long>(visible)) + " of 1000 tokens visible");
    info(str(static_cast<long long>(non_ascii)) + " names contain non-English characters (suggested: some)");
    for (const auto& n : sample_names) {
        info("  name sample: " + n + "  (" + str(static_cast<long long>(n.size())) + " bytes; the console may garble non-English text)");
    }

    std::printf("\n== Checksum\n");
    check(checksum(snapshot) == checksum(make_snapshot()), "equal deltas give equal checksums");
    check(checksum(single) != checksum(batch), "different messages give different checksums");

    check_sensitive(single, "the delta's rev", [](NeutralDelta& d) { d.rev += 1; });
    check_sensitive(batch, "the number of patches", [](NeutralDelta& d) { d.patches.pop_back(); });
    check_sensitive(single, "a patch's rev", [](NeutralDelta& d) { d.patches[0].rev += 1; });
    check_sensitive(single, "an entity ID byte", [](NeutralDelta& d) { d.patches[0].entity_id[15] ^= 1; });
    check_sensitive(single, "the body type (Move -> SetHp)", [](NeutralDelta& d) { d.patches[0].body = SetHp{ -3 }; });
    check_sensitive(single, "Move.x", [](NeutralDelta& d) { std::get<Move>(d.patches[0].body).x += 1; });
    check_sensitive(single, "Move.y", [](NeutralDelta& d) { std::get<Move>(d.patches[0].body).y += 1; });
    check_sensitive(batch, "SetHp.hp", [](NeutralDelta& d) {
        if (auto* p = first_patch_with<SetHp>(d)) std::get<SetHp>(p->body).hp += 1;
        });

    auto token = [](NeutralDelta& d) -> TokenState& { return std::get<TokenState>(d.patches[0].body); };
    check_sensitive(snapshot, "TokenState.name", [&](NeutralDelta& d) { token(d).name += "x"; });
    check_sensitive(snapshot, "TokenState.x", [&](NeutralDelta& d) { token(d).x += 1; });
    check_sensitive(snapshot, "TokenState.y", [&](NeutralDelta& d) { token(d).y += 1; });
    check_sensitive(snapshot, "TokenState.hp", [&](NeutralDelta& d) { token(d).hp += 1; });
    check_sensitive(snapshot, "TokenState.max_hp", [&](NeutralDelta& d) { token(d).max_hp += 1; });
    check_sensitive(snapshot, "TokenState.layer", [&](NeutralDelta& d) { token(d).layer += 1; });
    check_sensitive(snapshot, "TokenState.size", [&](NeutralDelta& d) { token(d).size += 1; });
    check_sensitive(snapshot, "TokenState.owner_id", [&](NeutralDelta& d) { token(d).owner_id[15] ^= 1; });
    check_sensitive(snapshot, "TokenState.color", [&](NeutralDelta& d) { token(d).color ^= 1u; });
    check_sensitive(snapshot, "TokenState.flags", [&](NeutralDelta& d) { token(d).flags ^= 1u; });
    check_sensitive(snapshot, "TokenState.rotation", [&](NeutralDelta& d) { token(d).rotation += 1.0f; });
    check_sensitive(snapshot, "TokenState.visible", [&](NeutralDelta& d) { token(d).visible = !token(d).visible; });
    check_sensitive(blob, "PluginBlob.format", [](NeutralDelta& d) { std::get<PluginBlob>(d.patches[0].body).format += "x"; });
    check_sensitive(blob, "a PluginBlob byte", [](NeutralDelta& d) { std::get<PluginBlob>(d.patches[0].body).bytes[512] ^= 1; });
    check_sensitive(blob, "where format ends and bytes begin (\"msgpack\"+bytes vs \"msgpac\"+\"k\"+bytes)", [](NeutralDelta& d) {
        // The same bytes overall, one moved across the boundary: only mixing in each length first catches it.
        auto& b = std::get<PluginBlob>(d.patches[0].body);
        if (!b.format.empty()) {
            b.bytes.insert(b.bytes.begin(), static_cast<std::uint8_t>(b.format.back()));
            b.format.pop_back();
        }
        });

    std::printf("\n%s: %d failure(s)\n", g_failures == 0 ? "ALL GOOD" : "PROBLEMS FOUND", g_failures);
    return g_failures == 0 ? 0 : 1;
}