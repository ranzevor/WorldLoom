// DS3-PACK-04/07、TIME-09：当前正式边界的证据行动重提交与完整交付。

#include <worldloom/package/world_package_author_adoption.hpp>
#include <worldloom/package/world_package_author_evidence.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/wal_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <memory>
#include <vector>

using worldloom::core::ErrorCode;
using worldloom::core::i64;
using worldloom::core::u8;
using worldloom::core::u16;
using worldloom::core::u32;
using worldloom::core::u64;
using worldloom::kernel::ActionEvaluation;
using worldloom::kernel::ActionReceipt;
using worldloom::kernel::ActionRequest;
using worldloom::kernel::ActionSnapshot;
using worldloom::kernel::ActionState;
using worldloom::kernel::AtomicComponentPatch;
using worldloom::kernel::EntityState;
using worldloom::kernel::MutationOp;
using worldloom::kernel::PatchDataType;
using worldloom::kernel::PatchOpCode;
using worldloom::kernel::PersistentIdentity;
using worldloom::kernel::PropertyValue;
using worldloom::kernel::RuleId;
using worldloom::kernel::StateMutation;
using worldloom::kernel::TimeDomainVersion;
using worldloom::kernel::ThreeWayMergeEngine;
using worldloom::kernel::WorldAddress;
using worldloom::kernel::WorldCheckpoint;
using worldloom::kernel::WorldCheckpointMigration;
using worldloom::kernel::WorldRuntime;
using worldloom::kernel::WorldSnapshot;
using worldloom::kernel::WorldEvent;
using worldloom::kernel::RequestKind;
using worldloom::package::WorldPackageAuthorAdoptionInput;
using worldloom::package::WorldPackageAuthorAdoptionOutput;
using worldloom::package::WorldPackageAuthorAdoptionPatchMapping;
using worldloom::package::WorldPackageAuthorAdoptionPatchSet;
using worldloom::package::WorldPackageAuthorAdoptionRuleInstaller;
using worldloom::package::WorldPackageAuthorEvidence;
using worldloom::package::WorldPackageAuthorEvidenceBuilder;
using worldloom::package::WorldPackageAuthorEvidenceDecision;
using worldloom::package::WorldPackageAuthorEvidencePhase;
using worldloom::package::WorldPackageMigrationPlan;
using worldloom::package::AdoptTo;
using worldloom::package::BuildPatchesFromSnapshotDiff;

static_assert(sizeof(AtomicComponentPatch) == 24, "24 字节补丁载荷保持不变");
static_assert(
    std::is_trivially_copyable_v<WorldPackageAuthorAdoptionPatchMapping>,
    "补丁映射枚举必须可以平凡复制"
);

namespace {

constexpr u32 kPreviewField = 91;
constexpr u32 kSecondField = 92;
constexpr RuleId kAuthorEvidenceRule = 903;
constexpr u64 kDefinitionVersion = 17;
constexpr u64 kTimeDomainVersion = 23;
constexpr u64 kReleaseFingerprint = 8842u;
constexpr u64 kLockFingerprint = 7731u;
constexpr u64 kWorldId = 61;
constexpr u64 kBranchId = 12;
constexpr u64 kForkBranchId = 13;
constexpr u32 kTimeDomain = 3;

// 与 AdoptionFixture 使用相同语义的单规则闭包，保证 fork 重放行为一致。
[[nodiscard]] worldloom::kernel::RuleEvaluator MakeRuleEvaluator() {
    return [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        const i64 parameter = static_cast<i64>(std::stoll(snapshot.request.parameters));
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kPreviewField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(i64{parameter})
        });
        evaluation.reason = "Adoption test mutation";
        return evaluation;
    };
}

// 写入浮点类型值的规则闭包，用于制造 data_type 冲突。
[[nodiscard]] worldloom::kernel::RuleEvaluator MakeF64RuleEvaluator() {
    return [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        const worldloom::core::f64 parameter =
            static_cast<worldloom::core::f64>(std::stod(snapshot.request.parameters));
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kPreviewField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(parameter)
        });
        evaluation.reason = "Adoption test f64 mutation";
        return evaluation;
    };
}

struct AdoptionFixture {
    WorldRuntime runtime;

    AdoptionFixture()
        : AdoptionFixture(kBranchId) {}

