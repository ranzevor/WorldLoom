#include <worldloom/package/world_package_author_adoption.hpp>

#include <cstdio>
#include <barrier>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

using namespace worldloom::kernel;
using namespace worldloom::package;
using worldloom::core::ErrorCode;

namespace {
int checks = 0;
int failures = 0;
void Check(bool ok, const char* label) {
    ++checks;
    if (!ok) ++failures;
    std::cout << (ok ? "PASS " : "FAIL ") << label << '\n';
}

struct Fixture {
    WorldRuntime trunk{{61, 12}, 3, 0, 17, 23};
    WorldRuntime fork{{61, 13}, 3, 0, 17, 23};
    WorldCheckpoint baseline;
    WorldPackageAuthorEvidence evidence;
    WorldCheckpointMigration migration = [](const WorldCheckpoint& source,
        WorldCheckpoint* target, std::string*) {
        *target = source;
        target->definition_version = 18;
        target->time_domain_version = 24;
        return ErrorCode::SUCCESS;
    };
    WorldPackageAuthorAdoptionRuleInstaller installer = [](WorldRuntime& runtime,
        const std::vector<std::string>&, std::string*) {
        return runtime.RegisterRule(903, [](const ActionSnapshot& snapshot) {
            ActionEvaluation result;
            result.state = ActionState::COMPLETED;
            result.mutations.push_back({snapshot.request.target, 91, MutationOp::ADD,
                PropertyValue(worldloom::core::i64{std::stoll(snapshot.request.parameters)})});
            return result;
        });
    };
    Fixture() {
        Check(trunk.CreateEntity({1}, {{91, PropertyValue(worldloom::core::i64{10})}}).Succeeded(),
            "fixture creates a real entity");
        baseline = trunk.ExportCheckpoint();
        WorldCheckpoint branch;
        Check(trunk.ExportCheckpointForBranch(fork.GetAddress(), &branch) == ErrorCode::SUCCESS &&
            fork.RestoreCheckpoint(branch) == ErrorCode::SUCCESS, "fixture restores a real branch");
        evidence.release_fingerprint = 8842;
        evidence.lock_fingerprint = 7731;
        evidence.world_id = 61;
        evidence.branch_id = 13;
        evidence.time_domain = 3;
        evidence.definition_version = 17;
        evidence.time_domain_version = 23;
        evidence.preview_session_id = "integrity-preview";
        evidence.phase = WorldPackageAuthorEvidencePhase::FROZEN;
        evidence.decision = WorldPackageAuthorEvidenceDecision::ADOPT_PENDING;
        WorldPackageAuthorEvidenceAction action;
        action.request_key = 101;
        action.action_id = 1;
        action.revision_before = 1;
        action.revision_after = 2;
        action.rule_id = "903";
        action.request.address = fork.GetAddress();
        action.request.actor = {1};
        action.request.target = {1};
        action.request.rule_id = 903;
        action.request.request_id = 101;
        action.request.parameters = "101";
        evidence.actions.push_back(action);
        evidence.migration_plan = {17, 18, 23, 24, "recorded actions", false,
            "restore baseline", {}};
    }
    WorldPackageAuthorAdoptionInput Input() {
        return {&evidence, &baseline, &trunk, &fork, installer, &migration, installer, 8842, 7731, {}};
    }
};

void DiffChecks() {
    WorldSnapshot before;
    before.entities.emplace(PersistentIdentity{1}, EntityState{{1},
        {{91, PropertyValue(worldloom::core::i64{10})}, {92, PropertyValue("unchanged")}}});
    WorldPackageAuthorAdoptionPatchSet set;
    std::string error;
    Check(BuildPatchesFromSnapshotDiff(before, before, &set, &error) == ErrorCode::SUCCESS &&
        set.patches.empty() && set.identity_to_slot.empty(), "unchanged TEXT produces no patches or slots");
    auto after = before;
    after.entities.at({1}).fields[91] = PropertyValue(worldloom::core::i64{11});
    set = {};
    Check(BuildPatchesFromSnapshotDiff(before, after, &set, &error) == ErrorCode::SUCCESS &&
        set.patches.size() == 1, "only changed fields are projected");
    set = {};
    set.patches.push_back({});
    set.identity_to_slot.emplace(99, 7);
    WorldSnapshot empty;
    Check(BuildPatchesFromSnapshotDiff(empty, after, &set, &error) != ErrorCode::SUCCESS &&
        set.patches.size() == 1 && set.identity_to_slot.size() == 1,
        "unmappable value preserves all prior output and indices");
    set = {};
    after = before;
    after.entities.at({1}).fields.erase(91);
    Check(BuildPatchesFromSnapshotDiff(before, after, &set, &error) != ErrorCode::SUCCESS,
        "scalar adapter explicitly rejects deletion");
    set = {};
    after = {};
    after.entities.emplace(PersistentIdentity{1}, EntityState{{1}, {{91, PropertyValue(worldloom::core::i64{-1})}}});
    after.entities.emplace(PersistentIdentity{2}, EntityState{{2}, {{91, PropertyValue(worldloom::core::u64{3})}}});
    Check(BuildPatchesFromSnapshotDiff(empty, after, &set, &error) == ErrorCode::SUCCESS &&
        set.patches.size() == 2 && set.patches[0].component_type_id != set.patches[1].component_type_id,
        "same field signedness has distinct mapping");
}

void AdoptionChecks() {
    {
        Fixture f;
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        const auto code = AdoptTo(input, &output);
        Check(code == ErrorCode::SUCCESS, "valid candidate is prepared");
        Check(f.fork.GetRevision() == 1 && f.trunk.GetRevision() == 1,
            "preparation preserves both caller runtimes");
        Check(output.migrated_checkpoint.actions.size() == 1 &&
            output.migrated_checkpoint.receipts.size() == 1 &&
            output.migrated_checkpoint.events.size() == 2 &&
            output.migrated_checkpoint.revision == 2 && output.migrated_checkpoint.next_action_id == 2,
            "candidate includes actions events retry cache revision and sequence");
    }
    {
        Fixture f;
        auto input = f.Input();
        input.fork_source_runtime = &f.trunk;
        WorldPackageAuthorAdoptionOutput output;
        const auto code = AdoptTo(input, &output);
        Check(code == ErrorCode::SUCCESS && f.trunk.GetRevision() == 1,
            "aliased fork input cannot mutate formal state");
    }
    {
        Fixture f;
        auto second = f.evidence.actions.front();
        second.request_key = 102;
        second.action_id = 2;
        second.revision_before = 2;
        second.revision_after = 3;
        second.rule_id = "904";
        second.request.rule_id = 904;
        second.request.request_id = 102;
        f.evidence.actions.push_back(second);
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        output.migrated_checkpoint.revision = 999;
        Check(AdoptTo(input, &output) != ErrorCode::SUCCESS &&
            f.fork.GetRevision() == 1 && f.trunk.GetRevision() == 1 &&
            output.migrated_checkpoint.revision == 999,
            "second action failure preserves source formal state and old delivery");
    }
    {
        Fixture f;
        f.evidence.world_id = 999;
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) != ErrorCode::SUCCESS,
            "foreign evidence identity is rejected");
    }
    {
        Fixture f;
        Check(f.trunk.CreateEntity({2}, {{91, PropertyValue(worldloom::core::i64{5})}}).Succeeded(),
            "fixture changes trunk after checkpoint");
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) != ErrorCode::SUCCESS,
            "stale trunk checkpoint is rejected");
    }
    {
        Fixture f;
        f.evidence.actions[0].rule_id = "903garbage";
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) != ErrorCode::SUCCESS,
            "trailing rule id garbage is rejected");
    }
    {
        Fixture f;
        f.migration = [](const WorldCheckpoint& source, WorldCheckpoint* target, std::string*) {
            *target = source;
            return ErrorCode::SUCCESS;
        };
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) != ErrorCode::SUCCESS,
            "wrong migration versions are rejected without implicit overwrite");
    }
    {
        Fixture f;
        f.installer = [](WorldRuntime&, const std::vector<std::string>&, std::string*) -> ErrorCode {
            throw std::runtime_error("installer failure");
        };
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        bool rejected = false;
        try { rejected = AdoptTo(input, &output) != ErrorCode::SUCCESS; }
        catch (...) {}
        Check(rejected && f.fork.GetRevision() == 1,
            "installer exceptions become failed receipts without source changes");
    }
}

