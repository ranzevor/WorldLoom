#include <worldloom/package/world_package_author_evidence.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <cassert>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <type_traits>
#include <vector>

using worldloom::core::ErrorCode;
using worldloom::core::i64;
using worldloom::core::u8;
using worldloom::core::u32;
using worldloom::core::u64;
using worldloom::kernel::PersistentIdentity;
using worldloom::kernel::ActionRequest;
using worldloom::kernel::ActionState;
using worldloom::kernel::ActionSnapshot;
using worldloom::kernel::ActionEvaluation;
using worldloom::kernel::MutationOp;
using worldloom::kernel::PropertyValue;
using worldloom::kernel::RuleId;
using worldloom::kernel::StateMutation;
using worldloom::kernel::WorldRuntime;
using worldloom::package::WorldPackageAuthorEvidence;
using worldloom::package::WorldPackageAuthorEvidenceBuilder;
using worldloom::package::WorldPackageAuthorEvidenceCodec;
using worldloom::package::WorldPackageAuthorEvidenceDecision;
using worldloom::package::WorldPackageAuthorEvidencePhase;
using worldloom::package::WorldPackageAuthorEvidenceStore;
using worldloom::package::WorldPackageFieldDiffKind;
using worldloom::package::WorldPackageMigrationPlan;
using worldloom::package::kWorldPackageAuthorEvidenceMaxPendingActions;
using worldloom::package::kWorldPackageAuthorEvidenceMaxNonAutomatable;
using worldloom::package::kWorldPackageAuthorEvidenceMaxActions;
using worldloom::package::kWorldPackageAuthorEvidenceMaxQueries;
using worldloom::package::kWorldPackageAuthorEvidenceMaxFieldDiffs;
using worldloom::package::kWorldPackageAuthorEvidenceMaxAcceptanceQueries;
using worldloom::package::kWorldPackageAuthorEvidenceMagic;
using worldloom::package::kWorldPackageAuthorEvidenceSchemaVersion;
using worldloom::package::kWorldPackageAuthorEvidenceHeaderBytes;

static_assert(
    std::is_trivially_copyable_v<WorldPackageFieldDiffKind>,
    "字段差异种类必须可以平凡复制"
);
static_assert(
    std::is_trivially_copyable_v<WorldPackageAuthorEvidenceDecision>,
    "作者证据决策必须可以平凡复制"
);

namespace {

constexpr u32 kPreviewField = 91;
constexpr RuleId kAuthorEvidenceRule = 903;
constexpr u64 kDefinitionVersion = 17;
constexpr u64 kTimeDomainVersion = 23;
constexpr u64 kReleaseFingerprint = 8842u;
constexpr u64 kLockFingerprint = 7731u;
constexpr u64 kWorldId = 61;
constexpr u64 kBranchId = 12;
constexpr u32 kTimeDomain = 3;

struct AuthorEvidenceFixture {
    WorldRuntime runtime;

    AuthorEvidenceFixture()
        : runtime(
            worldloom::kernel::WorldAddress{
                .world_id = static_cast<u64>(kWorldId),
                .branch_id = static_cast<u64>(kBranchId)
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
        assert(runtime.RegisterRule(kAuthorEvidenceRule, [](const ActionSnapshot& snapshot) {
            ActionEvaluation evaluation;
            evaluation.state = ActionState::COMPLETED;
            const i64 parameter = static_cast<i64>(std::stoll(snapshot.request.parameters));
            evaluation.mutations.push_back(StateMutation{
                .entity = snapshot.request.actor,
                .field_id = kPreviewField,
                .operation = MutationOp::ADD,
                .value = PropertyValue(i64{parameter})
            });
            evaluation.reason = "Author evidence test mutation";
            return evaluation;
        }) == ErrorCode::SUCCESS);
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

[[nodiscard]] WorldPackageAuthorEvidence MakeFullDocument() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error) == ErrorCode::SUCCESS);
    assert(builder.SetPreviewSessionId("preview-session-001", &error) == ErrorCode::SUCCESS);
    assert(
        builder.RecordAction(101, kAuthorEvidenceRule, &error) == ErrorCode::SUCCESS);
    assert(
        builder.RecordAction(102, kAuthorEvidenceRule, &error) == ErrorCode::SUCCESS);
    std::vector<std::string> field_ids{"1", "2"};
    assert(
        builder.RecordQuery(7, "entity-1", std::span<const std::string>(field_ids.data(), field_ids.size()), &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.DiffSnapshots(fixture.runtime.GetRevision(), &error) == ErrorCode::SUCCESS);
    assert(
        builder.AddPendingAction(2, 20, "pending migration item", &error) == ErrorCode::SUCCESS);
    assert(
        builder.AddNonAutomatableItem(
            "legacy rule bundle",
            "requires manual reimplementation",
            "author-tools",
            &error
        ) == ErrorCode::SUCCESS);
    WorldPackageMigrationPlan plan;
    plan.source_definition_version = kDefinitionVersion;
    plan.target_definition_version = kDefinitionVersion + 1;
    plan.source_time_domain_version = kTimeDomainVersion;
    plan.target_time_domain_version = kTimeDomainVersion + 1;
    plan.transformed_objects = "entity-1.kPreviewField";
    plan.keep_old_rules = false;
    plan.recovery_method = "restore last checkpoint before adoption";
    plan.acceptance_query_ids.push_back("q-1");
    plan.acceptance_query_ids.push_back("q-2");
    assert(builder.SetMigrationPlan(plan, &error) == ErrorCode::SUCCESS);
    assert(
        builder.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING, &error)
        == ErrorCode::SUCCESS);
    return builder.Document();
}

[[nodiscard]] std::string TempEvidencePath(const std::string& name) {
    return name + ".wae1";
}

} // namespace

