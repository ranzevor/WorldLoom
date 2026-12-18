#include <worldloom/driver/patch_compaction.hpp>
#include <worldloom/observability/three_way_merge.hpp>
#include <worldloom/persistence/three_way_merge.hpp>
#include <worldloom/kernel/wal_persistence.hpp>

#include <algorithm>
#include <array>
#include <barrier>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <span>
#include <thread>
#include <tuple>
#include <vector>

using namespace worldloom::core;
namespace d = worldloom::driver;
namespace o = worldloom::observability;
namespace k = worldloom::kernel;

namespace {

u32 checks = 0, failures = 0;
void Check(bool condition, const char* message) {
    ++checks;
    if (!condition) ++failures;
    std::cout << (condition ? "PASS " : "FAIL ") << message << '\n';
}

template <class T>
T ExecuteTyped(T value, std::span<const d::WorldFieldPatch> patches) {
    for (const auto& p : patches) {
        const T opv = std::get<T>(p.value.StorageValue());
        switch (p.op) {
            case d::WorldPatchOp::SET: value = opv; break;
            case d::WorldPatchOp::ADD: value = static_cast<T>(value + opv); break;
            case d::WorldPatchOp::BIT_OR:
                if constexpr (std::is_integral_v<T>) value = static_cast<T>(value | opv);
                break;
            case d::WorldPatchOp::BIT_AND:
                if constexpr (std::is_integral_v<T>) value = static_cast<T>(value & opv);
                break;
            case d::WorldPatchOp::MIN: value = std::min(value, opv); break;
            case d::WorldPatchOp::MAX: value = std::max(value, opv); break;
        }
    }
    return value;
}

void TestTypedCompactionAndMerge() {
    d::WorldPatchBatch batch;
    const k::PersistentIdentity e1{1};
    static_cast<void>(batch.PushSet(e1, 1, k::PropertyValue(i64{10})));
    static_cast<void>(batch.PushAdd(e1, 1, k::PropertyValue(i64{3})));
    Check(d::WorldPatchCompactor::Compact(batch) == ErrorCode::SUCCESS &&
          batch.Size() == 1 && ExecuteTyped<i64>(55, batch.Patches()) == 13,
          "compaction: SET then ADD folds signed integers cleanly");

    batch.Clear();
    static_cast<void>(batch.Push(d::WorldFieldPatch{e1, 1, d::WorldPatchOp::BIT_OR, k::PropertyValue(u64{2})}));
    static_cast<void>(batch.Push(d::WorldFieldPatch{e1, 1, d::WorldPatchOp::BIT_AND, k::PropertyValue(u64{6})}));
    Check(d::WorldPatchCompactor::Compact(batch) == ErrorCode::SUCCESS &&
          ExecuteTyped<u64>(1, batch.Patches()) == 2,
          "compaction: OR then AND retains both operations");

    // Non-associative REAL ADD sequence retains IEEE-754 rounding
    d::WorldPatchBatch fbatch;
    static_cast<void>(fbatch.PushAdd(e1, 1, k::PropertyValue(1.0)));
    static_cast<void>(fbatch.PushAdd(e1, 1, k::PropertyValue(1.0)));
    Check(d::WorldPatchCompactor::Compact(fbatch) == ErrorCode::SUCCESS && fbatch.Size() == 2 &&
          ExecuteTyped<f64>(9007199254740992.0, fbatch.Patches()) == 9007199254740992.0,
          "compaction: F64 rounding preserves original sequence");

    // Three-way patch batch merge (additive scalar)
    d::WorldPatchBatch trunk, branch;
    static_cast<void>(trunk.PushAdd(e1, 1, k::PropertyValue(u64{3})));
    static_cast<void>(branch.PushAdd(e1, 1, k::PropertyValue(u64{4})));
    const auto merged = o::WorldThreeWayMerger::MergePatchBatches(trunk, branch);
    Check(merged.status == o::SemanticMergeStatus::SUCCESS &&
          merged.merged_batch.Size() == 1 &&
          std::get<u64>(merged.merged_batch.Patches()[0].value.StorageValue()) == 7ULL,
          "merge: additive unsigned patches merge identically");

    // Floating overflow in symmetric merge triggers hard conflict
    d::WorldPatchBatch ov_t, ov_b;
    static_cast<void>(ov_t.PushAdd(e1, 1, k::PropertyValue(std::numeric_limits<f64>::max())));
    static_cast<void>(ov_b.PushAdd(e1, 1, k::PropertyValue(std::numeric_limits<f64>::max())));
    const auto ov_res = o::WorldThreeWayMerger::MergePatchBatches(ov_t, ov_b);
    Check(ov_res.status == o::SemanticMergeStatus::CONFLICT && ov_res.hard_conflict_count == 1,
          "merge: overflowing F64 additions trigger hard conflict");
}

void TestRandomizedCompactionOracle() {
    std::mt19937_64 rng(0x5041544348ull);
    bool ok = true;
    for (usize trial = 0; trial < 96; ++trial) {
        d::WorldPatchBatch batch;
        for (usize i = 0; i < 64; ++i) {
            const k::PersistentIdentity id{(rng() % 3) + 1};
            const u32 field = static_cast<u32>((rng() % 3) + 1);
            const auto op = static_cast<d::WorldPatchOp>((rng() % 4) + 1);
            static_cast<void>(batch.Push(d::WorldFieldPatch{id, field, op, k::PropertyValue(static_cast<u64>(rng() % 1000))}));
        }
        const auto original = batch;
        ok &= (d::WorldPatchCompactor::Compact(batch) == ErrorCode::SUCCESS);
        for (u32 ent = 1; ent <= 3; ++ent) {
            for (u32 fid = 1; fid <= 3; ++fid) {
                std::vector<d::WorldFieldPatch> sub_orig, sub_comp;
                for (const auto& p : original.Patches()) {
                    if (p.entity.value == ent && p.field_id == fid) sub_orig.push_back(p);
                }
                for (const auto& p : batch.Patches()) {
                    if (p.entity.value == ent && p.field_id == fid) sub_comp.push_back(p);
                }
                ok &= (ExecuteTyped<u64>(12345ULL, sub_orig) == ExecuteTyped<u64>(12345ULL, sub_comp));
            }
        }
    }
    Check(ok, "compaction: 96 randomized multi-entity/field U64 sequences match oracle");

    // Concurrent compaction check
    constexpr usize threads = 4;
    std::barrier start(static_cast<std::ptrdiff_t>(threads));
    std::array<bool, threads> results{};
    std::array<std::thread, threads> workers;
    for (usize lane = 0; lane < threads; ++lane) {
        workers[lane] = std::thread([&, lane] {
            start.arrive_and_wait();
            d::WorldPatchBatch b;
            for (u64 i = 0; i < 128; ++i) {
                static_cast<void>(b.Push(d::WorldFieldPatch{
                    k::PersistentIdentity{(i % 4) + 1}, 1, d::WorldPatchOp::ADD, k::PropertyValue(i + lane)}));
            }
            d::WorldPatchBatch out;
            const std::array<const d::WorldPatchBatch*, 1> src{&b};
            results[lane] = (d::WorldPatchCompactor::MergeAndCompact(src, out) == ErrorCode::SUCCESS &&
                             out.Size() == 4);
        });
    }
    for (auto& w : workers) w.join();
    Check(std::all_of(results.begin(), results.end(), [](bool r) { return r; }),
          "compaction: four concurrent callers run without interference");
}

void TestKernelMergeScope() {
    k::AtomicComponentPatch left{};
    left.target_entity_idx = 1; left.target_entity_gen = 1; left.component_type_id = 1;
    left.op_code = k::PatchOpCode::PATCH_OP_SET_RAW; left.data_type = k::PatchDataType::TYPE_U64;
    left.payload_value.val_u64 = 10;
    auto right = left; right.target_entity_gen = 2;
    std::vector<k::AtomicComponentPatch> output;
    const auto result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(std::span(&left, 1), std::span(&right, 1), output);
    Check(result == ErrorCode::SUCCESS && output.size() == 2,
          "kernel merge: different generations do not conflict");
    right = left; right.field_offset = 4; right.data_type = k::PatchDataType::TYPE_U32;
    Check(k::ThreeWayMergeEngine::DetectMergeConflict(std::span(&left, 1), std::span(&right, 1)),
          "kernel merge: intersecting byte fields conflict");
}

void TestKernelMergeProtectionAndOracle() {
    k::AtomicComponentPatch first{};
    first.target_entity_idx = 1; first.target_entity_gen = 1; first.component_type_id = 1;
    first.op_code = k::PatchOpCode::PATCH_OP_SET_RAW; first.data_type = k::PatchDataType::TYPE_U64;
    first.payload_value.val_u64 = 42;
    auto second = first; second.target_entity_idx = 2;
    std::vector<k::AtomicComponentPatch> output{first, second};
    const auto original = output;
    auto result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(
        std::span(output).first(1), std::span(output).subspan(1), output);
    Check(result == ErrorCode::SUCCESS && output.size() == 2 &&
          std::memcmp(output.data(), original.data(), original.size() * sizeof(first)) == 0,
          "kernel merge: both inputs may borrow output before candidate swap");
    result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(
        std::span(output).first(1), std::span(output).first(1), output);
    Check(result == ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT && output.size() == 2 &&
          std::memcmp(output.data(), original.data(), original.size() * sizeof(first)) == 0,
          "kernel merge: rejected alias leaves all old output intact");

    std::mt19937_64 random(0x4b45524e454cull);
    bool correct = true;
    constexpr std::array<usize, 4> widths{1, 2, 4, 8};
    for (usize trial = 0; trial < 256; ++trial) {
        std::array<std::vector<k::AtomicComponentPatch>, 2> sides;
        for (auto& side : sides) {
            for (usize i = 0; i < trial % 9; ++i) {
                auto patch = first;
                patch.target_entity_idx = static_cast<u32>(random() % 3);
                patch.target_entity_gen = static_cast<u32>(random() % 3 + 1);
                patch.field_offset = static_cast<u16>(random() % 48);
                patch.data_type = static_cast<k::PatchDataType>(random() % 4 + 1);
                patch.payload_value.val_u64 = random();
                side.push_back(patch);
            }
        }
        bool conflict = false;
        for (const auto& a : sides[0]) {
            for (const auto& b : sides[1]) {
                conflict |= a.target_entity_idx == b.target_entity_idx &&
                    a.target_entity_gen == b.target_entity_gen &&
                    a.component_type_id == b.component_type_id &&
                    a.field_offset < b.field_offset + widths[static_cast<u8>(b.data_type) - 1] &&
                    b.field_offset < a.field_offset + widths[static_cast<u8>(a.data_type) - 1];
            }
        }
        output = original;
        correct &= k::ThreeWayMergeEngine::DetectMergeConflict(sides[0], sides[1]) == conflict;
        result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(sides[0], sides[1], output);
        correct &= result == (conflict ? ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT : ErrorCode::SUCCESS);
    }
    Check(correct, "kernel merge: 256 unordered range pairs match quadratic overlap oracle");
}

} // namespace

int main() {
    TestTypedCompactionAndMerge();
    TestRandomizedCompactionOracle();
    TestKernelMergeScope();
    TestKernelMergeProtectionAndOracle();
    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures ? 1 : 0;
}
