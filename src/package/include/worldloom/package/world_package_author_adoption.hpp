#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/kernel/wal_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/package/world_package_author_evidence.hpp>

#include <algorithm>
#include <bit>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

// DS3-PACK-04/07、TIME-09：在当前正式边界重新提交完整证据请求。
// 不用字段补丁覆盖历史；解释差异与正式状态采用分别交付。
namespace worldloom::package {
using worldloom::core::ErrorCode;
using worldloom::core::i64;
using worldloom::core::u8;
using worldloom::core::u16;
using worldloom::core::u32;
using worldloom::core::u64;
using worldloom::kernel::ActionId;
using worldloom::kernel::ActionReceipt;
using worldloom::kernel::ActionRequest;
using worldloom::kernel::ActionState;
using worldloom::kernel::AtomicComponentPatch;
using worldloom::kernel::PatchDataType;
using worldloom::kernel::PatchOpCode;
using worldloom::kernel::PropertyValue;
using worldloom::kernel::PropertyValueKind;
using worldloom::kernel::RequestKind;
using worldloom::kernel::WorldAdoptionBoundary;
using worldloom::kernel::WorldCheckpoint;
using worldloom::kernel::WorldCheckpointMigration;
using worldloom::kernel::WorldRuntime;
using worldloom::kernel::WorldSnapshot;

enum class WorldPackageAuthorAdoptionPatchMapping : u8 { MAPPED = 1, UNMAPPABLE = 2 };

// 只注册规则，不能创建实体或提交行动。修改权威状态或抛出均拒绝候选。
using WorldPackageAuthorAdoptionRuleInstaller = std::function<ErrorCode(
    WorldRuntime&, const std::vector<std::string>&, std::string*)>;

// 宿主按计划执行真实查询，读取已验证候选。非空验收列表必须提供该入口。
using WorldPackageAuthorAdoptionAcceptance = std::function<ErrorCode(
    const WorldRuntime&, const std::vector<std::string>&, std::string*)>;

// 标量诊断使用局部身份表和合成代际 1；运行时查询使用原实体句柄。
struct WorldPackageAuthorAdoptionPatchSet {
    std::vector<AtomicComponentPatch> patches = std::vector<AtomicComponentPatch>(0);
    std::map<u64, u32> identity_to_slot;
    std::map<u16, u32> component_to_field;
    std::map<u16, bool> component_is_signed;
    u16 next_component_type_id = 1;

    void Swap(WorldPackageAuthorAdoptionPatchSet& other) noexcept {
        patches.swap(other.patches);
        identity_to_slot.swap(other.identity_to_slot);
        component_to_field.swap(other.component_to_field);
        component_is_signed.swap(other.component_is_signed);
        std::swap(next_component_type_id, other.next_component_type_id);
    }

    [[nodiscard]] u32 AllocateSlot(u64 identity) {
        if (identity == 0) return 0;
        if (const auto it = identity_to_slot.find(identity); it != identity_to_slot.end()) return it->second;
        u32 max_slot = 0;
        for (const auto& [id, slot] : identity_to_slot) { (void)id; max_slot = std::max(slot, max_slot); }
        if (max_slot == std::numeric_limits<u32>::max()) return 0;
        const u32 slot = max_slot + 1;
        identity_to_slot.emplace(identity, slot);
        return slot;
    }