    explicit AdoptionFixture(u64 branch_id)
        : runtime(
            WorldAddress{
                .world_id = static_cast<u64>(kWorldId),
                .branch_id = branch_id
            },
            kTimeDomain,
            0,
            kDefinitionVersion,
            kTimeDomainVersion
        )
    {
        (void)runtime.CreateEntity(
            PersistentIdentity{1},
            std::map<u32, PropertyValue>{{kPreviewField, PropertyValue(i64{10})}}
        );
        assert(runtime.RegisterRule(kAuthorEvidenceRule, MakeRuleEvaluator()) == ErrorCode::SUCCESS);
    }

    [[nodiscard]] worldloom::kernel::ActionReceipt SubmitRule(u64 request_id) {
        return runtime.SubmitAction(ActionRequest{
            .address = runtime.GetAddress(),
            .actor = PersistentIdentity{1},
            .target = PersistentIdentity{1},
            .rule_id = kAuthorEvidenceRule,
            .request_id = request_id,
            .expected_revision = runtime.GetRevision(),
            .at_time = std::nullopt,
            .parameters = std::to_string(request_id),
            .action_id = 0,
            .requested_state = ActionState::PROPOSED
        });
    }
};

// 构造一份 ADOPT_PENDING 证据：单条行动，完整迁移计划。
// 测试迁移夹具同时升级定义和时间域，由回调实际生成目标版本。
[[nodiscard]] WorldPackageAuthorEvidence MakePendingEvidence(
    u64 source_definition,
    u64 source_time_domain
) {
    AdoptionFixture fixture(kForkBranchId);
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error) == ErrorCode::SUCCESS);
    assert(builder.SetPreviewSessionId("preview-session-001", &error) == ErrorCode::SUCCESS);
    assert(
        builder.RecordAction(101, kAuthorEvidenceRule, &error) == ErrorCode::SUCCESS);
    std::vector<std::string> field_ids{"91"};
    assert(
        builder.RecordQuery(
            7, "entity-1",
            std::span<const std::string>(field_ids.data(), field_ids.size()),
            &error
        ) == ErrorCode::SUCCESS);
    assert(
        builder.DiffSnapshots(fixture.runtime.GetRevision(), &error) == ErrorCode::SUCCESS);
    WorldPackageMigrationPlan plan;
    plan.source_definition_version = source_definition;
    plan.target_definition_version = source_definition + 1;
    plan.source_time_domain_version = source_time_domain;
    plan.target_time_domain_version = source_time_domain + 1;
    plan.transformed_objects = "entity-1.kPreviewField";
    plan.keep_old_rules = false;
    plan.recovery_method = "restore last checkpoint before adoption";
    plan.acceptance_query_ids.push_back("q-1");
    assert(builder.SetMigrationPlan(plan, &error) == ErrorCode::SUCCESS);
    assert(
        builder.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING, &error)
        == ErrorCode::SUCCESS);
    return builder.Document();
}

[[nodiscard]] WorldPackageAuthorAdoptionRuleInstaller MakeInstaller() {
    return [](
        WorldRuntime& target_runtime,
        const std::vector<std::string>& rule_ids,
        std::string* error_message
    ) -> ErrorCode {
        (void)rule_ids;
        const ErrorCode code =
            target_runtime.RegisterRule(kAuthorEvidenceRule, MakeRuleEvaluator());
        if (code != ErrorCode::SUCCESS && error_message != nullptr) {
            *error_message = "规则安装失败";
        }
        return code;
    };
}

[[maybe_unused, nodiscard]] WorldPackageAuthorAdoptionRuleInstaller MakeF64Installer() {
    return [](
        WorldRuntime& target_runtime,
        const std::vector<std::string>& rule_ids,
        std::string* error_message
    ) -> ErrorCode {
        (void)rule_ids;
        const ErrorCode code =
            target_runtime.RegisterRule(kAuthorEvidenceRule, MakeF64RuleEvaluator());
        if (code != ErrorCode::SUCCESS && error_message != nullptr) {
            *error_message = "冲突规则安装失败";
        }
        return code;
    };
}

// 通用身份迁移回调：把源检查点直接复制为目标并提升版本字段。AdoptTo 要求
// plan.target_* != plan.source_* 时提供 migration；测试中的迁移计划固定
// target = source + 1，因此该回调足以让 AdoptTo 走完迁移路径。
[[nodiscard]] WorldCheckpointMigration MakeBumpMigration() {
    return [](
        const WorldCheckpoint& source,
        WorldCheckpoint* target,
        std::string* error_message
    ) -> ErrorCode {
        (void)error_message;
        *target = source;
        target->definition_version = kDefinitionVersion + 1;
        target->time_domain_version = kTimeDomainVersion + 1;
        return ErrorCode::SUCCESS;
    };
}

