#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/driver/patch_compaction.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace worldloom::observability {

using namespace worldloom::core;

enum class MergeActionType : u8 {
    ACTION_ACCEPT_TRUNK  = 1,
    ACTION_ACCEPT_BRANCH = 2,
    ACTION_MONOID_ADD    = 3,
    ACTION_BITWISE_OR    = 4,
    ACTION_HARD_CONFLICT = 5,
    ACTION_BITWISE_AND   = 6,
    ACTION_MIN           = 7,
    ACTION_MAX           = 8
};

enum class MergeConflictReason : u8 {
    CONFLICT_NONE            = 0,
    CONFLICT_VALUE_DIVERGE   = 1,
    CONFLICT_DELETE_MODIFY   = 2,
    CONFLICT_TYPE_MISMATCH   = 3,
    CONFLICT_NONFINITE       = 4,
    CONFLICT_OVERFLOW        = 5,
    CONFLICT_RELATION_UNIQUE = 6
};

enum class SemanticMergeStatus : u8 {
    SUCCESS       = 0,
    CONFLICT      = 1,
    INVALID_INPUT = 2
};

struct WorldMergeOptions {
    std::set<u32> monoid_add_fields;
    bool allow_concurrent_entity_creation = true;
};

struct WorldMergeConflict {
    kernel::PersistentIdentity entity{};
    u32 field_id = 0;
    kernel::RelationIdentity relation_id{};
    MergeConflictReason reason = MergeConflictReason::CONFLICT_NONE;
    std::string detail;
};

struct WorldCheckpointMergeResult {
    SemanticMergeStatus status = SemanticMergeStatus::SUCCESS;
    ErrorCode error_code = ErrorCode::SUCCESS;
    u32 auto_resolved_count = 0;
    std::vector<WorldMergeConflict> conflicts;
    std::vector<kernel::StateMutation> merged_mutations;
    std::vector<kernel::RelationEffect> merged_relation_effects;
    std::optional<kernel::WorldCheckpoint> merged_checkpoint;
};

struct WorldMergedFieldPatch {
    driver::WorldFieldPatch patch;
    MergeActionType action = MergeActionType::ACTION_ACCEPT_TRUNK;
    MergeConflictReason conflict = MergeConflictReason::CONFLICT_NONE;
};

struct WorldPatchMergeResult {
    SemanticMergeStatus status = SemanticMergeStatus::SUCCESS;
    ErrorCode error_code = ErrorCode::SUCCESS;
    u32 auto_resolved_count = 0;
    u32 hard_conflict_count = 0;
    std::vector<WorldMergedFieldPatch> items;
    driver::WorldPatchBatch merged_batch;
};

struct JsonValueMergeConflict {
    std::string json_pointer;
    MergeConflictReason reason = MergeConflictReason::CONFLICT_NONE;
    std::string detail;
};

struct JsonValueMergeResult {
    SemanticMergeStatus status = SemanticMergeStatus::SUCCESS;
    ErrorCode error_code = ErrorCode::SUCCESS;
    u32 auto_resolved_count = 0;
    std::vector<JsonValueMergeConflict> conflicts;
    std::optional<core::Value> merged;
};

/**
 * @brief Semantic 3-way merger converged directly onto WorldCheckpoint, StateMutation,
 *        RelationState (with RelationModel validation), and driver::WorldPatchBatch.
 */