void EvidenceChecks() {
    WorldRuntime runtime{{61, 13}, 3, 0, 17, 23};
    Check(runtime.CreateEntity({7}, {{1, PropertyValue(std::numeric_limits<worldloom::core::i64>::min())},
        {2, PropertyValue(std::numeric_limits<worldloom::core::u64>::max())}, {3, PropertyValue(0.0)},
        {4, PropertyValue("old")}, {5, PropertyValue(true)}}).Succeeded(),
        "typed fixture includes every supported stored value kind");
    Check(runtime.RegisterRule(911, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        result.mutations = {{snapshot.request.target, 1, MutationOp::SET,
            PropertyValue(std::numeric_limits<worldloom::core::i64>::max())},
            {snapshot.request.target, 2, MutationOp::SET, PropertyValue(worldloom::core::u64{0})},
            {snapshot.request.target, 3, MutationOp::SET, PropertyValue(-0.0)},
            {snapshot.request.target, 4, MutationOp::SET, PropertyValue(snapshot.request.parameters)},
            {snapshot.request.target, 5, MutationOp::SET, PropertyValue(false)},
            {snapshot.request.target, 6, MutationOp::SET, PropertyValue("present")}};
        return result;
    }) == ErrorCode::SUCCESS, "typed fixture registers actual transformations");
    WorldPackageAuthorEvidenceBuilder builder(runtime);
    Check(builder.SetIdentity(88, 77) == ErrorCode::SUCCESS &&
        builder.SetPreviewSessionId("typed-preview") == ErrorCode::SUCCESS,
        "typed evidence has source identity");
    Check(builder.DiffSnapshots(runtime.GetRevision()) == ErrorCode::SUCCESS &&
        builder.Document().field_diffs.size() == 5, "first typed diff preserves actual field presence");
    ActionRequest request;
    request.address = runtime.GetAddress();
    request.actor = {7};
    request.target = {7};
    request.rule_id = 911;
    request.request_id = 3001;
    request.at_time = 4;
    request.parameters = std::string("new\0text", 8);
    Check(builder.RecordAction(request) == ErrorCode::SUCCESS,
        "full request records embedded NUL parameter and explicit time");
    const auto recorded = builder.Document();
    const auto committed = runtime.ExportCheckpoint();
    Check(builder.RecordAction(request) == ErrorCode::SUCCESS && builder.Document() == recorded &&
        runtime.ExportCheckpoint() == committed, "identical builder retry is a complete no-op");
    auto changed_request = request;
    changed_request.parameters += "different";
    Check(builder.RecordAction(changed_request) == ErrorCode::ERR_WORLD_REQUEST_CONFLICT &&
        builder.Document() == recorded && runtime.ExportCheckpoint() == committed,
        "builder rejects same key with different content atomically");
    Check(builder.DiffSnapshots(runtime.GetRevision()) == ErrorCode::SUCCESS &&
        builder.Document().field_diffs.size() == 11, "typed diff records exactly six real changes");
    if (builder.Document().field_diffs.size() < 11) return;
    Check(builder.Document().field_diffs[5].kind == WorldPackageFieldDiffKind::VALUE &&
        builder.Document().field_diffs[5].before_value == PropertyValue(std::numeric_limits<worldloom::core::i64>::min()) &&
        builder.Document().field_diffs[5].after_value == PropertyValue(std::numeric_limits<worldloom::core::i64>::max()),
        "integer delta overflow falls back to exact values");
    Check(builder.Document().field_diffs[7].before_value != builder.Document().field_diffs[7].after_value,
        "real signed zero is a visible representation change");
    Check(!builder.Document().field_diffs[10].present_before &&
        builder.Document().field_diffs[10].after_value == PropertyValue("present"),
        "new field has explicit absent-before metadata");
    auto abstract_before = runtime.Snapshot().entities;
    abstract_before.at({7}).fields[6] = PropertyValue{};
    const auto abstract_diff = worldloom::package::detail::TypedEvidenceDiff(abstract_before, runtime.Snapshot().entities, runtime.GetRevision());
    Check(abstract_diff.size() == 1 && abstract_diff[0].present_before &&
        abstract_diff[0].before_value.Kind() == PropertyValueKind::NONE,
        "typed diagnostic distinguishes present NONE from absent without storing NONE in runtime");
    const auto after_diff = builder.Document();
    Check(builder.DiffSnapshots(runtime.GetRevision()) == ErrorCode::SUCCESS &&
        builder.Document() == after_diff, "unchanged typed snapshot appends nothing");
    Check(builder.DiffSnapshots(runtime.GetRevision() + 1) != ErrorCode::SUCCESS &&
        builder.Document() == after_diff, "diff rejects a claimed future revision without changing ledger");
    std::vector<worldloom::core::u8> bytes;
    WorldPackageAuthorEvidence decoded;
    Check(WorldPackageAuthorEvidenceCodec::Encode(builder.Document(), &bytes) == ErrorCode::SUCCESS &&
        WorldPackageAuthorEvidenceCodec::Decode(bytes, &decoded) == ErrorCode::SUCCESS &&
        decoded == builder.Document(), "schema 2 roundtrip retains every request and typed value");
    WorldPackageMigrationPlan plan{17, 17, 23, 23, "revalidated actions", false, "restore checkpoint", {}};
    Check(builder.SetMigrationPlan(plan) == ErrorCode::SUCCESS &&
        builder.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING) == ErrorCode::SUCCESS,
        "adoption without semantic version changes can freeze");
    const auto frozen = builder.Document();
    Check(builder.SetIdentity(1, 2) != ErrorCode::SUCCESS && builder.SetPreviewSessionId("other") != ErrorCode::SUCCESS &&
        builder.SetMigrationPlan(plan) != ErrorCode::SUCCESS &&
        builder.AddPendingAction(1, 1, "pending") != ErrorCode::SUCCESS &&
        builder.AddNonAutomatableItem("x", "y", "z") != ErrorCode::SUCCESS &&
        builder.Document() == frozen, "all metadata mutation paths reject a frozen ledger");
    auto bad = frozen;
    bad.actions[0].request.actor = {};
    std::vector<worldloom::core::u8> preserved{9, 8, 7};
    Check(WorldPackageAuthorEvidenceCodec::Encode(bad, &preserved) != ErrorCode::SUCCESS &&
        preserved == std::vector<worldloom::core::u8>{9, 8, 7}, "invalid full request preserves encoded output");
    bad = frozen;
    bad.actions[0].rule_id = "18446744073709551616";
    Check(WorldPackageAuthorEvidenceCodec::Validate(bad) != ErrorCode::SUCCESS,
        "overflowing rule identity is rejected");
    bad = frozen;
    bad.actions.push_back(bad.actions[0]);
    Check(WorldPackageAuthorEvidenceCodec::Validate(bad) != ErrorCode::SUCCESS,
        "duplicate source request keys are rejected");
    bad = frozen;
    bad.actions[0].request.parameters.assign(kWorldPackageAuthorEvidenceMaxPayloadBytes, 'x');
    Check(WorldPackageAuthorEvidenceCodec::Encode(bad, &preserved) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED &&
        preserved == std::vector<worldloom::core::u8>{9, 8, 7}, "byte payload limit protects output before excessive allocation");
    auto corrupt = bytes;
    corrupt.pop_back();
    const auto old_decoded = decoded;
    Check(WorldPackageAuthorEvidenceCodec::Decode(corrupt, &decoded) != ErrorCode::SUCCESS && decoded == old_decoded,
        "truncated frame preserves prior decoded evidence");
}