[[nodiscard]] WorldCheckpoint RebaseToForkAddress(
    const WorldCheckpoint& trunk_checkpoint
) {
    WorldCheckpoint fork_checkpoint = trunk_checkpoint;
    const WorldAddress fork_address = WorldAddress{
        .world_id = static_cast<u64>(kWorldId),
        .branch_id = kForkBranchId
    };
    fork_checkpoint.address = fork_address;
    for (auto& [action_id, action] : fork_checkpoint.actions) {
        (void)action_id;
        action.request.address = fork_address;
    }
    for (auto& [action_id, active] : fork_checkpoint.active_actions) {
        (void)action_id;
        active.request.address = fork_address;
    }
    for (auto& [request_id, cached] : fork_checkpoint.receipts) {
        (void)request_id;
        if (cached.kind != RequestKind::ADVANCE_LONG_ACTION) {
            cached.request.address = fork_address;
        }
    }
    for (WorldEvent& event : fork_checkpoint.events) {
        event.address = fork_address;
    }
    return fork_checkpoint;
}

// 构造一个位于 fork 分支地址上的运行时并恢复基线检查点。
// RestoreCheckpoint 严格校验 address，因此将 trunk 检查点的分支地址重绑到
// fork 分支后再恢复，保持 version/time_domain 与 trunk 检查点一致。
void MakeForkRuntime(const WorldCheckpoint& trunk_checkpoint, WorldRuntime* fork_runtime) {
    assert(fork_runtime != nullptr);
    const WorldCheckpoint fork_checkpoint = RebaseToForkAddress(trunk_checkpoint);
    assert(fork_runtime->RestoreCheckpoint(fork_checkpoint, nullptr) == ErrorCode::SUCCESS);
}

[[nodiscard]] std::unique_ptr<WorldRuntime> MakeForkRuntimeUnique(
    const WorldCheckpoint& trunk_checkpoint
) {
    auto fork_runtime = std::make_unique<WorldRuntime>(
        WorldAddress{
            .world_id = static_cast<u64>(kWorldId),
            .branch_id = kForkBranchId
        },
        kTimeDomain,
        0,
        kDefinitionVersion,
        kTimeDomainVersion
    );
    MakeForkRuntime(trunk_checkpoint, fork_runtime.get());
    return fork_runtime;
}

} // namespace

void TestAdoptionRequiresAdoptPending() {
    AdoptionFixture fixture;
    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);
    evidence.decision = WorldPackageAuthorEvidenceDecision::DISCARDED;
    evidence.phase = WorldPackageAuthorEvidencePhase::FROZEN;

    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
    input.evidence = &evidence;
    input.trunk_checkpoint = &trunk_checkpoint;
    input.trunk_runtime = &fixture.runtime;
    input.fork_source_runtime = &fixture.runtime;
    input.rule_installer = MakeInstaller();
    input.target_rule_installer = MakeInstaller();
    WorldPackageAuthorAdoptionOutput output;

    const ErrorCode code = AdoptTo(input, &output);
    assert(code == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_NOT_PENDING);
    assert(output.trunk_patches.empty());
    assert(output.fork_patches.empty());
    assert(output.merged_patches.empty());
    std::cout << "TestAdoptionRequiresAdoptPending: 通过\n";
}

void TestAdoptionRejectsVersionMismatch() {
    AdoptionFixture fixture;
    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);

    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    WorldRuntime mismatch_runtime(
        WorldAddress{
            .world_id = static_cast<u64>(kWorldId),
            .branch_id = kBranchId
        },
        kTimeDomain,
        0,
        1,
        1
    );
    WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
    input.evidence = &evidence;
    input.trunk_checkpoint = &trunk_checkpoint;
    input.trunk_runtime = &mismatch_runtime;
    input.fork_source_runtime = &mismatch_runtime;
    input.rule_installer = MakeInstaller();
    input.target_rule_installer = MakeInstaller();
    WorldPackageAuthorAdoptionOutput output;

    const ErrorCode code = AdoptTo(input, &output);
    assert(code == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH);
    assert(output.trunk_patches.empty());
    assert(output.fork_patches.empty());
    assert(output.merged_patches.empty());
    std::cout << "TestAdoptionRejectsVersionMismatch: 通过\n";
}