    [[nodiscard]] u16 AllocateComponent(u32 field, bool is_signed) {
        if (field == 0) return 0;
        for (const auto& [component, id] : component_to_field) {
            const auto kind = component_is_signed.find(component);
            if (id == field && kind != component_is_signed.end() && kind->second == is_signed) return component;
        }
        if (next_component_type_id == 0 || component_to_field.contains(next_component_type_id)) return 0;
        const u16 component = next_component_type_id;
        component_to_field.emplace(component, field);
        component_is_signed.emplace(component, is_signed);
        next_component_type_id = component == std::numeric_limits<u16>::max() ? 0 : static_cast<u16>(component + 1);
        return component;
    }
};

struct WorldPackageAuthorAdoptionInput {
    const WorldPackageAuthorEvidence* evidence = nullptr;
    const WorldCheckpoint* trunk_checkpoint = nullptr;
    WorldRuntime* trunk_runtime = nullptr;
    // 只借用同版本规则模板；可与 trunk 相同，不在此实例执行行动。
    WorldRuntime* fork_source_runtime = nullptr;
    WorldPackageAuthorAdoptionRuleInstaller rule_installer;
    const WorldCheckpointMigration* migration = nullptr;
    // 版本变化时必须重新按目标定义注册完整规则，包括继续存在的待办行动规则。
    WorldPackageAuthorAdoptionRuleInstaller target_rule_installer;
    // 来自宿主已锁定发布/依赖的可信身份，不能直接从待采用证据回填以跳过校验。
    u64 expected_release_fingerprint = 0;
    u64 expected_lock_fingerprint = 0;
    WorldPackageAuthorAdoptionAcceptance acceptance;
};

struct WorldPackageAuthorAdoptionOutput {
    // 兼容旧诊断字段。trunk 无差异；仅完整可表示时提供标量投影。
    std::vector<AtomicComponentPatch> trunk_patches = std::vector<AtomicComponentPatch>(0);
    std::vector<AtomicComponentPatch> fork_patches = std::vector<AtomicComponentPatch>(0);
    std::vector<AtomicComponentPatch> merged_patches = std::vector<AtomicComponentPatch>(0);
    WorldCheckpoint migrated_checkpoint;
    u64 fork_revision_before = 0;
    u64 fork_revision_after = 0;
    u64 merge_conflict_count = 0;
    std::string diagnostics = std::string(0, '\0');
    std::vector<WorldPackageFieldDiff> typed_diffs = std::vector<WorldPackageFieldDiff>(0);
    std::vector<ActionRequest> adopted_requests = std::vector<ActionRequest>(0);
    WorldPackageAuthorAdoptionPatchSet patch_set;
    bool scalar_projection_complete = false;
    WorldAdoptionBoundary source_boundary;
    std::shared_ptr<WorldRuntime> prepared_runtime;