class WorldThreeWayMerger {
public:
    [[nodiscard]] static WorldCheckpointMergeResult MergeCheckpoints(
        const kernel::WorldCheckpoint& base,
        const kernel::WorldCheckpoint& trunk,
        const kernel::WorldCheckpoint& branch,
        const WorldMergeOptions& opts = {}
    ) {
        WorldCheckpointMergeResult res;
        if (base.address.world_id != trunk.address.world_id ||
            base.address.world_id != branch.address.world_id ||
            base.profile != trunk.profile || base.profile != branch.profile) {
            res.status = SemanticMergeStatus::INVALID_INPUT;
            res.error_code = ErrorCode::ERR_MERGE_INPUT_INVALID;
            return res;
        }

        kernel::WorldCheckpoint merged = trunk;
        merged.revision = std::max(trunk.revision, branch.revision) + 1;
        merged.time = std::max(trunk.time, branch.time);
        merged.next_identity = std::max(trunk.next_identity, branch.next_identity);
        merged.next_action_id = std::max(trunk.next_action_id, branch.next_action_id);
        merged.next_event_id = std::max(trunk.next_event_id, branch.next_event_id);

        std::set<kernel::PersistentIdentity> all_entities;
        for (const auto& [id, _] : base.entities) all_entities.insert(id);
        for (const auto& [id, _] : trunk.entities) all_entities.insert(id);
        for (const auto& [id, _] : branch.entities) all_entities.insert(id);

        for (const auto& entity_id : all_entities) {
            const auto b_it = base.entities.find(entity_id);
            const auto t_it = trunk.entities.find(entity_id);
            const auto r_it = branch.entities.find(entity_id);

            const auto* b_ent = (b_it == base.entities.end()) ? nullptr : &b_it->second;
            const auto* t_ent = (t_it == trunk.entities.end()) ? nullptr : &t_it->second;
            const auto* r_ent = (r_it == branch.entities.end()) ? nullptr : &r_it->second;

            // Both identical -> keep
            if (OptionalEntityEq(t_ent, r_ent)) {
                if (t_ent) merged.entities[entity_id] = *t_ent;
                else merged.entities.erase(entity_id);
                continue;
            }
            // Only branch changed -> adopt branch
            if (OptionalEntityEq(t_ent, b_ent)) {
                if (r_ent) {
                    merged.entities[entity_id] = *r_ent;
                    EmitFieldDiffMutations(entity_id, b_ent ? &b_ent->fields : nullptr,
                        r_ent->fields, res.merged_mutations);
                } else {
                    merged.entities.erase(entity_id);
                }
                ++res.auto_resolved_count;
                continue;
            }
            // Only trunk changed -> keep trunk
            if (OptionalEntityEq(r_ent, b_ent)) {
                ++res.auto_resolved_count;
                continue;
            }
            // One deleted, one modified -> delete/modify hard conflict
            if ((t_ent == nullptr) != (r_ent == nullptr)) {
                res.conflicts.push_back(WorldMergeConflict{
                    entity_id, 0, {}, MergeConflictReason::CONFLICT_DELETE_MODIFY,
                    "entity deleted on one branch and modified on the other"});
                continue;
            }
            // Both created with same ID without common base: check policy
            if (b_ent == nullptr && !opts.allow_concurrent_entity_creation) {
                res.conflicts.push_back(WorldMergeConflict{
                    entity_id, 0, {}, MergeConflictReason::CONFLICT_VALUE_DIVERGE,
                    "concurrent entity creation with same identity"});
                continue;
            }

            // Merge per-field within the entity
            kernel::EntityState merged_ent = *t_ent;
            std::set<u32> all_fields;
            if (b_ent) for (const auto& [fid, _] : b_ent->fields) all_fields.insert(fid);
            for (const auto& [fid, _] : t_ent->fields) all_fields.insert(fid);
            for (const auto& [fid, _] : r_ent->fields) all_fields.insert(fid);

            for (const u32 fid : all_fields) {
                const auto* bf = FindField(b_ent, fid);
                const auto* tf = FindField(t_ent, fid);
                const auto* rf = FindField(r_ent, fid);
                if (OptionalPropEq(tf, rf)) continue;
                if (OptionalPropEq(tf, bf)) {
                    if (rf) {
                        merged_ent.fields[fid] = *rf;
                        res.merged_mutations.push_back({entity_id, fid, kernel::MutationOp::SET, *rf});
                    } else {
                        merged_ent.fields.erase(fid);
                    }
                    ++res.auto_resolved_count;
                    continue;
                }
                if (OptionalPropEq(rf, bf)) {
                    ++res.auto_resolved_count;
                    continue;
                }
                if (bf && tf && rf && opts.monoid_add_fields.contains(fid)) {
                    kernel::PropertyValue sum_val;
                    const auto m_reason = TryMonoidDeltaMerge(*bf, *tf, *rf, sum_val);
                    if (m_reason == MergeConflictReason::CONFLICT_NONE) {
                        merged_ent.fields[fid] = sum_val;
                        res.merged_mutations.push_back({entity_id, fid, kernel::MutationOp::SET, sum_val});
                        ++res.auto_resolved_count;
                        continue;
                    }
                    res.conflicts.push_back(WorldMergeConflict{
                        entity_id, fid, {}, m_reason, "monoid numeric merge failed"});
                    continue;
                }
                if (!tf || !rf) {
                    res.conflicts.push_back(WorldMergeConflict{
                        entity_id, fid, {}, MergeConflictReason::CONFLICT_DELETE_MODIFY,
                        "field removed on one branch and modified on the other"});
                } else if (tf->Kind() != rf->Kind()) {
                    res.conflicts.push_back(WorldMergeConflict{
                        entity_id, fid, {}, MergeConflictReason::CONFLICT_TYPE_MISMATCH,
                        "divergent property value kinds"});
                } else {
                    res.conflicts.push_back(WorldMergeConflict{
                        entity_id, fid, {}, MergeConflictReason::CONFLICT_VALUE_DIVERGE,
                        "divergent field modifications"});
                }
            }
            merged.entities[entity_id] = std::move(merged_ent);
        }

        // Merge RelationState when running in RELATIONS profile
        if (base.profile == kernel::WorldRuntimeProfile::RELATIONS &&
            base.relations.IsPresent() && trunk.relations.IsPresent() && branch.relations.IsPresent()) {
            const auto& b_rel = *base.relations.Get();
            const auto& t_rel = *trunk.relations.Get();
            const auto& r_rel = *branch.relations.Get();
            kernel::RelationState m_rel = t_rel;
            m_rel.next_relation_id = std::max(t_rel.next_relation_id, r_rel.next_relation_id);

            for (const auto& [rid, r_fact] : r_rel.facts) {
                const auto b_it = b_rel.facts.find(rid);
                const auto t_it = t_rel.facts.find(rid);
                const bool in_base = (b_it != b_rel.facts.end());
                const bool in_trunk = (t_it != t_rel.facts.end());

                if (!in_base && !in_trunk) {
                    m_rel.facts.emplace(rid, r_fact);
                    res.merged_relation_effects.push_back(
                        {kernel::RelationEffectKind::CREATE, rid, r_fact.spec});
                    ++res.auto_resolved_count;
                } else if (in_base && in_trunk && t_it->second == b_it->second && !(r_fact == b_it->second)) {
                    m_rel.facts[rid] = r_fact;
                    if (r_fact.closed.has_value() && !b_it->second.closed.has_value()) {
                        res.merged_relation_effects.push_back(
                            {kernel::RelationEffectKind::CLOSE, rid, r_fact.spec});
                    }
                    ++res.auto_resolved_count;
                } else if (in_trunk && !(t_it->second == r_fact) &&
                           (!in_base || !(t_it->second == b_it->second))) {
                    res.conflicts.push_back(WorldMergeConflict{
                        {}, 0, rid, MergeConflictReason::CONFLICT_VALUE_DIVERGE,
                        "concurrent relation modification"});
                }
            }
            std::string rel_err;
            const ErrorCode val_code = kernel::RelationModel::ValidateState(
                m_rel, merged.entities, merged.address, merged.revision, merged.time, &rel_err);
            if (val_code != ErrorCode::SUCCESS) {
                res.conflicts.push_back(WorldMergeConflict{
                    {}, 0, {}, MergeConflictReason::CONFLICT_RELATION_UNIQUE, rel_err});
            } else {
                merged.relations = kernel::RelationSection(m_rel);
            }
        }

        if (!res.conflicts.empty()) {
            res.status = SemanticMergeStatus::CONFLICT;
            res.error_code = ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT;
            return res;
        }
        res.merged_checkpoint = std::move(merged);
        return res;
    }