void LongActionChecks() {
    WorldRuntime trunk{{61, 12}, 3, 0, 17, 23};
    WorldRuntime fork{{61, 13}, 3, 0, 17, 23};
    Check(trunk.CreateEntity({7}, {{91, PropertyValue(worldloom::core::i64{20})}}).Succeeded() &&
        trunk.CreateEntity({9}, {{30, PropertyValue(worldloom::core::i64{5})}, {31, PropertyValue("idle")}}).Succeeded(),
        "long action fixture has separate actor target and nonempty resource");
    const std::string parameters("repair\0tool", 11);
    auto evaluator = [parameters](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        if (snapshot.request.actor != PersistentIdentity{7} || snapshot.request.target != PersistentIdentity{9} ||
            snapshot.request.parameters != parameters) {
            result.state = ActionState::REJECTED;
            result.reason = "wrong subject or parameter";
            return result;
        }
        result.state = snapshot.request.action_id == 0 ? ActionState::RUNNING : snapshot.request.requested_state;
        if (snapshot.request.action_id == 0) result.reservation_mutations.push_back(
            {{9}, 30, MutationOp::ADD, PropertyValue(worldloom::core::i64{-2})});
        if (result.state == ActionState::COMPLETED) result.mutations.push_back(
            {{9}, 31, MutationOp::SET, PropertyValue("repaired")});
        return result;
    };
    Check(trunk.RegisterRule(912, evaluator) == ErrorCode::SUCCESS,
        "long action rule checks actual actors parameters stages and effects");
    auto baseline = trunk.ExportCheckpoint();
    WorldCheckpoint branch;
    Check(trunk.ExportCheckpointForBranch(fork.GetAddress(), &branch) == ErrorCode::SUCCESS &&
        fork.RestoreCheckpoint(branch) == ErrorCode::SUCCESS &&
        fork.RegisterRule(912, evaluator) == ErrorCode::SUCCESS, "long preview uses an actual formal branch");
    WorldPackageAuthorEvidenceBuilder builder(fork);
    Check(builder.SetIdentity(88, 77) == ErrorCode::SUCCESS && builder.SetPreviewSessionId("long-preview") == ErrorCode::SUCCESS,
        "long preview identity is locked");
    ActionRequest request;
    request.address = fork.GetAddress();
    request.actor = {7}; request.target = {9}; request.rule_id = 912; request.request_id = 2001;
    request.parameters = parameters; request.requested_state = ActionState::RUNNING;
    Check(builder.RecordAction(request, RequestKind::START_LONG_ACTION) == ErrorCode::SUCCESS,
        "builder records a real long action start");
    if (builder.Document().actions.empty()) return;
    const auto source_id = builder.Document().actions[0].action_id;
    std::string phase_error;
    const auto waiting = builder.RecordAdvanceLongAction(source_id, ActionState::WAITING, 1, 2002, &phase_error);
    if (waiting != ErrorCode::SUCCESS) std::cout << "waiting code=" << static_cast<worldloom::core::u32>(waiting) << " " << phase_error << '\n';
    const auto resumed = builder.RecordAdvanceLongAction(source_id, ActionState::RUNNING, 2, 2003, &phase_error);
    const auto completed = builder.RecordAdvanceLongAction(source_id, ActionState::COMPLETED, 3, 2004, &phase_error);
    if (completed != ErrorCode::SUCCESS) std::cout << "completion code=" << static_cast<worldloom::core::u32>(completed) << " " << phase_error << '\n';
    Check(waiting == ErrorCode::SUCCESS && resumed == ErrorCode::SUCCESS && completed == ErrorCode::SUCCESS,
        "builder records actual waiting resume and completion phases");
    WorldPackageMigrationPlan plan{17, 17, 23, 23, "actions", true, "restore baseline", {}};
    Check(builder.SetMigrationPlan(plan) == ErrorCode::SUCCESS &&
        builder.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING) == ErrorCode::SUCCESS,
        "long action evidence is frozen for same-version adoption");
    auto evidence = builder.Document();
    const auto preview_done = fork.ExportCheckpoint();
    // 正式分支已有不同的新行动，源 ID 不能直接当成正式行动 ID。
    Check(trunk.RegisterRule(913, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result; result.state = ActionState::COMPLETED;
        result.mutations.push_back({snapshot.request.actor, 91, MutationOp::ADD, PropertyValue(worldloom::core::i64{1})});
        return result;
    }) == ErrorCode::SUCCESS, "formal branch registers unrelated work");
    ActionRequest unrelated;
    unrelated.address = trunk.GetAddress(); unrelated.actor = {7}; unrelated.rule_id = 913; unrelated.request_id = 4001;
    Check(trunk.SubmitAction(unrelated).Succeeded(), "formal branch commits unrelated history before adoption");
    baseline = trunk.ExportCheckpoint();
    WorldPackageAuthorAdoptionInput input{&evidence, &baseline, &trunk, &fork, {}, nullptr, {}, 88, 77, {}};
    WorldPackageAuthorAdoptionOutput output;
    Check(AdoptTo(input, &output) == ErrorCode::SUCCESS,
        "complete long sequence revalidates on current formal state with registered rules");
    if (!output.prepared_runtime) return;
    Check(trunk.ExportCheckpoint() == baseline && fork.ExportCheckpoint() == preview_done,
        "long candidate leaves actual preview and formal state intact");
    const auto& cp = output.migrated_checkpoint;
    Check(cp.actions.size() == 2 && cp.receipts.size() == 5 && cp.active_actions.empty() && cp.time == 3 &&
        cp.actions.at(2).phases.size() == 4 && cp.actions.at(2).state == ActionState::COMPLETED,
        "candidate retains unrelated history and every long phase receipt");
    Check(output.adopted_requests.size() == 4 && output.adopted_requests[0].actor == PersistentIdentity{7} &&
        output.adopted_requests[0].target == PersistentIdentity{9} && output.adopted_requests[0].parameters == parameters &&
        output.adopted_requests[1].action_id == 2 && output.adopted_requests[3].at_time == 3,
        "full request subjects parameters time and rebased long ids are delivered");
    Check(std::get<worldloom::core::i64>(cp.entities.at({9}).fields.at(30).StorageValue()) == 3 &&
        cp.entities.at({9}).fields.at(31) == PropertyValue("repaired") &&
        std::get<worldloom::core::i64>(cp.entities.at({7}).fields.at(91).StorageValue()) == 21,
        "formal result preserves unrelated work and consumes reservation once");
    Check(output.typed_diffs.size() == 2 && !output.scalar_projection_complete && output.fork_patches.empty(),
        "TEXT adoption uses complete state and typed explanation instead of a partial scalar projection");
    Check(CommitAuthorAdoption(trunk, output) == ErrorCode::SUCCESS && trunk.ExportCheckpoint() == cp,
        "formal commit publishes the exact full candidate");
    const auto adopted = trunk.ExportCheckpoint();
    Check(CommitAuthorAdoption(trunk, output) == ErrorCode::ERR_WORLD_STALE_REVISION && trunk.ExportCheckpoint() == adopted,
        "same prepared token cannot publish twice");
    baseline = adopted;
    WorldPackageAuthorAdoptionOutput retry;
    Check(AdoptTo(input, &retry) == ErrorCode::SUCCESS && retry.migrated_checkpoint == adopted &&
        retry.typed_diffs.empty(), "repreparing adopted evidence uses caches even after old phase times");
    Check(CommitAuthorAdoption(trunk, retry) == ErrorCode::SUCCESS && trunk.ExportCheckpoint() == adopted,
        "fresh retry boundary causes no duplicate resource effects or events");
    WorldRuntime restored{{61, 12}, 3, 0, 17, 23};
    Check(restored.RegisterRule(912, evaluator) == ErrorCode::SUCCESS && restored.RestoreCheckpoint(adopted) == ErrorCode::SUCCESS,
        "new runtime restores full nonempty long action history");
    Check(restored.StartLongAction(output.adopted_requests[0]).Succeeded() &&
        restored.AdvanceLongAction(2, ActionState::WAITING, 1, 2002).Succeeded() &&
        restored.AdvanceLongAction(2, ActionState::RUNNING, 2, 2003).Succeeded() &&
        restored.AdvanceLongAction(2, ActionState::COMPLETED, 3, 2004).Succeeded() && restored.ExportCheckpoint() == adopted,
        "restored retries return phase caches without replaying terminal actions");
    evidence.actions[0].request.parameters += "conflicting";
    Check(AdoptTo(input, &retry) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID &&
        trunk.ExportCheckpoint() == adopted, "inconsistent long-phase subject metadata is rejected before replay");
    for (std::size_t i = 1; i < evidence.actions.size(); ++i) evidence.actions[i].request.parameters += "conflicting";
    Check(AdoptTo(input, &retry) == ErrorCode::ERR_WORLD_REQUEST_CONFLICT && trunk.ExportCheckpoint() == adopted,
        "already adopted key cannot bypass meaningful content conflict");
}