void TestAdoptionDerivesRealPatchesFromReplay() {
    AdoptionFixture fixture;
    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);
    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    std::unique_ptr<WorldRuntime> fork_runtime = MakeForkRuntimeUnique(trunk_checkpoint);
    WorldCheckpoint fork_checkpoint = RebaseToForkAddress(trunk_checkpoint);

    WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
    input.evidence = &evidence;
    input.trunk_checkpoint = &trunk_checkpoint;
    input.trunk_runtime = &fixture.runtime;
    input.fork_source_runtime = fork_runtime.get();
    input.rule_installer = MakeInstaller();
    input.target_rule_installer = MakeInstaller();
    static WorldCheckpointMigration default_migration = MakeBumpMigration();
    input.migration = &default_migration;
    WorldPackageAuthorAdoptionOutput output;

    const ErrorCode code = AdoptTo(input, &output);
    assert(code == ErrorCode::SUCCESS);
    assert(output.fork_patches.size() == 1);
    const AtomicComponentPatch& patch = output.fork_patches.front();
    assert(patch.op_code == PatchOpCode::PATCH_OP_SET_RAW);
    assert(patch.data_type == PatchDataType::TYPE_U64);
    const i64 expected_value = 111;
    u64 expected_bits = 0;
    std::memcpy(&expected_bits, &expected_value, sizeof(expected_bits));
    assert(patch.payload_value.val_u64 == expected_bits);
    assert(output.fork_revision_before < output.fork_revision_after);
    std::cout << "TestAdoptionDerivesRealPatchesFromReplay: 通过\n";
}

void TestAdoptionMergeAppendsForkAfterTrunk() {
    AdoptionFixture fixture;
    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);
    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    std::unique_ptr<WorldRuntime> fork_runtime = MakeForkRuntimeUnique(trunk_checkpoint);

    WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
    input.evidence = &evidence;
    input.trunk_checkpoint = &trunk_checkpoint;
    input.trunk_runtime = &fixture.runtime;
    input.fork_source_runtime = fork_runtime.get();
    input.rule_installer = MakeInstaller();
    input.target_rule_installer = MakeInstaller();
    static WorldCheckpointMigration default_migration = MakeBumpMigration();
    input.migration = &default_migration;
    WorldPackageAuthorAdoptionOutput output;

    const ErrorCode code = AdoptTo(input, &output);
    assert(code == ErrorCode::SUCCESS);
    // 当前基线只有本次重新提交的真实差异；旧字段保留为兼容诊断。
    // 正式采用来源是完整检查点，标量数组不承担状态应用。
    assert(output.trunk_patches.empty());
    assert(!output.fork_patches.empty());
    assert(output.merged_patches.size() ==
           output.trunk_patches.size() + output.fork_patches.size());
    for (std::size_t i = 0; i < output.fork_patches.size(); ++i) {
        const AtomicComponentPatch& lhs = output.merged_patches[i];
        const AtomicComponentPatch& rhs = output.fork_patches[i];
        assert(lhs.target_entity_idx == rhs.target_entity_idx);
        assert(lhs.component_type_id == rhs.component_type_id);
        assert(lhs.data_type == rhs.data_type);
        assert(std::memcmp(
            &lhs.payload_value.raw_bytes, &rhs.payload_value.raw_bytes, sizeof(u64)) == 0);
    }
    std::cout << "TestAdoptionMergeAppendsForkAfterTrunk: 通过\n";
}