void TestEvidenceBuilderIdentityAndCapacity() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(0, kLockFingerprint, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);
    assert(
        builder.SetIdentity(kReleaseFingerprint, 0, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);
    assert(
        builder.SetPreviewSessionId("", &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);
    assert(
        builder.SetPreviewSessionId("preview-001", &error) == ErrorCode::SUCCESS);
    assert(builder.Document().preview_session_id == "preview-001");

    WorldPackageAuthorEvidenceBuilder capacity_builder(fixture.runtime);
    assert(
        capacity_builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        capacity_builder.SetPreviewSessionId("preview-002", &error) == ErrorCode::SUCCESS);
    const u64 max_pending =
        static_cast<u64>(kWorldPackageAuthorEvidenceMaxPendingActions);
    for (u64 index = 1; index <= max_pending; ++index) {
        assert(
            capacity_builder.AddPendingAction(
                index,
                index * 10,
                "note",
                &error
            ) == ErrorCode::SUCCESS);
    }
    assert(
        capacity_builder.AddPendingAction(
            max_pending + 1,
            (max_pending + 1) * 10,
            "note",
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED);

    std::cout << "  TestEvidenceBuilderIdentityAndCapacity OK\n";
}

void TestEvidenceRecordActionMonotonic() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.SetPreviewSessionId("preview-mono", &error) == ErrorCode::SUCCESS);
    assert(
        builder.RecordAction(201, kAuthorEvidenceRule, &error) == ErrorCode::SUCCESS);
    assert(
        builder.RecordAction(202, kAuthorEvidenceRule, &error) == ErrorCode::SUCCESS);
    const auto& actions = builder.Document().actions;
    assert(actions.size() == 2);
    assert(actions[0].revision_before < actions[0].revision_after);
    assert(actions[1].revision_before < actions[1].revision_after);
    assert(actions[1].revision_before >= actions[0].revision_after);
    assert(actions[0].action_id != actions[1].action_id);
    assert(actions[0].request_key == 201);
    assert(actions[1].request_key == 202);
    std::cout << "  TestEvidenceRecordActionMonotonic OK\n";
}

void TestEvidenceRecordQueryMetadataOnly() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.SetPreviewSessionId("preview-queries", &error) == ErrorCode::SUCCESS);
    const u64 revision_before = static_cast<u64>(fixture.runtime.GetRevision());
    std::vector<std::string> field_ids{"1", "2"};
    assert(
        builder.RecordQuery(
            1,
            "entity-1",
            std::span<const std::string>(field_ids.data(), field_ids.size()),
            &error
        ) == ErrorCode::SUCCESS);
    assert(
        builder.RecordQuery(
            1,
            "entity-2",
            std::span<const std::string>(field_ids.data(), field_ids.size()),
            &error
        ) == ErrorCode::SUCCESS);
    assert(fixture.runtime.GetRevision() == revision_before);
    const auto& queries = builder.Document().queries;
    assert(queries.size() == 2);
    assert(queries[0].query_id == queries[1].query_id);
    assert(queries[0].subject_entity_id != queries[1].subject_entity_id);
    std::cout << "  TestEvidenceRecordQueryMetadataOnly OK\n";
}