    [[nodiscard]] static WorldPatchMergeResult MergePatchBatches(
        const driver::WorldPatchBatch& trunk_batch,
        const driver::WorldPatchBatch& branch_batch
    ) {
        WorldPatchMergeResult res;
        driver::WorldPatchBatch t_comp = trunk_batch;
        driver::WorldPatchBatch b_comp = branch_batch;
        if (driver::WorldPatchCompactor::Compact(t_comp) != ErrorCode::SUCCESS ||
            driver::WorldPatchCompactor::Compact(b_comp) != ErrorCode::SUCCESS) {
            res.status = SemanticMergeStatus::INVALID_INPUT;
            res.error_code = ErrorCode::ERR_MERGE_INPUT_INVALID;
            return res;
        }

        const auto t_span = t_comp.Patches();
        const auto b_span = b_comp.Patches();
        usize ti = 0, bi = 0;

        auto key_of = [](const driver::WorldFieldPatch& p) {
            return std::tie(p.entity, p.field_id);
        };

        while (ti < t_span.size() || bi < b_span.size()) {
            const bool take_t = (bi == b_span.size()) ||
                (ti < t_span.size() && key_of(t_span[ti]) < key_of(b_span[bi]));
            const bool take_b = (ti == t_span.size()) ||
                (bi < b_span.size() && key_of(b_span[bi]) < key_of(t_span[ti]));

            if (take_t) {
                res.items.push_back({t_span[ti], MergeActionType::ACTION_ACCEPT_TRUNK, MergeConflictReason::CONFLICT_NONE});
                static_cast<void>(res.merged_batch.Push(t_span[ti]));
                ++res.auto_resolved_count;
                ++ti;
            } else if (take_b) {
                res.items.push_back({b_span[bi], MergeActionType::ACTION_ACCEPT_BRANCH, MergeConflictReason::CONFLICT_NONE});
                static_cast<void>(res.merged_batch.Push(b_span[bi]));
                ++res.auto_resolved_count;
                ++bi;
            } else {
                const auto& tp = t_span[ti];
                const auto& bp = b_span[bi];
                if (tp == bp && tp.op != driver::WorldPatchOp::ADD) {
                    res.items.push_back({tp, MergeActionType::ACTION_ACCEPT_TRUNK, MergeConflictReason::CONFLICT_NONE});
                    static_cast<void>(res.merged_batch.Push(tp));
                    ++res.auto_resolved_count;
                } else if (tp.value.Kind() != bp.value.Kind()) {
                    res.items.push_back({tp, MergeActionType::ACTION_HARD_CONFLICT, MergeConflictReason::CONFLICT_TYPE_MISMATCH});
                    ++res.hard_conflict_count;
                } else {
                    driver::WorldFieldPatch folded = tp;
                    if (tp.op != driver::WorldPatchOp::SET && bp.op == tp.op &&
                        FoldSymmetricOp(folded, bp)) {
                        const MergeActionType act = tp.op == driver::WorldPatchOp::ADD
                            ? MergeActionType::ACTION_MONOID_ADD
                            : tp.op == driver::WorldPatchOp::BIT_OR
                            ? MergeActionType::ACTION_BITWISE_OR
                            : tp.op == driver::WorldPatchOp::BIT_AND
                            ? MergeActionType::ACTION_BITWISE_AND
                            : tp.op == driver::WorldPatchOp::MIN
                            ? MergeActionType::ACTION_MIN
                            : MergeActionType::ACTION_MAX;
                        res.items.push_back({folded, act, MergeConflictReason::CONFLICT_NONE});
                        static_cast<void>(res.merged_batch.Push(folded));
                        ++res.auto_resolved_count;
                    } else {
                        res.items.push_back({tp, MergeActionType::ACTION_HARD_CONFLICT, MergeConflictReason::CONFLICT_VALUE_DIVERGE});
                        ++res.hard_conflict_count;
                    }
                }
                ++ti;
                ++bi;
            }
        }

        if (res.hard_conflict_count > 0) {
            res.status = SemanticMergeStatus::CONFLICT;
            res.error_code = ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT;
        }
        return res;
    }