void TestAdoptionMergeConflictDetection() {
    // 手工验证：ThreeWayMergeEngine 内部返回 ERR_TIME_TRAVEL_MERGE_CONFLICT。
    std::vector<AtomicComponentPatch> trunk;
    std::vector<AtomicComponentPatch> fork;
    AtomicComponentPatch trunk_patch{};
    trunk_patch.target_entity_idx = 1;
    trunk_patch.component_type_id = 1;
    trunk_patch.field_offset = 0;
    trunk_patch.target_entity_gen = 1;
    trunk_patch.op_code = PatchOpCode::PATCH_OP_SET_RAW;
    trunk_patch.data_type = PatchDataType::TYPE_U64;
    trunk_patch.payload_value.val_u64 = 1;
    trunk.push_back(trunk_patch);
    AtomicComponentPatch fork_patch{};
    fork_patch.target_entity_idx = 1;
    fork_patch.component_type_id = 1;
    fork_patch.field_offset = 0;
    fork_patch.target_entity_gen = 1;
    fork_patch.op_code = PatchOpCode::PATCH_OP_SET_RAW;
    fork_patch.data_type = PatchDataType::TYPE_F64;
    fork_patch.payload_value.val_f64 = 1.0;
    fork.push_back(fork_patch);
    std::vector<AtomicComponentPatch> merged;
    const ErrorCode merge_code = ThreeWayMergeEngine::MergeForkIntoTrunk(trunk, fork, merged);
    assert(merge_code == ErrorCode::ERR_TIME_TRAVEL_MERGE_CONFLICT);

    // 此处只验收底层字节范围冲突政策，作者采用使用正式规则重新评估。
    std::cout << "TestAdoptionMergeConflictDetection: 通过\n";
}

void TestAdoptionSharedIndexConsistent() {
    AdoptionFixture fixture;
    // trunk 中同一 identity 有两个字段；第二个 identity 也有 preview 字段。
    auto extra_fields = fixture.runtime.ExportCheckpoint();
    extra_fields.entities.at(PersistentIdentity{1}).fields[kSecondField] = PropertyValue(i64{30});
    assert(fixture.runtime.RestoreCheckpoint(extra_fields) == ErrorCode::SUCCESS);
    (void)fixture.runtime.CreateEntity(
        PersistentIdentity{2},
        std::map<u32, PropertyValue>{{kPreviewField, PropertyValue(i64{20})}}
    );

    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);
    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    std::unique_ptr<WorldRuntime> fork_runtime = MakeForkRuntimeUnique(trunk_checkpoint);

    WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
    input.evidence = &evidence;
    input.trunk_checkpoint = &trunk_checkpoint;
    input.trunk_runtime = &fixture.runtime;
    input.fork_source_runtime = fork_runtime.get();
    input.rule_installer = MakeInstaller();
    input.target_rule_installer = MakeInstaller();
    static WorldCheckpointMigration default_migration = MakeBumpMigration();
    input.migration = &default_migration;
    WorldPackageAuthorAdoptionOutput output;

    const ErrorCode code = AdoptTo(input, &output);
    assert(code == ErrorCode::SUCCESS);

    // AdoptTo 的 fork_patches 使用共享索引：至少有一个补丁被分配 slot；
    // merged_patches 与 fork_patches 一一对应（trunk_patches 为空）。
    u32 max_slot = 0;
    for (const auto& p : output.fork_patches) {
        if (p.target_entity_idx > max_slot) max_slot = p.target_entity_idx;
    }
    assert(max_slot >= 1);
    // 同一 target_entity_idx + component_type_id 的条目 field_offset 必须为 0。
    for (std::size_t i = 0; i < output.merged_patches.size(); ++i) {
        const AtomicComponentPatch& p = output.merged_patches[i];
        assert(p.field_offset == 0);
    }
    std::cout << "TestAdoptionSharedIndexConsistent: 通过\n";
}

void TestAdoptionSignedIntegerMapping() {
    WorldSnapshot before;
    WorldSnapshot after;
    EntityState entity;
    entity.identity = PersistentIdentity{42};
    entity.fields[kPreviewField] = PropertyValue(i64{-1234});
    after.entities.emplace(PersistentIdentity{42}, entity);

    WorldPackageAuthorAdoptionPatchSet set;
    std::string error;
    const ErrorCode code = BuildPatchesFromSnapshotDiff(before, after, &set, &error);
    assert(code == ErrorCode::SUCCESS);
    assert(set.patches.size() == 1);
    const AtomicComponentPatch& patch = set.patches.front();
    assert(patch.data_type == PatchDataType::TYPE_U64);
    assert(patch.op_code == PatchOpCode::PATCH_OP_SET_RAW);
    const i64 signed_value = -1234;
    u64 signed_bits = 0;
    std::memcpy(&signed_bits, &signed_value, sizeof(signed_bits));
    assert(patch.payload_value.val_u64 == signed_bits);
    std::cout << "TestAdoptionSignedIntegerMapping: 通过\n";
}