void BoundaryChecks() {
    {
        Fixture f;
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) == ErrorCode::SUCCESS, "rule-boundary fixture prepares candidate");
        Check(f.trunk.RegisterRule(903, [](const ActionSnapshot&) { ActionEvaluation result;
            result.state = ActionState::COMPLETED; return result; }) == ErrorCode::SUCCESS,
            "formal rule changes without world revision");
        const auto changed = f.trunk.ExportCheckpoint();
        Check(CommitAuthorAdoption(f.trunk, output) == ErrorCode::ERR_WORLD_STALE_REVISION &&
            f.trunk.ExportCheckpoint() == changed, "commit rejects concurrent binding change at unchanged revision");
    }
    {
        Fixture f;
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) == ErrorCode::SUCCESS, "ABA fixture prepares candidate");
        Check(f.trunk.CreateEntity({2}).Succeeded() && f.trunk.RestoreCheckpoint(f.baseline) == ErrorCode::SUCCESS,
            "formal state changes then restores the same checkpoint");
        Check(CommitAuthorAdoption(f.trunk, output) == ErrorCode::ERR_WORLD_STALE_REVISION &&
            f.trunk.ExportCheckpoint() == f.baseline, "restore generation rejects stale ABA token");
    }
    {
        Fixture f;
        auto input = f.Input();
        input.rule_installer = [](WorldRuntime& target, const std::vector<std::string>&, std::string*) {
            return target.CreateEntity({4}).error_code;
        };
        WorldPackageAuthorAdoptionOutput output;
        output.migrated_checkpoint.revision = 999;
        Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED &&
            output.migrated_checkpoint.revision == 999 && f.trunk.ExportCheckpoint() == f.baseline,
            "installer cannot smuggle authority mutation into candidate");
    }
    {
        Fixture f;
        f.migration = [](const WorldCheckpoint&, WorldCheckpoint*, std::string*) -> ErrorCode {
            throw std::runtime_error("migration failed");
        };
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        output.migrated_checkpoint.revision = 999;
        Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED &&
            output.migrated_checkpoint.revision == 999 && f.fork.GetRevision() == 1,
            "migration exception preserves source and prior delivery");
    }
    {
        Fixture f;
        f.migration = [](const WorldCheckpoint& source, WorldCheckpoint* target, std::string*) {
            *target = source; target->definition_version = 18; target->time_domain_version = 24;
            target->receipts.clear(); return ErrorCode::SUCCESS;
        };
        auto input = f.Input();
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED,
            "migration cannot silently discard retry history");
    }
    {
        Fixture f;
        auto input = f.Input(); input.target_rule_installer = {};
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH,
            "version change requires explicit target bindings");
    }
    {
        Fixture f;
        auto input = f.Input();
        input.target_rule_installer = [](WorldRuntime&, const std::vector<std::string>&, std::string*) {
            return ErrorCode::SUCCESS;
        };
        WorldPackageAuthorAdoptionOutput output;
        Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_RULE_NOT_FOUND,
            "empty success callback cannot fake target rules");
    }
    {
        Fixture f;
        std::barrier barrier(2);
        auto input = f.Input();
        input.rule_installer = [&](WorldRuntime& target, const std::vector<std::string>&, std::string*) {
            return target.RegisterRule(903, [&](const ActionSnapshot&) {
                barrier.arrive_and_wait(); barrier.arrive_and_wait();
                ActionEvaluation result; result.state = ActionState::COMPLETED;
                result.mutations.push_back({{1}, 91, MutationOp::ADD, PropertyValue(worldloom::core::i64{101})});
                return result;
            });
        };
        WorldPackageAuthorAdoptionOutput output;
        output.migrated_checkpoint.revision = 999;
        ErrorCode code = ErrorCode::SUCCESS;
        std::thread worker([&] { code = AdoptTo(input, &output); });
        barrier.arrive_and_wait();
        Check(f.trunk.CreateEntity({2}).Succeeded(), "another owner commits during candidate evaluation");
        const auto new_formal = f.trunk.ExportCheckpoint();
        barrier.arrive_and_wait(); worker.join();
        Check(code == ErrorCode::ERR_WORLD_STALE_REVISION && output.migrated_checkpoint.revision == 999 &&
            f.trunk.ExportCheckpoint() == new_formal && f.fork.GetRevision() == 1,
            "preparation rejects real concurrent formal progress without overwriting it");
    }
    for (const auto kind : {RequestKind::SUBMIT_ACTION, RequestKind::START_LONG_ACTION, RequestKind::ADVANCE_LONG_ACTION}) {
        WorldRuntime runtime{{61, 12}, 3, 0, 17, 23};
        Check(runtime.CreateEntity({1}, {{91, PropertyValue(worldloom::core::i64{10})}}).Succeeded(),
            "evaluation concurrency fixture creates state");
        ActionRequest request; request.address = runtime.GetAddress(); request.actor = {1}; request.rule_id = 903;
        ActionId id = 0;
        if (kind == RequestKind::ADVANCE_LONG_ACTION) {
            Check(runtime.RegisterRule(903, [](const ActionSnapshot&) {
                ActionEvaluation result; result.state = ActionState::RUNNING; return result;
            }) == ErrorCode::SUCCESS, "concurrent phase fixture binds initial rule");
            request.requested_state = ActionState::RUNNING;
            id = runtime.StartLongAction(request).action_id;
        }
        std::barrier barrier(2);
        Check(runtime.RegisterRule(903, [&](const ActionSnapshot& snapshot) {
            barrier.arrive_and_wait(); barrier.arrive_and_wait();
            ActionEvaluation result;
            result.state = kind == RequestKind::START_LONG_ACTION ? ActionState::RUNNING : ActionState::COMPLETED;
            result.mutations.push_back({snapshot.request.actor, 91, MutationOp::ADD, PropertyValue(worldloom::core::i64{1})});
            return result;
        }) == ErrorCode::SUCCESS, "evaluation fixture binds a synchronized real evaluator");
        const auto before = runtime.ExportCheckpoint();
        ActionReceipt receipt;
        std::thread worker([&] {
            if (kind == RequestKind::SUBMIT_ACTION) receipt = runtime.SubmitAction(request);
            else if (kind == RequestKind::START_LONG_ACTION) { request.requested_state = ActionState::RUNNING;
                receipt = runtime.StartLongAction(request); }
            else receipt = runtime.AdvanceLongAction(id, ActionState::COMPLETED);
        });
        barrier.arrive_and_wait();
        Check(runtime.RegisterRule(903, [](const ActionSnapshot&) {
            ActionEvaluation result; result.state = ActionState::COMPLETED; return result;
        }) == ErrorCode::SUCCESS, "another owner replaces rule during evaluation");
        barrier.arrive_and_wait(); worker.join();
        Check(receipt.error_code == ErrorCode::ERR_WORLD_STALE_REVISION && runtime.ExportCheckpoint() == before,
            "all three action entry points reject obsolete rule evaluation at same revision");
    }
}