    [[nodiscard]] static JsonValueMergeResult MergeJsonValues(
        const core::Value& base,
        const core::Value& trunk,
        const core::Value& branch,
        const std::map<std::string,bool>& selections={}
    ) {
        JsonValueMergeResult res;
        core::Value merged_val;
        MergeJsonNode("",&base,&trunk,&branch,merged_val,res,selections);
        if (!res.conflicts.empty()) {
            res.status = SemanticMergeStatus::CONFLICT;
            res.error_code = ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT;
            res.merged.reset();
            return res;
        }
        res.merged = std::move(merged_val);
        return res;
    }

private:
    [[nodiscard]] static std::string EscapeJsonPointerToken(std::string_view token) {
        std::string out;
        out.reserve(token.size());
        for (const char c : token) {
            if (c == '~') out += "~0";
            else if (c == '/') out += "~1";
            else out.push_back(c);
        }
        return out;
    }

    [[nodiscard]] static bool OptionalJsonEq(const core::Value* a, const core::Value* b) noexcept {
        if (a == nullptr && b == nullptr) return true;
        if (a == nullptr || b == nullptr) return false;
        return *a == *b;
    }

    [[nodiscard]] static const core::Value* FindObjectMember(
        const core::Value::Object* obj,
        const std::string& key
    ) noexcept {
        if (!obj) return nullptr;
        for (const auto& [k, v] : *obj) {
            if (k == key) return &v;
        }
        return nullptr;
    }