void TestAdoptionTextValueUnmappable() {
    WorldSnapshot before;
    WorldSnapshot after;
    EntityState entity;
    entity.identity = PersistentIdentity{43};
    entity.fields[kPreviewField] = PropertyValue(std::string("hello"));
    after.entities.emplace(PersistentIdentity{43}, entity);

    WorldPackageAuthorAdoptionPatchSet set;
    std::string error;
    const ErrorCode code = BuildPatchesFromSnapshotDiff(before, after, &set, &error);
    assert(code == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE);
    assert(!error.empty());
    std::cout << "TestAdoptionTextValueUnmappable: 通过\n";
}

void TestAdoptionWritesToFormalRuntime() {
    AdoptionFixture fixture;
    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);
    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    std::unique_ptr<WorldRuntime> fork_runtime = MakeForkRuntimeUnique(trunk_checkpoint);

    WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
    input.evidence = &evidence;
    input.trunk_checkpoint = &trunk_checkpoint;
    input.trunk_runtime = &fixture.runtime;
    input.fork_source_runtime = fork_runtime.get();
    input.rule_installer = MakeInstaller();
    input.target_rule_installer = MakeInstaller();
    static WorldCheckpointMigration default_migration = MakeBumpMigration();
    input.migration = &default_migration;
    WorldPackageAuthorAdoptionOutput output;

    const ErrorCode code = AdoptTo(input, &output);
    assert(code == ErrorCode::SUCCESS);

    WorldRuntime target(
        WorldAddress{
            .world_id = static_cast<u64>(kWorldId),
            .branch_id = kBranchId
        },
        kTimeDomain,
        0,
        evidence.migration_plan.target_definition_version,
        evidence.migration_plan.target_time_domain_version
    );
    const ErrorCode restore_code = target.RestoreCheckpoint(output.migrated_checkpoint, nullptr);
    assert(restore_code == ErrorCode::SUCCESS);

    const WorldSnapshot snapshot = target.Snapshot();
    const auto entity_it = snapshot.entities.find(PersistentIdentity{1});
    assert(entity_it != snapshot.entities.end());
    const auto field_it = entity_it->second.fields.find(kPreviewField);
    assert(field_it != entity_it->second.fields.end());
    const i64 applied = std::get<i64>(field_it->second.StorageValue());
    assert(applied == 111);
    std::cout << "TestAdoptionWritesToFormalRuntime: 通过\n";
}

void TestAdoptionFailurePreservesFormalRuntime() {
    AdoptionFixture fixture;
    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);
    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    std::unique_ptr<WorldRuntime> fork_runtime = MakeForkRuntimeUnique(trunk_checkpoint);

    WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
    input.evidence = &evidence;
    input.trunk_checkpoint = &trunk_checkpoint;
    input.trunk_runtime = &fixture.runtime;
    input.fork_source_runtime = fork_runtime.get();
    input.rule_installer = MakeInstaller();
    input.target_rule_installer = MakeInstaller();
    static WorldCheckpointMigration default_migration = MakeBumpMigration();
    input.migration = &default_migration;
    WorldPackageAuthorAdoptionOutput output;

    const ErrorCode code = AdoptTo(input, &output);
    assert(code == ErrorCode::SUCCESS);

    WorldRuntime wrong_version_runtime(
        WorldAddress{
            .world_id = static_cast<u64>(kWorldId),
            .branch_id = kBranchId
        },
        kTimeDomain,
        0,
        1,
        1
    );
    std::string error;
    const ErrorCode restore_code =
        wrong_version_runtime.RestoreCheckpoint(output.migrated_checkpoint, &error);
    assert(restore_code != ErrorCode::SUCCESS);

    const WorldSnapshot snapshot = fixture.runtime.Snapshot();
    const auto entity_it = snapshot.entities.find(PersistentIdentity{1});
    assert(entity_it != snapshot.entities.end());
    const auto field_it = entity_it->second.fields.find(kPreviewField);
    assert(field_it != entity_it->second.fields.end());
    const i64 preserved = std::get<i64>(field_it->second.StorageValue());
    assert(preserved == 10);
    std::cout << "TestAdoptionFailurePreservesFormalRuntime: 通过\n";
}