void DiffBoundaryChecks() {
    WorldSnapshot before;
    before.entities.emplace(PersistentIdentity{1}, EntityState{{1}, {{91, PropertyValue(worldloom::core::i64{10})}}});
    auto after = before;
    after.entities.at({1}).fields.clear();
    WorldPackageAuthorAdoptionPatchSet set;
    std::string error;
    Check(BuildPatchesFromSnapshotDiff(before, after, &set, &error) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_PATCH_UNMAPPABLE &&
        set.patches.empty(), "deletion alone cannot be silently skipped by scalar adapter");
    WorldSnapshot empty;
    set.identity_to_slot.emplace(99, std::numeric_limits<worldloom::core::u32>::max());
    Check(BuildPatchesFromSnapshotDiff(empty, before, &set, &error) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED &&
        set.identity_to_slot.size() == 1 && set.patches.empty(), "slot exhaustion preserves every old index");
    set = {};
    set.next_component_type_id = std::numeric_limits<worldloom::core::u16>::max();
    after = before;
    after.entities.at({1}).fields[92] = PropertyValue(worldloom::core::i64{11});
    Check(BuildPatchesFromSnapshotDiff(empty, after, &set, &error) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED &&
        set.component_to_field.empty() && set.next_component_type_id == std::numeric_limits<worldloom::core::u16>::max(),
        "component id wrap cannot corrupt prior mappings");
    after = before;
    for (worldloom::core::u32 i = 1; i <= kWorldPackageAuthorEvidenceMaxFieldDiffs + 1; ++i) {
        after.entities.at({1}).fields[i] = PropertyValue(worldloom::core::i64{1});
    }
    set = {};
    Check(BuildPatchesFromSnapshotDiff(empty, after, &set, &error) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED &&
        set.patches.empty() && set.identity_to_slot.empty(), "diagnostic field capacity failure is atomic");
}