    static void MergeJsonNode(
        const std::string& path,
        const core::Value* base,
        const core::Value* trunk,
        const core::Value* branch,
        core::Value& out,
        JsonValueMergeResult& res,
        const std::map<std::string,bool>& selections
    ) {
        if (const auto choice=selections.find(path.empty()?"/":path);choice!=selections.end()) {
            if (const auto* selected=choice->second ? branch : trunk) out=*selected;
            return;
        }
        if (OptionalJsonEq(trunk, branch)) {
            if (trunk) out = *trunk;
            return;
        }
        if (OptionalJsonEq(trunk, base)) {
            if (branch) out = *branch;
            ++res.auto_resolved_count;
            return;
        }
        if (OptionalJsonEq(branch, base)) {
            if (trunk) out = *trunk;
            ++res.auto_resolved_count;
            return;
        }
        if (trunk == nullptr || branch == nullptr) {
            res.conflicts.push_back(JsonValueMergeConflict{
                path.empty() ? "/" : path,
                MergeConflictReason::CONFLICT_DELETE_MODIFY,
                "field deleted on one branch and modified on the other"});
            return;
        }
        const auto* t_obj = std::get_if<core::Value::Object>(&trunk->data);
        const auto* r_obj = std::get_if<core::Value::Object>(&branch->data);
        if (t_obj != nullptr && r_obj != nullptr) {
            const auto* b_obj = base ? std::get_if<core::Value::Object>(&base->data) : nullptr;
            std::set<std::string> keys;
            if (b_obj) for (const auto& [k, _] : *b_obj) keys.insert(k);
            for (const auto& [k, _] : *t_obj) keys.insert(k);
            for (const auto& [k, _] : *r_obj) keys.insert(k);

            core::Value::Object merged_obj;
            merged_obj.reserve(keys.size());
            for (const auto& k : keys) {
                const auto* bv = FindObjectMember(b_obj, k);
                const auto* tv = FindObjectMember(t_obj, k);
                const auto* rv = FindObjectMember(r_obj, k);
                const std::string child_path = path + "/" + EscapeJsonPointerToken(k);
                if (const auto decision=selections.find(child_path);decision!=selections.end()) {
                    if (const auto* selected=decision->second ? rv : tv) merged_obj.emplace_back(k,*selected);
                    continue;
                }
                if (OptionalJsonEq(tv, rv)) {
                    if (tv) merged_obj.emplace_back(k, *tv);
                    continue;
                }
                if (OptionalJsonEq(tv, bv)) {
                    if (rv) merged_obj.emplace_back(k, *rv);
                    ++res.auto_resolved_count;
                    continue;
                }
                if (OptionalJsonEq(rv, bv)) {
                    if (tv) merged_obj.emplace_back(k, *tv);
                    ++res.auto_resolved_count;
                    continue;
                }
                if (tv == nullptr || rv == nullptr) {
                    res.conflicts.push_back(JsonValueMergeConflict{
                        child_path,
                        MergeConflictReason::CONFLICT_DELETE_MODIFY,
                        "key removed on one branch and modified on the other"});
                    continue;
                }
                core::Value child_merged;
                const std::size_t before_conflicts = res.conflicts.size();
                MergeJsonNode(child_path,bv,tv,rv,child_merged,res,selections);
                if (res.conflicts.size() == before_conflicts) {
                    merged_obj.emplace_back(k, std::move(child_merged));
                }
            }
            out = core::Value(std::move(merged_obj));
            return;
        }
        const auto* original=base ? std::get_if<core::Value::Array>(&base->data) : nullptr;
        const auto* left=std::get_if<core::Value::Array>(&trunk->data);
        const auto* right=std::get_if<core::Value::Array>(&branch->data);
        if (original && left && right && original->size()==left->size() && original->size()==right->size()) {
            // An ordered record may be compared by position only while its identity is stable.
            for (std::size_t i=0;i<original->size();++i) {
                const auto& anchor=original->at(i);
                if (!std::holds_alternative<core::Value::Object>(anchor.data)) continue;
                for (const auto* key:{"id","field_id","entity_id","rule_id","name"}) {
                    const auto* id=core::Member(anchor,key);
                    if (!id) continue;
                    if (!OptionalJsonEq(id,core::Member(left->at(i),key)) || !OptionalJsonEq(id,core::Member(right->at(i),key))) {
                        res.conflicts.push_back({path.empty()?"/":path,MergeConflictReason::CONFLICT_VALUE_DIVERGE,
                            "Ordered item identities differ"});
                        return;
                    }
                    break;
                }
            }
            core::Value::Array merged(original->size());
            for (std::size_t i=0;i<original->size();++i)
                MergeJsonNode(path+"/"+std::to_string(i),&original->at(i),&left->at(i),&right->at(i),
                              merged[i],res,selections);
            out=core::Value(std::move(merged));
            return;
        }
        const auto reason = (trunk->data.index() != branch->data.index())
            ? MergeConflictReason::CONFLICT_TYPE_MISMATCH
            : MergeConflictReason::CONFLICT_VALUE_DIVERGE;
        res.conflicts.push_back(JsonValueMergeConflict{
            path.empty() ? "/" : path,
            reason,
            reason == MergeConflictReason::CONFLICT_TYPE_MISMATCH
                ? "divergent JSON value types"
                : "divergent value modifications"});
    }
    [[nodiscard]] static bool OptionalEntityEq(
        const kernel::EntityState* a, const kernel::EntityState* b
    ) noexcept {
        if (a == nullptr && b == nullptr) return true;
        if (a == nullptr || b == nullptr) return false;
        return *a == *b;
    }