    // 所有候选成员均准备完成后共同交付。检查点的可抛复制不能发生在
    // 已交付部分字段之后；失败诊断仍由外层单独尽力更新。
    void Swap(WorldPackageAuthorAdoptionOutput& other) noexcept {
        using std::swap;
        trunk_patches.swap(other.trunk_patches);
        fork_patches.swap(other.fork_patches);
        merged_patches.swap(other.merged_patches);
        migrated_checkpoint.Swap(other.migrated_checkpoint);
        swap(fork_revision_before, other.fork_revision_before);
        swap(fork_revision_after, other.fork_revision_after);
        swap(merge_conflict_count, other.merge_conflict_count);
        diagnostics.swap(other.diagnostics);
        typed_diffs.swap(other.typed_diffs);
        adopted_requests.swap(other.adopted_requests);
        patch_set.Swap(other.patch_set);
        swap(scalar_projection_complete, other.scalar_projection_complete);
        source_boundary.checkpoint.Swap(other.source_boundary.checkpoint);
        swap(source_boundary.binding_generation, other.source_boundary.binding_generation);
        swap(source_boundary.owner, other.source_boundary.owner);
        prepared_runtime.swap(other.prepared_runtime);
    }
};

namespace detail {
[[nodiscard]] inline ErrorCode AdoptionFail(ErrorCode code, const char* message, std::string* error) {
    if (error) *error = message;
    return code;
}

[[nodiscard]] inline bool MapPropertyValue(const PropertyValue& value, AtomicComponentPatch* patch, std::string* error) {
    switch (value.Kind()) {
        case PropertyValueKind::BOOLEAN:
            patch->data_type = PatchDataType::TYPE_U8;
            patch->payload_value.val_u8 = std::get<bool>(value.StorageValue()) ? 1 : 0; return true;
        case PropertyValueKind::SIGNED_INTEGER:
            patch->data_type = PatchDataType::TYPE_U64;
            patch->payload_value.val_u64 = std::bit_cast<u64>(std::get<i64>(value.StorageValue())); return true;
        case PropertyValueKind::UNSIGNED_INTEGER:
            patch->data_type = PatchDataType::TYPE_U64;
            patch->payload_value.val_u64 = std::get<u64>(value.StorageValue()); return true;
        case PropertyValueKind::REAL:
            if (!std::isfinite(std::get<worldloom::core::f64>(value.StorageValue()))) break;
            patch->data_type = PatchDataType::TYPE_F64;
            patch->payload_value.val_f64 = std::get<worldloom::core::f64>(value.StorageValue()); return true;
        default: break;
    }
    if (error) *error = "标量补丁不能表示该字段类型或非有限值";
    return false;
}

[[nodiscard]] inline WorldSnapshot SnapshotFromCheckpointEntities(const WorldCheckpoint& checkpoint) {
    return {checkpoint.address, checkpoint.time_domain, checkpoint.revision, checkpoint.time,
        checkpoint.entities, checkpoint.profile, checkpoint.relations, checkpoint.branch};
}

[[nodiscard]] inline ErrorCode InstallAdoptionRules(WorldRuntime& candidate,
    const WorldPackageAuthorAdoptionRuleInstaller& installer,
    const std::vector<std::string>& ids, std::string* error) {
    if (!installer) return ErrorCode::SUCCESS;
    const auto before = candidate.ExportCheckpoint();
    const auto code = installer(candidate, ids, error);
    if (code != ErrorCode::SUCCESS) return code;
    if (candidate.ExportCheckpoint() != before) {
        return AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED,
            "规则安装器修改了候选权威状态", error);
    }
    return ErrorCode::SUCCESS;
}

[[nodiscard]] inline bool SameActionSubject(const ActionRequest& lhs, const ActionRequest& rhs) {
    return lhs.actor == rhs.actor && lhs.target == rhs.target && lhs.rule_id == rhs.rule_id &&
        lhs.parameters == rhs.parameters;
}

// 重提交只重绑正式地址、修订前置和长行动身份；完整来源请求保留在证据中。
// 缓存命中必须匹配实际意图，不能为了重试忽略参数或阶段变化。
[[nodiscard]] inline ErrorCode ReplayEvidence(const WorldPackageAuthorEvidence& evidence,
    WorldRuntime& candidate, std::vector<ActionRequest>* delivered, std::string* error) {
    std::map<ActionId, ActionId> action_ids;
    delivered->reserve(evidence.actions.size());
    for (const auto& action : evidence.actions) {
        ActionRequest request = action.request;
        request.address = candidate.GetAddress();
        request.expected_revision = 0;
        if (action.request_kind == RequestKind::ADVANCE_LONG_ACTION) {
            const auto mapped = action_ids.find(request.action_id);
            if (mapped != action_ids.end()) request.action_id = mapped->second;
            else {
                const auto existing = candidate.GetAction(request.action_id);
                if (!existing || !SameActionSubject(request, existing->request)) {
                    return AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED,
                        "待推进长行动缺少对应的正式身份", error);
                }
            }
        }
        // 旧已采用缓存可能具有显式修订。校验真实意图后沿用其原修订去重。
        const auto checkpoint = candidate.ExportCheckpoint();
        if (const auto cached = checkpoint.receipts.find(request.request_id); cached != checkpoint.receipts.end()) {
            auto key = detail::EvidenceRuntimeKey(action.request_kind, request);
            key.expected_revision = cached->second.request.expected_revision;
            if (cached->second.kind != action.request_kind || key != cached->second.request) {
                return AdoptionFail(ErrorCode::ERR_WORLD_REQUEST_CONFLICT,
                    "已采用请求键与证据请求意图不同", error);
            }
            request.expected_revision = cached->second.request.expected_revision;
        }
        ActionReceipt receipt;
        switch (action.request_kind) {
            case RequestKind::SUBMIT_ACTION: receipt = candidate.SubmitAction(request); break;
            case RequestKind::START_LONG_ACTION: receipt = candidate.StartLongAction(request); break;
            case RequestKind::ADVANCE_LONG_ACTION:
                receipt = candidate.AdvanceLongAction(request.action_id, request.requested_state,
                    request.at_time, request.request_id); break;
            default: return ErrorCode::ERR_WORLD_ACTION_INVALID;
        }
        const bool explicit_terminal = action.request_kind == RequestKind::ADVANCE_LONG_ACTION &&
            receipt.state == request.requested_state;
        if (!receipt.Succeeded() || (!explicit_terminal && (receipt.state == ActionState::REJECTED ||
            receipt.state == ActionState::FAILED || receipt.state == ActionState::EXPIRED))) {
            if (error) *error = "证据行动未被当前正式规则接受：" + receipt.reason;
            return receipt.Succeeded() ? ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED : receipt.error_code;
        }
        if (action.request_kind != RequestKind::ADVANCE_LONG_ACTION) action_ids[action.action_id] = receipt.action_id;
        delivered->push_back(request);
    }
    for (const auto& pending : evidence.pending_actions) {
        const auto mapped = action_ids.find(pending.action_id);
        const auto id = mapped == action_ids.end() ? pending.action_id : mapped->second;
        if (!candidate.ExportCheckpoint().active_actions.contains(id)) {
            return AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED,
                "证据待办行动没有对应的活动长行动", error);
        }
    }
    return ErrorCode::SUCCESS;
}
} // namespace detail