void CodecCompatibilityChecks() {
    const auto fixture_path = std::filesystem::path(__FILE__).parent_path().parent_path() /
        "fixtures" / "author-evidence-schema1.wae";
    std::ifstream file(fixture_path, std::ios::binary);
    std::vector<worldloom::core::u8> legacy((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    WorldPackageAuthorEvidence decoded;
    Check(legacy.size() == 262 && WorldPackageAuthorEvidenceCodec::Decode(legacy, &decoded) == ErrorCode::SUCCESS,
        "real schema 1 encoder sample remains readable");
    if (decoded.actions.empty()) return;
    const auto& old = decoded.actions[0];
    Check(decoded.schema_version == 2 && decoded.origin_schema_version == 1 && old.request.actor == PersistentIdentity{1} &&
        old.request.target == PersistentIdentity{1} && old.request.parameters == "101" && old.request.expected_revision == 1 &&
        old.request.address == WorldAddress{61, 13}, "legacy decode explicitly reconstructs only the historical fixed profile");
    Check(!old.result_state_known, "legacy source outcome is marked unknown without inventing a completion fact");
    std::vector<worldloom::core::u8> upgraded;
    WorldPackageAuthorEvidence roundtrip;
    Check(WorldPackageAuthorEvidenceCodec::Encode(decoded, &upgraded) == ErrorCode::SUCCESS &&
        WorldPackageAuthorEvidenceCodec::Decode(upgraded, &roundtrip) == ErrorCode::SUCCESS && roundtrip == decoded &&
        upgraded[4] == 2, "re-encoding schema 1 evidence writes schema 2 while retaining its identity fields");
    Fixture f;
    f.evidence = decoded;
    auto input = f.Input();
    WorldPackageAuthorAdoptionOutput output;
    Check(AdoptTo(input, &output) == ErrorCode::SUCCESS &&
        output.migrated_checkpoint.actions.size() == 1, "legacy fixed-profile actions can be revalidated explicitly");
    const auto repair_checksum = [](std::vector<worldloom::core::u8>& bytes) {
        worldloom::core::u64 checksum = 14695981039346656037ull;
        for (std::size_t i = 24; i < bytes.size(); ++i) { checksum ^= bytes[i]; checksum *= 1099511628211ull; }
        for (unsigned i = 0; i < 8; ++i) bytes[16 + i] = static_cast<worldloom::core::u8>(checksum >> (8 * i));
    };
    const auto prior = roundtrip;
    const std::size_t kind_offset = 24 + 52 + 2 + 4 + decoded.preview_session_id.size() + 4 + 8 + 32 + 4 + old.rule_id.size();
    auto bad = upgraded;
    bad.at(kind_offset) = 255;
    repair_checksum(bad);
    Check(WorldPackageAuthorEvidenceCodec::Decode(bad, &roundtrip) != ErrorCode::SUCCESS && roundtrip == prior,
        "checksum-valid unknown request enum preserves prior decoded evidence");
    bad = upgraded;
    bad.at(kind_offset + 1 + 56) = 2;
    repair_checksum(bad);
    Check(WorldPackageAuthorEvidenceCodec::Decode(bad, &roundtrip) != ErrorCode::SUCCESS && roundtrip == prior,
        "optional time flag must be canonical even with a valid checksum");
    for (std::size_t size = 0; size < upgraded.size(); ++size) {
        if (WorldPackageAuthorEvidenceCodec::Decode(std::span<const worldloom::core::u8>(upgraded.data(), size), &roundtrip) ==
            ErrorCode::SUCCESS || roundtrip != prior) {
            Check(false, "every schema 2 truncation is rejected without output pollution");
            return;
        }
    }
    Check(true, "every schema 2 truncation is rejected without output pollution");
}

void PendingLongChecks() {
    Fixture f;
    f.evidence.actions[0].request_kind = RequestKind::START_LONG_ACTION;
    f.evidence.actions[0].request.requested_state = ActionState::RUNNING;
    f.evidence.actions[0].result_state = ActionState::RUNNING;
    f.evidence.pending_actions.push_back({2, 1, "continue or cancel"});
    f.installer = [](WorldRuntime& target, const std::vector<std::string>&, std::string*) {
        return target.RegisterRule(903, [](const ActionSnapshot& snapshot) {
            ActionEvaluation result;
            result.state = snapshot.request.action_id == 0 ? ActionState::RUNNING : snapshot.request.requested_state;
            if (snapshot.request.action_id == 0) result.reservation_mutations.push_back(
                {{1}, 91, MutationOp::ADD, PropertyValue(worldloom::core::i64{-2})});
            return result;
        });
    };
    auto input = f.Input();
    WorldPackageAuthorAdoptionOutput output;
    Check(AdoptTo(input, &output) == ErrorCode::SUCCESS && output.migrated_checkpoint.active_actions.size() == 1 &&
        output.migrated_checkpoint.active_actions.at(1).reservations.size() == 1,
        "explicit version migration retains pending action and actual reservation");
    Check(CommitAuthorAdoption(f.trunk, output) == ErrorCode::SUCCESS &&
        f.trunk.GetDefinitionVersion() == 18 && f.trunk.GetTimeDomainVersion() == 24,
        "formal commit updates both state and explicitly installed target bindings");
    const auto saved_pending = f.trunk.ExportCheckpoint();
    WorldRuntime restored{{61, 12}, 3, 0, 18, 24};
    Check(f.installer(restored, {"903"}, nullptr) == ErrorCode::SUCCESS &&
        restored.RestoreCheckpoint(saved_pending) == ErrorCode::SUCCESS,
        "pending migrated checkpoint restores into correct target runtime");
    const auto cancelled = restored.AdvanceLongAction(1, ActionState::CANCELLED, 1, 2005);
    Check(cancelled.Succeeded() && restored.ExportCheckpoint().active_actions.empty() &&
        restored.ReadField({1}, 91) == PropertyValue(worldloom::core::i64{10}),
        "restored pending cancellation releases the actual reservation exactly once");
    const auto after_cancel = restored.ExportCheckpoint();
    Check(restored.AdvanceLongAction(1, ActionState::CANCELLED, 1, 2005).Succeeded() &&
        restored.ExportCheckpoint() == after_cancel, "terminal pending retry cannot release twice");
}

void SourceAndAcceptanceChecks() {
    Fixture f;
    auto input = f.Input();
    WorldPackageAuthorAdoptionOutput output;
    output.migrated_checkpoint.revision = 999;
    input.expected_release_fingerprint = 0;
    Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID &&
        output.migrated_checkpoint.revision == 999, "host must provide a trusted locked source identity");
    input.expected_release_fingerprint = 1111;
    Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_INVALID,
        "different release fingerprint is rejected even at the same numeric versions");
    input = f.Input();
    f.evidence.migration_plan.acceptance_query_ids = {"field-91-is-111"};
    Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED &&
        output.migrated_checkpoint.revision == 999, "nonempty acceptance list cannot be silently ignored");
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>& ids, std::string*) {
        return ids == std::vector<std::string>{"field-91-is-111"} && candidate.ReadField({1}, 91) == PropertyValue(worldloom::core::i64{111}) ?
            ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
    };
    Check(AdoptTo(input, &output) == ErrorCode::SUCCESS, "acceptance query inspects actual final migrated values");
    const auto prior = output.migrated_checkpoint;
    input.acceptance = [](const WorldRuntime& candidate, const std::vector<std::string>&, std::string*) {
        return candidate.ReadField({1}, 91) == PropertyValue(worldloom::core::i64{112}) ?
            ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
    };
    Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED &&
        output.migrated_checkpoint == prior && f.trunk.ExportCheckpoint() == f.baseline,
        "failed real acceptance query preserves delivered candidate and formal state");
    input.acceptance = [](const WorldRuntime&, const std::vector<std::string>&, std::string*) -> ErrorCode {
        throw std::runtime_error("query exception");
    };
    Check(AdoptTo(input, &output) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED &&
        output.migrated_checkpoint == prior, "acceptance exception becomes a failed preparation receipt");
    WorldRuntime different_owner{{61, 12}, 3, 0, 17, 23};
    Check(different_owner.RestoreCheckpoint(f.baseline) == ErrorCode::SUCCESS &&
        CommitAuthorAdoption(different_owner, output) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        different_owner.ExportCheckpoint() == f.baseline, "prepared boundary belongs to a particular runtime instance");
    Check(output.prepared_runtime->CreateEntity({4}).Succeeded() &&
        CommitAuthorAdoption(f.trunk, output) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        f.trunk.ExportCheckpoint() == f.baseline, "mutated delivered candidate cannot be committed as the reviewed state");
}