    [[nodiscard]] static const kernel::PropertyValue* FindField(
        const kernel::EntityState* ent, u32 field_id
    ) noexcept {
        if (!ent) return nullptr;
        const auto it = ent->fields.find(field_id);
        return it == ent->fields.end() ? nullptr : &it->second;
    }

    [[nodiscard]] static bool OptionalPropEq(
        const kernel::PropertyValue* a, const kernel::PropertyValue* b
    ) noexcept {
        if (a == nullptr && b == nullptr) return true;
        if (a == nullptr || b == nullptr) return false;
        return *a == *b;
    }

    static void EmitFieldDiffMutations(
        kernel::PersistentIdentity entity,
        const std::map<u32, kernel::PropertyValue>* base_fields,
        const std::map<u32, kernel::PropertyValue>& target_fields,
        std::vector<kernel::StateMutation>& out
    ) {
        for (const auto& [fid, val] : target_fields) {
            if (base_fields) {
                const auto it = base_fields->find(fid);
                if (it != base_fields->end() && it->second == val) continue;
            }
            out.push_back(kernel::StateMutation{entity, fid, kernel::MutationOp::SET, val});
        }
    }

    [[nodiscard]] static MergeConflictReason TryMonoidDeltaMerge(
        const kernel::PropertyValue& base_v,
        const kernel::PropertyValue& trunk_v,
        const kernel::PropertyValue& branch_v,
        kernel::PropertyValue& out
    ) noexcept {
        if (base_v.Kind() != trunk_v.Kind() || base_v.Kind() != branch_v.Kind()) {
            return MergeConflictReason::CONFLICT_TYPE_MISMATCH;
        }
        switch (base_v.Kind()) {
            case kernel::PropertyValueKind::SIGNED_INTEGER: {
                const i64 b = std::get<i64>(base_v.StorageValue());
                const i64 t = std::get<i64>(trunk_v.StorageValue());
                const i64 r = std::get<i64>(branch_v.StorageValue());
                const i64 mn = (std::numeric_limits<i64>::min)();
                const i64 mx = (std::numeric_limits<i64>::max)();
                if ((b < 0 && t > mx + b) || (b > 0 && t < mn + b) ||
                    (b < 0 && r > mx + b) || (b > 0 && r < mn + b)) {
                    return MergeConflictReason::CONFLICT_OVERFLOW;
                }
                const i64 dt = t - b;
                const i64 dr = r - b;
                if ((dr > 0 && t > mx - dr) || (dr < 0 && t < mn - dr) ||
                    (dt > 0 && r > mx - dt) || (dt < 0 && r < mn - dt)) {
                    return MergeConflictReason::CONFLICT_OVERFLOW;
                }
                out = kernel::PropertyValue(static_cast<i64>(t + dr));
                return MergeConflictReason::CONFLICT_NONE;
            }
            case kernel::PropertyValueKind::REAL: {
                const f64 b = std::get<f64>(base_v.StorageValue());
                const f64 t = std::get<f64>(trunk_v.StorageValue());
                const f64 r = std::get<f64>(branch_v.StorageValue());
                const f64 merged = t + (r - b);
                if (!std::isfinite(merged)) return MergeConflictReason::CONFLICT_NONFINITE;
                out = kernel::PropertyValue(merged);
                return MergeConflictReason::CONFLICT_NONE;
            }
            default:
                return MergeConflictReason::CONFLICT_VALUE_DIVERGE;
        }
    }

    [[nodiscard]] static bool FoldSymmetricOp(
        driver::WorldFieldPatch& target,
        const driver::WorldFieldPatch& other
    ) noexcept {
        if (target.op == driver::WorldPatchOp::ADD) {
            if (target.value.Kind() == kernel::PropertyValueKind::REAL) {
                const f64 a = std::get<f64>(target.value.StorageValue());
                const f64 b = std::get<f64>(other.value.StorageValue());
                const f64 s = a + b;
                if (!std::isfinite(s)) return false;
                target.value = kernel::PropertyValue(s);
                return true;
            }
            return driver::WorldPatchCompactor::TryFoldConsecutive(target, other);
        }
        return driver::WorldPatchCompactor::TryFoldConsecutive(target, other);
    }
};

} // namespace worldloom::observability