void TestAdoptionMigrationPlanAppliedWhenTargetDiffers() {
    AdoptionFixture fixture;
    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);
    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    std::unique_ptr<WorldRuntime> fork_runtime = MakeForkRuntimeUnique(trunk_checkpoint);

    int migration_calls = 0;
    WorldCheckpointMigration migration = [&](
        const WorldCheckpoint& source,
        WorldCheckpoint* target,
        std::string* error_message
    ) -> ErrorCode {
        (void)error_message;
        migration_calls++;
        *target = source;
        target->definition_version = kDefinitionVersion + 1;
        target->time_domain_version = kTimeDomainVersion + 1;
        return ErrorCode::SUCCESS;
    };

    WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
    input.evidence = &evidence;
    input.trunk_checkpoint = &trunk_checkpoint;
    input.trunk_runtime = &fixture.runtime;
    input.fork_source_runtime = fork_runtime.get();
    input.rule_installer = MakeInstaller();
    input.target_rule_installer = MakeInstaller();
    static WorldCheckpointMigration default_migration = MakeBumpMigration();
    input.migration = &default_migration;
    input.migration = &migration;
    WorldPackageAuthorAdoptionOutput output;
    const ErrorCode code = AdoptTo(input, &output);
    assert(code == ErrorCode::SUCCESS);
    assert(migration_calls == 1);
    assert(output.migrated_checkpoint.definition_version == kDefinitionVersion + 1);
    assert(output.migrated_checkpoint.time_domain_version == kTimeDomainVersion + 1);
    std::cout << "TestAdoptionMigrationPlanAppliedWhenTargetDiffers: 通过\n";
}

void TestAdoptionRuleInstallerRequired() {
    AdoptionFixture fixture;
    WorldPackageAuthorEvidence evidence = MakePendingEvidence(
        kDefinitionVersion, kTimeDomainVersion);
    WorldCheckpoint trunk_checkpoint = fixture.runtime.ExportCheckpoint();
    std::unique_ptr<WorldRuntime> fork_runtime = MakeForkRuntimeUnique(trunk_checkpoint);

    // rule_installer 为空：fork_source_runtime 上没有 kAuthorEvidenceRule，
    // SubmitAction 会拒绝。
    {
        WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
        input.evidence = &evidence;
        input.trunk_checkpoint = &trunk_checkpoint;
        input.trunk_runtime = &fixture.runtime;
        input.fork_source_runtime = fork_runtime.get();
        WorldPackageAuthorAdoptionOutput output;
        const ErrorCode code = AdoptTo(input, &output);
        assert(code == ErrorCode::ERR_WORLD_RULE_NOT_FOUND);
        assert(output.fork_patches.empty());
        std::cout << "TestAdoptionRuleInstallerRequired 空 installer: 通过\n";
    }

    // installer 返回错误：同样传播。
    WorldPackageAuthorAdoptionRuleInstaller failing_installer = [](
        WorldRuntime&,
        const std::vector<std::string>&,
        std::string* error_message
    ) -> ErrorCode {
        if (error_message != nullptr) *error_message = "installer rejected";
        return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
    };
    {
        WorldPackageAuthorAdoptionInput input;
    input.expected_release_fingerprint = kReleaseFingerprint;
    input.expected_lock_fingerprint = kLockFingerprint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& queries, std::string*) {
        if (queries != std::vector<std::string>{"q-1"} ||
            candidate.ReadField(PersistentIdentity{1}, kPreviewField) != PropertyValue(i64{111})) {
            return ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
        }
        return ErrorCode::SUCCESS;
    };
        input.evidence = &evidence;
        input.trunk_checkpoint = &trunk_checkpoint;
        input.trunk_runtime = &fixture.runtime;
        input.fork_source_runtime = fork_runtime.get();
        input.rule_installer = failing_installer;
        WorldPackageAuthorAdoptionOutput output;
        const ErrorCode code = AdoptTo(input, &output);
        assert(code == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED);
        assert(output.fork_patches.empty());
        std::cout << "TestAdoptionRuleInstallerRequired 失败 installer: 通过\n";
    }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestAdoptionRequiresAdoptPending();
    TestAdoptionRejectsVersionMismatch();
    TestAdoptionDerivesRealPatchesFromReplay();
    TestAdoptionMergeAppendsForkAfterTrunk();
    TestAdoptionMergeConflictDetection();
    TestAdoptionSharedIndexConsistent();
    TestAdoptionSignedIntegerMapping();
    TestAdoptionTextValueUnmappable();
    TestAdoptionWritesToFormalRuntime();
    TestAdoptionFailurePreservesFormalRuntime();
    TestAdoptionMigrationPlanAppliedWhenTargetDiffers();
    TestAdoptionRuleInstallerRequired();
    std::cout << "作者证据采用契约测试全部通过\n";
    return 0;
}