// 标量诊断适配：只输出真实变化。删除实体/字段与 TEXT/NONE 等返回不可映射。
// 容量或任何映射失败保护全部旧补丁及索引。地址元数据不参与此局部适配。
[[nodiscard]] inline ErrorCode BuildPatchesFromSnapshotDiff(const WorldSnapshot& before,
    const WorldSnapshot& after, WorldPackageAuthorAdoptionPatchSet* output, std::string* error) {
    if (!output) return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE;
    if (!WorldRuntime::IsScalarSnapshotRepresentation(before) || !WorldRuntime::IsScalarSnapshotRepresentation(after))
        return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
            "当前作者补丁适配尚不支持完整关系快照", error);
    try {
        for (const auto& [id, entity] : before.entities) {
            const auto next = after.entities.find(id);
            if (next == after.entities.end()) return detail::AdoptionFail(
                ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE, "标量补丁不能表示实体删除", error);
            for (const auto& [field, value] : entity.fields) {
                (void)value;
                if (!next->second.fields.contains(field)) return detail::AdoptionFail(
                    ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE, "标量补丁不能表示字段删除", error);
            }
        }
        for (const auto* entities : {&before.entities, &after.entities}) {
            for (const auto& [id, entity] : *entities) {
                if (!id.IsValid() || entity.identity != id || entity.fields.contains(0)) {
                    return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE,
                        "快照身份或字段标识无效", error);
                }
            }
        }
        auto diffs = detail::TypedEvidenceDiff(before.entities, after.entities, after.revision);
        if (output->patches.size() > kWorldPackageAuthorEvidenceMaxFieldDiffs ||
            diffs.size() > kWorldPackageAuthorEvidenceMaxFieldDiffs - output->patches.size()) {
            return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED,
                "标量诊断补丁达到容量", error);
        }
        if (diffs.empty()) return ErrorCode::SUCCESS;
        auto candidate = *output;
        for (const auto& diff : diffs) {
            AtomicComponentPatch patch{};
            if (!detail::MapPropertyValue(diff.after_value, &patch, error)) {
                return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE;
            }
            patch.target_entity_idx = candidate.AllocateSlot(diff.entity_id);
            patch.target_entity_gen = 1;
            u64 field = 0;
            const auto parsed = std::from_chars(diff.field_id.data(), diff.field_id.data() + diff.field_id.size(), field);
            if (parsed.ec != std::errc{} || field > std::numeric_limits<u32>::max()) {
                return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE;
            }
            patch.component_type_id = candidate.AllocateComponent(static_cast<u32>(field),
                diff.after_value.Kind() == PropertyValueKind::SIGNED_INTEGER);
            if (patch.target_entity_idx == 0 || patch.component_type_id == 0) return detail::AdoptionFail(
                ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED, "诊断补丁索引耗尽", error);
            patch.op_code = PatchOpCode::PATCH_OP_SET_RAW;
            candidate.patches.push_back(patch);
        }
        *output = std::move(candidate);
        return ErrorCode::SUCCESS;
    } catch (...) {
        return detail::AdoptionFail(ErrorCode::ERR_MERGE_ALLOCATION_FAILED,
            "标量诊断补丁准备失败", error);
    }
}

