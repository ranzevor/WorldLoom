#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/driver/driver_abi.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <tuple>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

/**
 * @brief Deterministic schema/entity patch compactor & batch merger.
 *
 * Groups patches by (entity, field_id), enforces type checks upfront,
 * guards signed/unsigned integer overflow and floating-point IEEE-754 determinism,
 * and supports input/output aliasing safely via candidate construction.
 */
class WorldPatchCompactor {
public:
    [[nodiscard]] static bool TryFoldConsecutive(
        WorldFieldPatch& target,
        const WorldFieldPatch& incoming
    ) noexcept {
        if (target.entity != incoming.entity || target.field_id != incoming.field_id) {
            return false;
        }
        if (target.Validate() != ErrorCode::SUCCESS || incoming.Validate() != ErrorCode::SUCCESS) {
            return false;
        }
        if (incoming.op == WorldPatchOp::SET) {
            // Do not absorb a floating-point ADD without an established base if precision could shift,
            // or any SET simply supersedes a prior SET on the same field.
            if (target.op == WorldPatchOp::ADD &&
                target.value.Kind() == kernel::PropertyValueKind::REAL) {
                return false;
            }
            target = incoming;
            return true;
        }
        if (target.value.Kind() != incoming.value.Kind()) return false;
        const auto kind = target.value.Kind();

        if (kind == kernel::PropertyValueKind::REAL) {
            // Only fold ADD onto SET when finite; leave ADD + ADD ordered to preserve IEEE-754 rounding.
            if (target.op == WorldPatchOp::SET && incoming.op == WorldPatchOp::ADD) {
                const f64 a = std::get<f64>(target.value.StorageValue());
                const f64 b = std::get<f64>(incoming.value.StorageValue());
                const f64 sum = a + b;
                if (!std::isfinite(sum)) return false;
                target.value = kernel::PropertyValue(sum);
                return true;
            }
            if ((target.op == WorldPatchOp::SET || target.op == incoming.op) &&
                (incoming.op == WorldPatchOp::MIN || incoming.op == WorldPatchOp::MAX)) {
                const f64 a = std::get<f64>(target.value.StorageValue());
                const f64 b = std::get<f64>(incoming.value.StorageValue());
                target.value = kernel::PropertyValue(
                    incoming.op == WorldPatchOp::MIN ? std::min(a, b) : std::max(a, b));
                return true;
            }
            return false;
        }

        if (kind == kernel::PropertyValueKind::SIGNED_INTEGER) {
            const i64 a = std::get<i64>(target.value.StorageValue());
            const i64 b = std::get<i64>(incoming.value.StorageValue());
            if (incoming.op == WorldPatchOp::ADD &&
                (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::ADD)) {
                if ((b > 0 && a > (std::numeric_limits<i64>::max)() - b) ||
                    (b < 0 && a < (std::numeric_limits<i64>::min)() - b)) {
                    return false;
                }
                target.value = kernel::PropertyValue(a + b);
                return true;
            }
            if ((incoming.op == WorldPatchOp::BIT_OR &&
                 (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::BIT_OR)) ||
                (incoming.op == WorldPatchOp::BIT_AND &&
                 (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::BIT_AND))) {
                target.value = kernel::PropertyValue(
                    incoming.op == WorldPatchOp::BIT_OR ? (a | b) : (a & b));
                return true;
            }
            if ((incoming.op == WorldPatchOp::MIN &&
                 (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::MIN)) ||
                (incoming.op == WorldPatchOp::MAX &&
                 (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::MAX))) {
                target.value = kernel::PropertyValue(
                    incoming.op == WorldPatchOp::MIN ? std::min(a, b) : std::max(a, b));
                return true;
            }
            return false;
        }

        if (kind == kernel::PropertyValueKind::UNSIGNED_INTEGER) {
            const u64 a = std::get<u64>(target.value.StorageValue());
            const u64 b = std::get<u64>(incoming.value.StorageValue());
            if (incoming.op == WorldPatchOp::ADD &&
                (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::ADD)) {
                if (b > (std::numeric_limits<u64>::max)() - a) return false;
                target.value = kernel::PropertyValue(a + b);
                return true;
            }
            if ((incoming.op == WorldPatchOp::BIT_OR &&
                 (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::BIT_OR)) ||
                (incoming.op == WorldPatchOp::BIT_AND &&
                 (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::BIT_AND))) {
                target.value = kernel::PropertyValue(
                    incoming.op == WorldPatchOp::BIT_OR ? (a | b) : (a & b));
                return true;
            }
            if ((incoming.op == WorldPatchOp::MIN &&
                 (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::MIN)) ||
                (incoming.op == WorldPatchOp::MAX &&
                 (target.op == WorldPatchOp::SET || target.op == WorldPatchOp::MAX))) {
                target.value = kernel::PropertyValue(
                    incoming.op == WorldPatchOp::MIN ? std::min(a, b) : std::max(a, b));
                return true;
            }
            return false;
        }

        return false;
    }

    [[nodiscard]] static ErrorCode Compact(WorldPatchBatch& batch) {
        for (const auto& patch : batch.Patches()) {
            const ErrorCode err = patch.Validate();
            if (err != ErrorCode::SUCCESS) return err;
        }
        if (batch.Size() < 2) return ErrorCode::SUCCESS;

        std::vector<WorldFieldPatch> working(batch.Patches().begin(), batch.Patches().end());
        std::stable_sort(working.begin(), working.end(),
            [](const WorldFieldPatch& a, const WorldFieldPatch& b) {
                return std::tie(a.entity, a.field_id) < std::tie(b.entity, b.field_id);
            });

        std::vector<WorldFieldPatch> compacted;
        compacted.reserve(working.size());
        for (auto& incoming : working) {
            if (!compacted.empty() && compacted.back().entity == incoming.entity &&
                compacted.back().field_id == incoming.field_id &&
                TryFoldConsecutive(compacted.back(), incoming)) {
                continue;
            }
            compacted.push_back(std::move(incoming));
        }

        WorldPatchBatch candidate;
        candidate.PatchVectorMut().swap(compacted);
        candidate.RelationEffectsMut().assign(
            batch.RelationEffects().begin(), batch.RelationEffects().end());
        batch.Swap(candidate);
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] static ErrorCode MergeAndCompact(
        std::span<const WorldPatchBatch* const> sources,
        WorldPatchBatch& output
    ) {
        WorldPatchBatch candidate;
        for (const auto* src : sources) {
            if (!src) continue;
            for (const auto& p : src->Patches()) {
                const ErrorCode err = p.Validate();
                if (err != ErrorCode::SUCCESS) return err;
                if (!candidate.Push(p)) return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
            }
            for (const auto& rel : src->RelationEffects()) {
                candidate.PushRelationEffect(rel);
            }
        }
        const ErrorCode rc = Compact(candidate);
        if (rc != ErrorCode::SUCCESS) return rc;
        output.Swap(candidate);
        return ErrorCode::SUCCESS;
    }
};

} // namespace worldloom::driver