void NonFiniteStateChecks() {
    WorldRuntime creation{{61, 12}, 3, 0, 17, 23};
    const auto empty = creation.ExportCheckpoint();
    Check(!creation.CreateEntity({1}, {{91, PropertyValue(std::numeric_limits<double>::quiet_NaN())}}).Succeeded() &&
        creation.ExportCheckpoint() == empty, "nonfinite initial fields cannot enter authority");
    Fixture f;
    f.migration = [](const WorldCheckpoint& source, WorldCheckpoint* target, std::string*) {
        *target = source; target->definition_version = 18; target->time_domain_version = 24;
        target->entities.at({1}).fields[91] = PropertyValue(std::numeric_limits<double>::quiet_NaN());
        return ErrorCode::SUCCESS;
    };
    auto input = f.Input();
    WorldPackageAuthorAdoptionOutput output;
    output.migrated_checkpoint.revision = 999;
    Check(AdoptTo(input, &output) != ErrorCode::SUCCESS && output.migrated_checkpoint.revision == 999 &&
        f.trunk.ExportCheckpoint() == f.baseline, "migration cannot introduce nonfinite complete state");
    Check(f.trunk.RegisterRule(993, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result; result.state = ActionState::COMPLETED;
        result.mutations.push_back({snapshot.request.actor, 91, MutationOp::SET,
            PropertyValue(std::numeric_limits<double>::infinity())});
        return result;
    }) == ErrorCode::SUCCESS, "nonfinite mutation fixture binds an actual failing rule");
    ActionRequest request; request.address = f.trunk.GetAddress(); request.actor = {1}; request.rule_id = 993;
    Check(!f.trunk.SubmitAction(request).Succeeded() && f.trunk.ExportCheckpoint() == f.baseline,
        "SET cannot introduce nonfinite authority or committed history");
}