// 准备完整采用结果，成功不改变任何输入运行时。失败保留旧交付，只更新 diagnostics。
// 修改后的目标定义需要显式迁移和目标规则安装器；不推定自动历史三方合流。
[[nodiscard]] inline ErrorCode AdoptTo(const WorldPackageAuthorAdoptionInput& input,
    WorldPackageAuthorAdoptionOutput* output) {
    if (!output) return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE;
    try {
        std::string error = std::string(0, '\0');
        const auto prepare = [&]() -> ErrorCode {
            if (!input.evidence || !input.trunk_checkpoint || !input.trunk_runtime || !input.fork_source_runtime ||
                input.evidence->decision != WorldPackageAuthorEvidenceDecision::ADOPT_PENDING) {
                return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_NOT_PENDING,
                    "作者采用要求完整输入与待采用决策", &error);
            }
            if (input.trunk_runtime->GetProfile() != worldloom::kernel::WorldRuntimeProfile::SCALAR ||
                input.fork_source_runtime->GetProfile() != worldloom::kernel::WorldRuntimeProfile::SCALAR ||
                !WorldRuntime::IsScalarCheckpointRepresentation(*input.trunk_checkpoint)) {
                return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
                    "当前作者采用工作流尚不支持完整关系表示", &error);
            }
            const auto& evidence = *input.evidence;
            const auto& plan = evidence.migration_plan;
            const auto fork = input.fork_source_runtime->CaptureAdoptionBoundary();
            WorldPackageAuthorAdoptionOutput candidate;
            candidate.source_boundary = input.trunk_runtime->CaptureAdoptionBoundary();
            const auto& before = candidate.source_boundary.checkpoint;
            if (!WorldRuntime::IsScalarCheckpointRepresentation(before) ||
                !WorldRuntime::IsScalarCheckpointRepresentation(fork.checkpoint)) {
                return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
                    "作者采用来源不是当前标量格式", &error);
            }
            if (before.definition_version != plan.source_definition_version ||
                before.time_domain_version != plan.source_time_domain_version ||
                fork.checkpoint.definition_version != plan.source_definition_version ||
                fork.checkpoint.time_domain_version != plan.source_time_domain_version) {
                return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
                    "作者采用版本与来源计划不一致", &error);
            }
            auto code = WorldPackageAuthorEvidenceCodec::Validate(evidence, &error);
            if (code != ErrorCode::SUCCESS) return code;
            if (input.expected_release_fingerprint == 0 || input.expected_lock_fingerprint == 0 ||
                evidence.release_fingerprint != input.expected_release_fingerprint ||
                evidence.lock_fingerprint != input.expected_lock_fingerprint) {
                return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
                    "作者证据发布或依赖指纹与宿主锁定身份不一致", &error);
            }
            if (before != *input.trunk_checkpoint) return detail::AdoptionFail(ErrorCode::ERR_WORLD_STALE_REVISION,
                "提供的正式检查点已陈旧或不一致", &error);
            if (before.address.world_id != evidence.world_id || before.time_domain != evidence.time_domain ||
                fork.checkpoint.address.world_id != evidence.world_id || fork.checkpoint.time_domain != evidence.time_domain ||
                (input.fork_source_runtime != input.trunk_runtime && fork.checkpoint.address.branch_id != evidence.branch_id)) {
                return detail::AdoptionFail(ErrorCode::ERR_WORLD_INVALID_ID,
                    "证据世界、分支或时间域与来源不一致", &error);
            }
            if (!evidence.non_automatable_items.empty()) return detail::AdoptionFail(
                ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED, "采用包含未处理的不可自动化条目", &error);
            std::unique_ptr<WorldRuntime> replay;
            code = input.fork_source_runtime->CloneForCheckpoint(before, &replay, &error);
            if (code != ErrorCode::SUCCESS) return code;
            std::vector<std::string> rules = std::vector<std::string>(0);
            const auto add_rule = [&](const std::string& rule) {
                if (std::find(rules.begin(), rules.end(), rule) == rules.end()) rules.push_back(rule);
            };
            for (const auto& action : evidence.actions) add_rule(action.rule_id);
            for (const auto& [id, active] : before.active_actions) { (void)id; add_rule(std::to_string(active.request.rule_id)); }
            code = detail::InstallAdoptionRules(*replay, input.rule_installer, rules, &error);
            if (code != ErrorCode::SUCCESS) return code;
            candidate.fork_revision_before = before.revision;
            code = detail::ReplayEvidence(evidence, *replay, &candidate.adopted_requests, &error);
            if (code != ErrorCode::SUCCESS) return code;
            candidate.fork_revision_after = replay->GetRevision();
            auto checkpoint = replay->ExportCheckpoint();
            const bool migrating = plan.target_definition_version != plan.source_definition_version ||
                plan.target_time_domain_version != plan.source_time_domain_version;
            if (migrating) {
                if (!input.migration || !*input.migration || !input.target_rule_installer) {
                    return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
                        "版本迁移需要显式转换及目标规则安装器", &error);
                }
                WorldCheckpoint migrated;
                code = (*input.migration)(checkpoint, &migrated, &error);
                if (code != ErrorCode::SUCCESS) return code;
                if (!WorldRuntime::IsScalarCheckpointRepresentation(migrated)) {
                    return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
                        "当前作者迁移结果尚不支持完整关系表示", &error);
                }
                if (migrated.address != before.address || migrated.time_domain != before.time_domain ||
                    migrated.definition_version != plan.target_definition_version ||
                    migrated.time_domain_version != plan.target_time_domain_version ||
                    migrated.revision < checkpoint.revision || migrated.time < checkpoint.time) {
                    return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
                        "显式迁移结果的版本、地址或时间边界错误", &error);
                }
                // 迁移会变换实体/定义，行动证据与重试历史必须完整保留。
                // 改写行动身份或时间线需要另行定义迁移契约，不能静默丢弃。
                if (migrated.actions != checkpoint.actions || migrated.receipts != checkpoint.receipts ||
                    migrated.active_actions != checkpoint.active_actions || migrated.events != checkpoint.events ||
                    migrated.revision != checkpoint.revision || migrated.time != checkpoint.time ||
                    migrated.next_action_id != checkpoint.next_action_id || migrated.next_event_id != checkpoint.next_event_id) {
                    return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED,
                        "迁移不能丢失或改写行动、预约、回执与事件历史", &error);
                }
                auto target = std::make_unique<WorldRuntime>(migrated.address, migrated.time_domain, migrated.time,
                    migrated.definition_version, migrated.time_domain_version);
                code = target->RestoreCheckpoint(migrated, &error);
                if (code != ErrorCode::SUCCESS) return code;
                for (const auto& [id, active] : migrated.active_actions) { (void)id; add_rule(std::to_string(active.request.rule_id)); }
                code = detail::InstallAdoptionRules(*target, input.target_rule_installer, rules, &error);
                if (code != ErrorCode::SUCCESS) return code;
                replay = std::move(target);
                checkpoint = std::move(migrated);
            }
            if (!WorldRuntime::IsScalarCheckpointRepresentation(checkpoint)) {
                return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
                    "当前作者候选尚不支持完整关系表示", &error);
            }
            code = WorldRuntime::CheckCheckpoint(checkpoint, &error);
            if (code != ErrorCode::SUCCESS) return code;
            for (const auto& id : rules) {
                u64 rule = 0;
                if (!detail::ParseEvidenceRuleId(id, &rule) || !replay->HasRule(rule)) {
                    return detail::AdoptionFail(ErrorCode::ERR_WORLD_RULE_NOT_FOUND,
                        "候选缺少所需的目标规则绑定", &error);
                }
            }
            if (!plan.acceptance_query_ids.empty()) {
                if (!input.acceptance) return detail::AdoptionFail(
                    ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED,
                    "迁移计划包含验收查询但宿主未提供执行入口", &error);
                const auto accepted_boundary = replay->CaptureAdoptionBoundary();
                code = input.acceptance(*replay, plan.acceptance_query_ids, &error);
                if (code != ErrorCode::SUCCESS) return code;
                if (!replay->MatchesAdoptionBoundary(accepted_boundary)) return detail::AdoptionFail(
                    ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED,
                    "验收查询修改了候选状态或规则绑定", &error);
            }
            if (input.fork_source_runtime != input.trunk_runtime &&
                !input.fork_source_runtime->MatchesAdoptionBoundary(fork)) return detail::AdoptionFail(
                    ErrorCode::ERR_WORLD_STALE_REVISION, "采用期间规则来源已改变", &error);
            if (!input.trunk_runtime->MatchesAdoptionBoundary(candidate.source_boundary)) return detail::AdoptionFail(
                ErrorCode::ERR_WORLD_STALE_REVISION, "采用准备期间正式状态或规则发生变化", &error);
            candidate.typed_diffs = detail::TypedEvidenceDiff(before.entities, checkpoint.entities, checkpoint.revision);
            if (candidate.typed_diffs.size() > kWorldPackageAuthorEvidenceMaxFieldDiffs) return detail::AdoptionFail(
                ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED, "采用解释差异达到容量", &error);
            std::string projection_error = std::string(0, '\0');
            const auto projection = BuildPatchesFromSnapshotDiff(detail::SnapshotFromCheckpointEntities(before),
                detail::SnapshotFromCheckpointEntities(checkpoint), &candidate.patch_set, &projection_error);
            candidate.scalar_projection_complete = projection == ErrorCode::SUCCESS;
            if (candidate.scalar_projection_complete) {
                candidate.fork_patches = candidate.patch_set.patches;
                candidate.merged_patches = candidate.fork_patches;
            } else if (projection != ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE) return projection;
            candidate.migrated_checkpoint = std::move(checkpoint);
            candidate.prepared_runtime = std::shared_ptr<WorldRuntime>(std::move(replay));
            candidate.diagnostics = migrating ? "完整行动候选与显式迁移已验证，等待正式提交" : "完整行动候选已验证，等待正式提交";
            output->Swap(candidate);
            return ErrorCode::SUCCESS;
        };
        const auto code = prepare();
        if (code != ErrorCode::SUCCESS) output->diagnostics = error.empty() ? "作者采用准备被拒绝" : error;
        return code;
    } catch (...) {
        return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED,
            "作者采用回调或候选准备异常", &output->diagnostics);
    }
}