void TestEvidenceDiffSnapshotsKindPresence() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.SetPreviewSessionId("preview-diff", &error) == ErrorCode::SUCCESS);
    assert(
        builder.RecordAction(301, kAuthorEvidenceRule, &error) == ErrorCode::SUCCESS);
    assert(
        builder.DiffSnapshots(
            fixture.runtime.GetRevision(),
            &error
        ) == ErrorCode::SUCCESS);
    const auto& diffs = builder.Document().field_diffs;
    assert(!diffs.empty());
    assert(diffs[0].kind == WorldPackageFieldDiffKind::PRESENCE);
    assert(diffs[0].present_before == false);
    assert(diffs[0].present_after == true);
    assert(diffs[0].integer_delta == 0);
    assert(diffs[0].revision_at == fixture.runtime.GetRevision());
    std::cout << "  TestEvidenceDiffSnapshotsKindPresence OK\n";
}

void TestEvidenceDiffSnapshotsMonotonicOrder() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.SetPreviewSessionId("preview-diff-order", &error) == ErrorCode::SUCCESS);
    assert(
        builder.RecordAction(401, kAuthorEvidenceRule, &error) == ErrorCode::SUCCESS);
    const u64 first = fixture.runtime.GetRevision();
    assert(
        builder.DiffSnapshots(first, &error) == ErrorCode::SUCCESS);
    assert(
        builder.RecordAction(402, kAuthorEvidenceRule, &error) == ErrorCode::SUCCESS);
    const u64 second = fixture.runtime.GetRevision();
    assert(
        builder.DiffSnapshots(second, &error) == ErrorCode::SUCCESS);
    const auto& diffs = builder.Document().field_diffs;
    assert(diffs.size() >= 2);
    for (std::size_t index = 1; index < diffs.size(); ++index) {
        assert(diffs[index].revision_at >= diffs[index - 1].revision_at);
    }
    assert(diffs.back().revision_at == second);
    std::cout << "  TestEvidenceDiffSnapshotsMonotonicOrder OK\n";
}

void TestEvidenceMigrationPlanRequiredForDecision() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.SetPreviewSessionId("preview-decision-empty", &error) == ErrorCode::SUCCESS);
    assert(
        builder.CommitDecision(
            WorldPackageAuthorEvidenceDecision::ADOPT_PENDING,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT);
    assert(
        builder.CommitDecision(
            WorldPackageAuthorEvidenceDecision::DISCARDED,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT);

    WorldPackageMigrationPlan plan;
    plan.source_definition_version = kDefinitionVersion;
    plan.target_definition_version = kDefinitionVersion + 1;
    plan.source_time_domain_version = kTimeDomainVersion;
    plan.target_time_domain_version = kTimeDomainVersion + 1;
    plan.transformed_objects = "entity.field";
    plan.recovery_method = "restore last checkpoint";
    assert(builder.SetMigrationPlan(plan, &error) == ErrorCode::SUCCESS);
    assert(
        builder.CommitDecision(
            WorldPackageAuthorEvidenceDecision::DISCARDED,
            &error
        ) == ErrorCode::SUCCESS);
    assert(builder.Document().decision == WorldPackageAuthorEvidenceDecision::DISCARDED);
    assert(builder.Document().phase == WorldPackageAuthorEvidencePhase::FROZEN);
    std::cout << "  TestEvidenceMigrationPlanRequiredForDecision OK\n";
}

void TestEvidenceDecisionConflictsWhenAlreadyFrozen() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.SetPreviewSessionId("preview-decision-conflict", &error) == ErrorCode::SUCCESS);
    WorldPackageMigrationPlan plan;
    plan.source_definition_version = kDefinitionVersion;
    plan.target_definition_version = kDefinitionVersion + 1;
    plan.source_time_domain_version = kTimeDomainVersion;
    plan.target_time_domain_version = kTimeDomainVersion + 1;
    plan.transformed_objects = "entity.field";
    plan.recovery_method = "restore last checkpoint";
    assert(builder.SetMigrationPlan(plan, &error) == ErrorCode::SUCCESS);
    assert(
        builder.CommitDecision(
            WorldPackageAuthorEvidenceDecision::ADOPT_PENDING,
            &error
        ) == ErrorCode::SUCCESS);
    assert(
        builder.CommitDecision(
            WorldPackageAuthorEvidenceDecision::DISCARDED,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_DECISION_CONFLICT);
    std::cout << "  TestEvidenceDecisionConflictsWhenAlreadyFrozen OK\n";
}