void EvidenceCapacityChecks() {
    Fixture f;
    Check(f.installer(f.fork, {"903"}, nullptr) == ErrorCode::SUCCESS, "capacity fixture binds actual rule");
    WorldPackageAuthorEvidenceBuilder builder(f.fork);
    Check(builder.SetIdentity(8842, 7731) == ErrorCode::SUCCESS &&
        builder.SetPreviewSessionId("capacity-preview") == ErrorCode::SUCCESS, "capacity fixture initializes identity");
    auto request = f.evidence.actions[0].request;
    request.parameters.assign(kWorldPackageAuthorEvidenceMaxPayloadBytes, '1');
    const auto before = f.fork.ExportCheckpoint();
    const auto document = builder.Document();
    Check(builder.RecordAction(request) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED &&
        f.fork.ExportCheckpoint() == before && builder.Document() == document,
        "oversized full request is rejected before preview execution");
    std::vector<std::string> fields(kWorldPackageAuthorEvidenceMaxFieldDiffs + 1, "91");
    Check(builder.RecordQuery(1, "entity-1", fields) == ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED &&
        builder.Document() == document, "query nested capacity agrees between builder and codec");
    WorldPackageMigrationPlan plan{17, 17, 23, 23, "unchanged", false, "restore", {}};
    Check(builder.SetMigrationPlan(plan) == ErrorCode::SUCCESS &&
        builder.SetPreviewSessionId(std::string(kWorldPackageAuthorEvidenceMaxPayloadBytes, 'x')) == ErrorCode::SUCCESS,
        "collected document can be reviewed before the complete byte limit is checked");
    const auto oversized = builder.Document();
    Check(builder.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING) ==
        ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_CAPACITY_EXCEEDED && builder.Document() == oversized,
        "unserializable oversized ledger cannot freeze or change decision");
    Check(builder.SetPreviewSessionId("capacity-preview") == ErrorCode::SUCCESS &&
        builder.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING) == ErrorCode::SUCCESS,
        "capacity rejection leaves document editable for a valid retry");
}
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    DiffChecks();
    AdoptionChecks();
    EvidenceChecks();
    LongActionChecks();
    BoundaryChecks();
    DiffBoundaryChecks();
    CodecCompatibilityChecks();
    PendingLongChecks();
    SourceAndAcceptanceChecks();
    NonFiniteStateChecks();
    EvidenceCapacityChecks();
    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}