// 正式写入只经该边界；不使用无条件 RestoreCheckpoint 覆盖正在运行的正式世界。
[[nodiscard]] inline ErrorCode CommitAuthorAdoption(WorldRuntime& trunk,
    const WorldPackageAuthorAdoptionOutput& prepared, std::string* error = nullptr) {
    if (!prepared.prepared_runtime) {
        return detail::AdoptionFail(ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "采用候选已改变或没有准备", error);
    }
    // 本入口也可被直接调用，不能依赖 AdoptTo 曾经执行过格式检查。
    if (trunk.GetProfile() != worldloom::kernel::WorldRuntimeProfile::SCALAR ||
        prepared.prepared_runtime->GetProfile() != worldloom::kernel::WorldRuntimeProfile::SCALAR ||
        !WorldRuntime::IsScalarCheckpointRepresentation(prepared.source_boundary.checkpoint) ||
        !WorldRuntime::IsScalarCheckpointRepresentation(prepared.migrated_checkpoint)) {
        return detail::AdoptionFail(ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
            "当前作者提交工作流尚不支持完整关系表示", error);
    }
    return trunk.CommitCandidateIfUnchanged(prepared.source_boundary, *prepared.prepared_runtime,
        error, &prepared.migrated_checkpoint);
}

// 保留旧入口，但在独立候选上计算诊断差异，不能再修改 fork。
[[nodiscard]] inline ErrorCode DeriveForkPatches(const WorldPackageAuthorAdoptionInput& input,
    WorldPackageAuthorAdoptionPatchSet* patch_set, WorldPackageAuthorAdoptionOutput* output) {
    if (!patch_set || !output) return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE;
    WorldPackageAuthorAdoptionOutput candidate;
    const auto code = AdoptTo(input, &candidate);
    if (code != ErrorCode::SUCCESS) { output->diagnostics = candidate.diagnostics; return code; }
    if (!candidate.scalar_projection_complete) return detail::AdoptionFail(
        ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE, "完整候选差异没有标量投影", &output->diagnostics);
    // 两个拥有型输出先共同准备。别名输出只随完整候选交换一次，不能
    // 交付后再交换其内嵌补丁集；独立输出复制失败时两份旧值都保持。
    if (patch_set == &output->patch_set) {
        output->Swap(candidate);
    } else {
        auto patch_candidate = candidate.patch_set;
        patch_set->Swap(patch_candidate);
        output->Swap(candidate);
    }
    return ErrorCode::SUCCESS;
}
} // namespace worldloom::package