void TestEvidenceNonAutomatableItemCapacity() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.SetPreviewSessionId("preview-nonauto", &error) == ErrorCode::SUCCESS);
    for (u64 index = 1; index <= 64; ++index) {
        assert(
            builder.AddNonAutomatableItem(
                "target-" + std::to_string(index),
                "reason",
                "owner",
                &error
            ) == ErrorCode::SUCCESS);
    }
    assert(
        builder.AddNonAutomatableItem("target-65", "reason", "owner", &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED);
    std::cout << "  TestEvidenceNonAutomatableItemCapacity OK\n";
}

void TestEvidencePendingActionCapacity() {
    AuthorEvidenceFixture fixture;
    WorldPackageAuthorEvidenceBuilder builder(fixture.runtime);
    std::string error;
    assert(
        builder.SetIdentity(kReleaseFingerprint, kLockFingerprint, &error)
        == ErrorCode::SUCCESS);
    assert(
        builder.SetPreviewSessionId("preview-pending", &error) == ErrorCode::SUCCESS);
    for (u64 index = 1; index <= 128; ++index) {
        assert(
            builder.AddPendingAction(index, index * 100, "note", &error)
            == ErrorCode::SUCCESS);
    }
    assert(
        builder.AddPendingAction(129, 12900, "note", &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED);
    std::cout << "  TestEvidencePendingActionCapacity OK\n";
}

void TestEvidenceCodecRoundTrip() {
    const WorldPackageAuthorEvidence source = MakeFullDocument();
    std::vector<u8> encoded;
    std::string error;
    assert(
        WorldPackageAuthorEvidenceCodec::Encode(source, &encoded, &error)
        == ErrorCode::SUCCESS);
    WorldPackageAuthorEvidence decoded;
    assert(
        WorldPackageAuthorEvidenceCodec::Decode(encoded, &decoded, &error)
        == ErrorCode::SUCCESS);
    assert(decoded.release_fingerprint == source.release_fingerprint);
    assert(decoded.lock_fingerprint == source.lock_fingerprint);
    assert(decoded.world_id == source.world_id);
    assert(decoded.branch_id == source.branch_id);
    assert(decoded.time_domain == source.time_domain);
    assert(decoded.definition_version == source.definition_version);
    assert(decoded.time_domain_version == source.time_domain_version);
    assert(decoded.phase == source.phase);
    assert(decoded.decision == source.decision);
    assert(decoded.preview_session_id == source.preview_session_id);
    assert(decoded.actions.size() == source.actions.size());
    assert(decoded.actions[0].request_key == source.actions[0].request_key);
    assert(decoded.actions[1].rule_id == source.actions[1].rule_id);
    assert(decoded.queries.size() == source.queries.size());
    assert(decoded.queries[0].field_ids.size() == source.queries[0].field_ids.size());
    assert(decoded.field_diffs.size() == source.field_diffs.size());
    assert(decoded.pending_actions.size() == source.pending_actions.size());
    assert(decoded.non_automatable_items.size() == source.non_automatable_items.size());
    assert(decoded.migration_plan.source_definition_version
        == source.migration_plan.source_definition_version);
    assert(decoded.migration_plan.target_definition_version
        == source.migration_plan.target_definition_version);
    assert(decoded.migration_plan.keep_old_rules == source.migration_plan.keep_old_rules);
    assert(decoded.migration_plan.acceptance_query_ids.size()
        == source.migration_plan.acceptance_query_ids.size());
    assert(decoded.migration_plan.acceptance_query_ids[0]
        == source.migration_plan.acceptance_query_ids[0]);
    std::cout << "  TestEvidenceCodecRoundTrip OK\n";
}

void TestEvidenceCodecRejectsTruncatedAndChecksum() {
    const WorldPackageAuthorEvidence source = MakeFullDocument();
    std::vector<u8> encoded;
    std::string error;
    assert(
        WorldPackageAuthorEvidenceCodec::Encode(source, &encoded, &error)
        == ErrorCode::SUCCESS);

    std::vector<u8> truncated(encoded.begin(), encoded.end() - 1);
    (void)truncated.size();
    WorldPackageAuthorEvidence decoded;
    assert(
        WorldPackageAuthorEvidenceCodec::Decode(truncated, &decoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);

    std::vector<u8> bad_checksum = encoded;
    bad_checksum[encoded.size() - 1] ^= 0xFFu;
    assert(
        WorldPackageAuthorEvidenceCodec::Decode(bad_checksum, &decoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);

    std::vector<u8> bad_magic = encoded;
    bad_magic[0] ^= 0xFFu;
    assert(
        WorldPackageAuthorEvidenceCodec::Decode(bad_magic, &decoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);

    std::vector<u8> bad_version = encoded;
    bad_version[6] = 2;
    bad_version[7] = 0;
    bad_version[8] = 0;
    bad_version[9] = 0;
    assert(
        WorldPackageAuthorEvidenceCodec::Decode(bad_version, &decoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION);

    std::vector<u8> extra_tail = encoded;
    extra_tail.push_back(0u);
    extra_tail.push_back(0u);
    assert(
        WorldPackageAuthorEvidenceCodec::Decode(extra_tail, &decoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);

    std::vector<u8> header_only(encoded.begin(), encoded.begin() + 24);
    assert(
        WorldPackageAuthorEvidenceCodec::Decode(header_only, &decoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);

    std::cout << "  TestEvidenceCodecRejectsTruncatedAndChecksum OK\n";
}

void TestEvidenceCodecRejectsInvalidEnumAndOrder() {
    WorldPackageAuthorEvidence bad;
    bad.schema_version = kWorldPackageAuthorEvidenceSchemaVersion;
    bad.release_fingerprint = kReleaseFingerprint;
    bad.lock_fingerprint = kLockFingerprint;
    bad.world_id = kWorldId;
    bad.branch_id = kBranchId;
    bad.time_domain = kTimeDomain;
    bad.definition_version = kDefinitionVersion;
    bad.time_domain_version = kTimeDomainVersion;
    bad.phase = static_cast<WorldPackageAuthorEvidencePhase>(9);
    bad.preview_session_id = "preview";
    std::string error;
    std::vector<u8> encoded;
    assert(
        WorldPackageAuthorEvidenceCodec::Encode(bad, &encoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);

    WorldPackageAuthorEvidence non_monotonic = MakeFullDocument();
    non_monotonic.decision = WorldPackageAuthorEvidenceDecision::NONE;
    non_monotonic.phase = WorldPackageAuthorEvidencePhase::COLLECTING;
    assert(non_monotonic.actions.size() >= 1);
    non_monotonic.actions[0].revision_after = 0;
    assert(
        non_monotonic.actions[0].revision_before >= non_monotonic.actions[0].revision_after);
    assert(
        WorldPackageAuthorEvidenceCodec::Encode(non_monotonic, &encoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);

    WorldPackageAuthorEvidence empty_query_id = MakeFullDocument();
    empty_query_id.decision = WorldPackageAuthorEvidenceDecision::NONE;
    empty_query_id.phase = WorldPackageAuthorEvidencePhase::COLLECTING;
    empty_query_id.migration_plan.acceptance_query_ids.push_back("");
    assert(
        WorldPackageAuthorEvidenceCodec::Encode(empty_query_id, &encoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID);
    std::cout << "  TestEvidenceCodecRejectsInvalidEnumAndOrder OK\n";
}

void TestEvidenceCodecRejectsCapacityOverflow() {
    WorldPackageAuthorEvidence source = MakeFullDocument();
    source.decision = WorldPackageAuthorEvidenceDecision::NONE;
    source.phase = WorldPackageAuthorEvidencePhase::COLLECTING;
    while (source.actions.size() <= kWorldPackageAuthorEvidenceMaxActions) {
        source.actions.push_back(source.actions.back());
    }
    std::string error;
    std::vector<u8> encoded;
    assert(
        WorldPackageAuthorEvidenceCodec::Encode(source, &encoded, &error)
        == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED);
    std::cout << "  TestEvidenceCodecRejectsCapacityOverflow OK\n";
}

void TestEvidenceStoreSaveAndReplaceFailure() {
    const WorldPackageAuthorEvidence source = MakeFullDocument();
    const std::string path = TempEvidencePath("author-evidence-save");
    auto receipt = WorldPackageAuthorEvidenceStore::SaveToFile(source, path);
    assert(receipt.Succeeded());
    assert(receipt.encoded && receipt.written && receipt.replaced);
    assert(receipt.bytes > 24);

    WorldPackageAuthorEvidence loaded;
    std::string error;
    assert(
        WorldPackageAuthorEvidenceStore::LoadFromFile(path, &loaded, &error)
        == ErrorCode::SUCCESS);
    assert(loaded.decision == source.decision);
    assert(loaded.actions.size() == source.actions.size());

    const std::string unreadable = "./no_such_dir/author-evidence-write.wae1";
    auto bad_receipt = WorldPackageAuthorEvidenceStore::SaveToFile(
        source,
        unreadable,
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(!bad_receipt.Succeeded());
    assert(bad_receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_WRITE_FAILED);
    assert(bad_receipt.encoded && !bad_receipt.written && !bad_receipt.replaced);
    std::cout << "  TestEvidenceStoreSaveAndReplaceFailure OK\n";
}

void TestEvidenceStoreSaveDoesNotTruncateOnEncodeFailure() {
    WorldPackageAuthorEvidence source = MakeFullDocument();
    const std::string path = TempEvidencePath("author-evidence-encode-fail");
    auto ok_receipt = WorldPackageAuthorEvidenceStore::SaveToFile(source, path);
    assert(ok_receipt.Succeeded());
    std::ifstream ok_stream(path, std::ios::binary);
    std::vector<u8> original((std::istreambuf_iterator<char>(ok_stream)),
        std::istreambuf_iterator<char>());
    ok_stream.close();

    WorldPackageAuthorEvidence oversized = source;
    oversized.decision = WorldPackageAuthorEvidenceDecision::NONE;
    oversized.phase = WorldPackageAuthorEvidencePhase::COLLECTING;
    while (oversized.actions.size() <= kWorldPackageAuthorEvidenceMaxActions) {
        oversized.actions.push_back(oversized.actions.back());
    }
    auto fail_receipt = WorldPackageAuthorEvidenceStore::SaveToFile(oversized, path);
    assert(!fail_receipt.Succeeded());
    assert(fail_receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED);
    assert(!fail_receipt.encoded && !fail_receipt.written && !fail_receipt.replaced);

    std::ifstream after_stream(path, std::ios::binary);
    std::vector<u8> after((std::istreambuf_iterator<char>(after_stream)),
        std::istreambuf_iterator<char>());
    after_stream.close();
    assert(after == original);
    std::cout << "  TestEvidenceStoreSaveDoesNotTruncateOnEncodeFailure OK\n";
}

void TestEvidenceStoreSyncFileFailure() {
    const WorldPackageAuthorEvidence source = MakeFullDocument();
    const std::string path = TempEvidencePath("author-evidence-sync-fail");
    auto ok_receipt = WorldPackageAuthorEvidenceStore::SaveToFile(source, path);
    assert(ok_receipt.Succeeded());
    assert(ok_receipt.synced_file);

    std::ifstream before_stream(path, std::ios::binary);
    std::vector<u8> original((std::istreambuf_iterator<char>(before_stream)),
        std::istreambuf_iterator<char>());
    before_stream.close();

    WorldPackageAuthorEvidence updated = source;
    updated.preview_session_id = "preview-sync-fail";
    auto fail_receipt = WorldPackageAuthorEvidenceStore::SaveToFile(
        updated,
        path,
        nullptr,
        {},
        [](std::string* error_message) {
            if (error_message != nullptr) *error_message = "injected fsync failure";
            return false;
        }
    );
    assert(!fail_receipt.Succeeded());
    assert(fail_receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(fail_receipt.encoded && fail_receipt.written);
    assert(fail_receipt.synced_file == false);
    assert(fail_receipt.synced_dir == false);
    assert(fail_receipt.replaced == false);

    std::ifstream after_stream(path, std::ios::binary);
    std::vector<u8> after((std::istreambuf_iterator<char>(after_stream)),
        std::istreambuf_iterator<char>());
    after_stream.close();
    assert(after == original);
    std::cout << "  TestEvidenceStoreSyncFileFailure OK\n";
}

void TestEvidenceStoreLockAcquireFailure() {
    const WorldPackageAuthorEvidence source = MakeFullDocument();
    const std::string path = TempEvidencePath("author-evidence-lock-fail");
    auto remove_ec = std::error_code();
    std::filesystem::remove(path, remove_ec);
    std::filesystem::remove(path + ".tmp", remove_ec);
    std::filesystem::remove(path + ".lock", remove_ec);

    bool lock_called = false;
    auto receipt = WorldPackageAuthorEvidenceStore::SaveToFile(
        source,
        path,
        nullptr,
        {},
        {},
        {},
        [&lock_called](const std::string&, std::string*) {
            lock_called = true;
            return false;
        }
    );
    assert(lock_called);
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(receipt.lock_acquired == false);
    assert(!receipt.Succeeded());
    assert(!receipt.encoded && !receipt.written && !receipt.replaced);
    assert(!receipt.synced_file && !receipt.synced_dir);
    assert(!std::filesystem::exists(path));
    assert(!std::filesystem::exists(path + ".tmp"));
    std::filesystem::remove(path + ".lock", remove_ec);
    std::cout << "  TestEvidenceStoreLockAcquireFailure OK\n";
}

void TestEvidenceStoreLoadFromFileRecoversFromLeftoverTmp() {
    WorldPackageAuthorEvidence v1 = MakeFullDocument();
    WorldPackageAuthorEvidence v2 = MakeFullDocument();
    v2.release_fingerprint = v1.release_fingerprint + 1;

    const std::string path = TempEvidencePath("author-evidence-recover");
    auto remove_ec = std::error_code();
    std::filesystem::remove(path, remove_ec);
    std::filesystem::remove(path + ".tmp", remove_ec);
    std::filesystem::remove(path + ".lock", remove_ec);

    auto receipt_v1 = WorldPackageAuthorEvidenceStore::SaveToFile(v1, path);
    assert(receipt_v1.Succeeded());
    auto receipt_v2 = WorldPackageAuthorEvidenceStore::SaveToFile(v2, path);
    assert(receipt_v2.Succeeded());

    std::error_code copy_ec;
    std::filesystem::copy_file(
        path,
        path + ".tmp",
        std::filesystem::copy_options::overwrite_existing,
        copy_ec
    );
    assert(!copy_ec);
    std::filesystem::remove(path, copy_ec);
    assert(!std::filesystem::exists(path));

    WorldPackageAuthorEvidence loaded;
    std::string error;
    assert(
        WorldPackageAuthorEvidenceStore::LoadFromFile(path, &loaded, &error)
        == ErrorCode::SUCCESS
    );
    assert(std::filesystem::exists(path));
    assert(!std::filesystem::exists(path + ".tmp"));
    assert(loaded.release_fingerprint == v2.release_fingerprint);
    assert(loaded.release_fingerprint != v1.release_fingerprint);
    std::filesystem::remove(path, remove_ec);
    std::filesystem::remove(path + ".lock", remove_ec);
    std::cout << "  TestEvidenceStoreLoadFromFileRecoversFromLeftoverTmp OK\n";
}

int main() {
    std::cout << "WorldPackageAuthorEvidence contract tests\n";
    TestEvidenceBuilderIdentityAndCapacity();
    TestEvidenceRecordActionMonotonic();
    TestEvidenceRecordQueryMetadataOnly();
    TestEvidenceDiffSnapshotsKindPresence();
    TestEvidenceDiffSnapshotsMonotonicOrder();
    TestEvidenceMigrationPlanRequiredForDecision();
    TestEvidenceDecisionConflictsWhenAlreadyFrozen();
    TestEvidenceNonAutomatableItemCapacity();
    TestEvidencePendingActionCapacity();
    TestEvidenceCodecRoundTrip();
    TestEvidenceCodecRejectsTruncatedAndChecksum();
    TestEvidenceCodecRejectsInvalidEnumAndOrder();
    TestEvidenceCodecRejectsCapacityOverflow();
    TestEvidenceStoreSaveAndReplaceFailure();
    TestEvidenceStoreSaveDoesNotTruncateOnEncodeFailure();
    TestEvidenceStoreSyncFileFailure();
    TestEvidenceStoreLockAcquireFailure();
    TestEvidenceStoreLoadFromFileRecoversFromLeftoverTmp();
    std::cout << "WorldPackageAuthorEvidence contract tests OK\n";
    return 0;
}
