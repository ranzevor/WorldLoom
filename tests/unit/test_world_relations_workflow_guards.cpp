// 日志/作者/预览工作流不得把完整关系世界降格成标量成功。
// 空关系配置也是关系 profile；正向控制执行真实规则、保存及绑定。
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/package/world_package_author_adoption.hpp>
#include <worldloom/package/world_package_preview_session.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace {
using namespace worldloom::kernel;
using namespace worldloom::package;
unsigned checks = 0, failures = 0;
const char* stage = "setup";
void Check(bool condition, const char* description) {
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL stage=%s check=%u %s\n", stage, checks, description);
    }
}
void Setup(bool condition) {
    if (!condition) { std::fprintf(stderr, "fixture failed\n"); std::exit(2); }
}
constexpr WorldAddress kAddress{861, 1};
constexpr RuleId kRule = 77;
constexpr auto kVersion = ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
constexpr auto kEvidenceVersion = ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_EVIDENCE_VERSION;
constexpr auto kAdoptionVersion = ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_VERSION_MISMATCH;
constexpr auto kPreviewVersion = ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH;
RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {"workflow-limits", 1, 8611};
    RelationTypeDefinition type;
    type.key = {1, 1}; type.meaning = "物件持有"; type.source = {"ownership", 1, 8612};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}};
    options.types.emplace(type.key, type);
    return options;
}
RuleEvaluator ScalarRule() {
    return [](const ActionSnapshot& view) {
        ActionEvaluation result; result.state = ActionState::COMPLETED;
        result.mutations = {{view.request.actor, 91, MutationOp::ADD, PropertyValue(i64{2})}};
        return result;
    };
}
ActionRequest Request(const WorldRuntime& runtime, u64 key = 500) {
    ActionRequest request;
    request.address = runtime.GetAddress(); request.actor = {1}; request.target = {2};
    request.rule_id = kRule; request.request_id = key; request.parameters = "real-input";
    return request;
}
std::unique_ptr<WorldRuntime> Runtime(bool relation, bool facts = false) {
    auto world = relation ? std::make_unique<WorldRuntime>(kAddress, 7, 0, 17, 23, Options()) :
        std::make_unique<WorldRuntime>(kAddress, 7, 0, 17, 23);
    for (u64 id = 1; id <= 3; ++id)
        Setup(world->CreateEntity({id}, {{91, PropertyValue(i64{10})}}).Succeeded());
    Setup((relation ? world->RegisterRule(kRule, ScalarRule(), {"workflow-rule", 1, 8613}) :
        world->RegisterRule(kRule, ScalarRule())) == ErrorCode::SUCCESS);
    if (facts) {
        Setup(world->RegisterRule(78, [](const ActionSnapshot&) {
            ActionEvaluation result; result.state = ActionState::COMPLETED;
            RelationFactSpec spec; spec.type = {1, 1}; spec.endpoints = {{1, {2}}, {2, {1}}};
            result.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
            return result;
        }, {"workflow-create", 1, 8614}) == ErrorCode::SUCCESS);
        auto request = Request(*world, 400); request.rule_id = 78;
        Setup(world->SubmitAction(request).Succeeded());
    }
    return world;
}
std::string Read(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
void Write(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream stream(path, std::ios::binary); stream << bytes; Setup(stream.good());
}
bool SamePatch(const WorldPackageAuthorAdoptionPatchSet& a, const WorldPackageAuthorAdoptionPatchSet& b) {
    return a.patches.size() == b.patches.size() && a.identity_to_slot == b.identity_to_slot &&
        a.component_to_field == b.component_to_field && a.component_is_signed == b.component_is_signed &&
        a.next_component_type_id == b.next_component_type_id &&
        (a.patches.empty() || std::memcmp(a.patches.data(), b.patches.data(), a.patches.size() * sizeof(AtomicComponentPatch)) == 0);
}
bool SameOutput(const WorldPackageAuthorAdoptionOutput& a, const WorldPackageAuthorAdoptionOutput& b) {
    const auto patches = [](const auto& x, const auto& y) {
        return x.size() == y.size() && (x.empty() || std::memcmp(x.data(), y.data(), x.size() * sizeof(AtomicComponentPatch)) == 0);
    };
    return patches(a.trunk_patches, b.trunk_patches) && patches(a.fork_patches, b.fork_patches) &&
        patches(a.merged_patches, b.merged_patches) && a.migrated_checkpoint == b.migrated_checkpoint &&
        a.fork_revision_before == b.fork_revision_before && a.fork_revision_after == b.fork_revision_after &&
        a.merge_conflict_count == b.merge_conflict_count && a.typed_diffs == b.typed_diffs && a.adopted_requests == b.adopted_requests &&
        SamePatch(a.patch_set, b.patch_set) && a.scalar_projection_complete == b.scalar_projection_complete &&
        a.source_boundary.checkpoint == b.source_boundary.checkpoint && a.source_boundary.owner == b.source_boundary.owner &&
        a.source_boundary.binding_generation == b.source_boundary.binding_generation && a.prepared_runtime == b.prepared_runtime;
}
WorldPackageAuthorAdoptionPatchSet OldPatches() {
    WorldPackageAuthorAdoptionPatchSet patches;
    Setup(patches.AllocateSlot(990) == 1); Setup(patches.AllocateComponent(99, true) == 1);
    AtomicComponentPatch patch{}; patch.target_entity_idx = 1; patch.target_entity_gen = 1;
    patch.component_type_id = 1; patch.op_code = PatchOpCode::PATCH_OP_SET_RAW;
    patches.patches.push_back(patch); return patches;
}
WorldPackageMigrationPlan Plan() {
    WorldPackageMigrationPlan plan;
    plan.source_definition_version = plan.target_definition_version = 17;
    plan.source_time_domain_version = plan.target_time_domain_version = 23;
    plan.transformed_objects = "entity-1.field-91"; plan.recovery_method = "restore-full-checkpoint";
    plan.acceptance_query_ids = {"read-91"}; return plan;
}
WorldPackageAuthorEvidence Evidence() {
    auto world = Runtime(false);
    WorldPackageAuthorEvidenceBuilder builder(*world);
    Setup(builder.SetIdentity(6601, 6602) == ErrorCode::SUCCESS);
    Setup(builder.SetPreviewSessionId("scalar-positive-control") == ErrorCode::SUCCESS);
    Setup(builder.RecordAction(Request(*world)) == ErrorCode::SUCCESS);
    Setup(builder.DiffSnapshots(world->GetRevision()) == ErrorCode::SUCCESS);
    Setup(builder.SetMigrationPlan(Plan()) == ErrorCode::SUCCESS);
    Setup(builder.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING) == ErrorCode::SUCCESS);
    return builder.Document();
}
void Persistence(WorldRuntime& world) {
    stage = "persistence";
    const auto before = world.ExportCheckpoint();
    std::string error;
    std::vector<u8> encoded{1, 4, 9}; const auto old_encoded = encoded;
    std::vector<u8> relation_bytes{5, 6, 7};
    Check(WorldCheckpointCodec::Encode(before, &relation_bytes, &error) == ErrorCode::SUCCESS,
        "完整关系codec不改变独立输出");
    WorldCheckpoint relation_decoded;
    Check(WorldCheckpointCodec::Decode(relation_bytes, &relation_decoded, &error) == ErrorCode::SUCCESS &&
        relation_decoded == before && encoded == old_encoded, "完整来源字节独立往返成功");
    unsigned writer_calls = 0;
    const auto save = WorldPersistenceStore::Save(world, [&](std::span<const u8> bytes) {
        ++writer_calls; encoded.assign(bytes.begin(), bytes.end()); return ErrorCode::SUCCESS;
    }, &encoded);
    Check(save.Succeeded() && writer_calls == 1 && encoded == relation_bytes,
        "Store写入器交付完整关系与来源");
    std::stringstream stream;
    Check(WorldPersistenceStore::SaveToStream(world, stream, &encoded).Succeeded() && encoded == relation_bytes &&
        stream.str() == std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size()),
        "Store流保存完整格式");
    Check(WorldPersistenceStore::RestoreFromStream(world, stream, &error) == ErrorCode::SUCCESS &&
        world.ExportCheckpoint() == before, "完整关系同边界流恢复保持历史");
    constexpr auto invalid_log = ErrorCode::ERR_WORLD_EVENT_LOG_INVALID;
    std::vector<u8> journal(kWorldCheckpointJournalHeaderBytes, u8{0x78}); const auto old_journal = journal;
    Check(WorldEventJournal::Save(world, &journal).error_code == invalid_log && journal == old_journal &&
        world.ExportCheckpoint() == before, "日志Save拒绝完整坏前缀并保护非空旧日志");
    std::vector<u8> complete_journal;
    const auto journal_memory_save = WorldEventJournal::Save(world, &complete_journal);
    const auto complete_read = WorldEventJournal::ReadLatest(complete_journal);
    Check(journal_memory_save.Succeeded() && complete_read.Succeeded() && complete_read.payload == relation_bytes &&
        complete_read.revision == before.revision && !complete_read.truncated_tail && world.ExportCheckpoint() == before,
        "日志Save与ReadLatest交付完整关系及来源");
    const auto first_frame = complete_journal;
    Check(WorldEventJournal::Append(before.revision, relation_bytes, &complete_journal, &error) == ErrorCode::SUCCESS &&
        complete_journal.size() == first_frame.size() * 2 &&
        WorldEventJournal::ReadLatest(complete_journal).payload == relation_bytes,
        "关系日志允许相同修订及原字节的完整重复帧");
    const auto receiver = []() {
        auto target = std::make_unique<WorldRuntime>(kAddress, 7, 0, 17, 23, Options());
        Setup(target->RegisterRule(kRule, ScalarRule(), {"workflow-rule", 1, 8613}) == ErrorCode::SUCCESS);
        return target;
    };
    const auto continue_and_retry = [&](WorldRuntime& target) {
        const auto request = Request(target, 1500);
        const auto adopted_receipt = target.SubmitAction(request);
        const auto adopted = target.ExportCheckpoint();
        Check(adopted_receipt.Succeeded() && adopted.revision == before.revision + 1 &&
            target.ReadField({1}, 91) == PropertyValue(i64{12}) && adopted.relations == before.relations,
            "关系日志恢复后正式行动保留完整关系并采用标量效果");
        Check(target.SubmitAction(request) == adopted_receipt && target.ExportCheckpoint() == adopted,
            "关系日志恢复后的原请求重试不重复采用");
    };
    bool truncated = true;
    auto memory_receiver = receiver();
    Check(WorldEventJournal::ReplayLatest(*memory_receiver, complete_journal, &truncated, &error) == ErrorCode::SUCCESS &&
        !truncated && memory_receiver->ExportCheckpoint() == before, "关系日志内存恢复到独立实际安装目标");
    continue_and_retry(*memory_receiver);
    std::stringstream complete_logstream;
    const auto journal_stream_save = WorldEventJournal::SaveToStream(world, complete_logstream);
    const auto complete_logtext = complete_logstream.str();
    const auto complete_logbytes = std::span<const u8>(reinterpret_cast<const u8*>(complete_logtext.data()), complete_logtext.size());
    Check(journal_stream_save.Succeeded() && WorldEventJournal::ReadLatest(complete_logbytes).payload == relation_bytes &&
        complete_logtext == std::string(reinterpret_cast<const char*>(first_frame.data()), first_frame.size()),
        "日志流保存完整关系帧及原始载荷");
    auto stream_receiver = receiver(); truncated = true;
    Check(WorldEventJournal::ReplayLatestFromStream(*stream_receiver, complete_logstream, &truncated, &error) ==
        ErrorCode::SUCCESS && !truncated && stream_receiver->ExportCheckpoint() == before,
        "关系日志真实流恢复到独立实际安装目标");
    continue_and_retry(*stream_receiver);
    std::stringstream logstream("journal-stream"); logstream.seekp(2); logstream.seekg(4);
    const auto log_get = logstream.rdbuf()->pubseekoff(0, std::ios::cur, std::ios::in);
    const auto log_put = logstream.rdbuf()->pubseekoff(0, std::ios::cur, std::ios::out);
    logstream.setstate(std::ios::badbit | std::ios::failbit); const auto log_state = logstream.rdstate();
    Check(WorldEventJournal::SaveToStream(world, logstream).error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED &&
        logstream.str() == "journal-stream" &&
        logstream.rdbuf()->pubseekoff(0, std::ios::cur, std::ios::out) == log_put && logstream.rdstate() == log_state &&
        world.ExportCheckpoint() == before, "日志保存拒绝错误流并保护已有字节与源世界");
    truncated = true;
    Check(WorldEventJournal::ReplayLatest(world, journal, &truncated, &error) == invalid_log && !truncated &&
        world.ExportCheckpoint() == before, "日志Replay拒绝完整坏前缀并保护权威状态");
    truncated = true;
    Check(WorldEventJournal::ReplayLatestFromStream(world, logstream, &truncated, &error) == invalid_log && !truncated &&
        logstream.rdbuf()->pubseekoff(0, std::ios::cur, std::ios::in) == log_get && logstream.rdstate() == log_state &&
        world.ExportCheckpoint() == before, "日志Replay拒绝预置错误流且不消费输入");
    const std::filesystem::path file = "relation-supported.wlc";
    Write(file, "file-sentinel"); Write(file.string() + ".tmp", "tmp-sentinel");
    unsigned external_calls = 0;
    const auto acquire = [&](const std::string& path, std::string*) { ++external_calls; return worldloom::core::AcquireExclusiveLock(path); };
    const auto release = [&](const std::string& path, std::string*) { ++external_calls; return worldloom::core::ReleaseExclusiveLock(path); };
    const auto replace = [&](const std::string& from, const std::string& to) {
        ++external_calls; return worldloom::core::AtomicReplaceFile(from, to);
    };
    const auto flush = [&](std::string* message) { ++external_calls; return worldloom::core::SyncFileSync(file.string() + ".tmp", message); };
    const auto sync_dir = [&](const std::string& path, std::string*) { ++external_calls; return worldloom::core::SyncDirectory(path); };
    const auto file_save = WorldPersistenceStore::SaveToFile(world, file.string(), &encoded,
        replace, flush, sync_dir, acquire, release);
    Check(file_save.Succeeded() && file_save.synced_file && file_save.synced_dir && file_save.lock_acquired &&
        file_save.lock_released && external_calls == 5 && !std::filesystem::exists(file.string() + ".tmp") &&
        std::filesystem::exists(file.string() + ".lock") && encoded == relation_bytes &&
        Read(file) == std::string(reinterpret_cast<const char*>(relation_bytes.data()), relation_bytes.size()),
        "Store真实文件锁同步替换及清理");
    const auto lock_available = worldloom::core::AcquireExclusiveLock(file.string() + ".lock");
    Check(lock_available, "Store释放后实际锁可立即重取");
    if (lock_available) Setup(worldloom::core::ReleaseExclusiveLock(file.string() + ".lock"));
    Check(WorldPersistenceStore::RestoreFromFile(world, file.string(), &error) == ErrorCode::SUCCESS &&
        WorldPersistenceStore::Restore(world, relation_bytes, &error) == ErrorCode::SUCCESS &&
        world.ExportCheckpoint() == before, "Store文件与内存保持完整边界");
    const auto bad_journal_text = std::string(reinterpret_cast<const char*>(journal.data()), journal.size());
    Write(file, bad_journal_text); Write(file.string() + ".tmp", "tmp-sentinel");
    external_calls = 0;
    const auto journal_save = WorldEventJournal::SaveToFile(world, file.string(), flush, sync_dir, acquire, release);
    Check(journal_save.error_code == invalid_log && journal_save.lock_acquired && journal_save.lock_released &&
        !journal_save.persisted && !journal_save.synced_file && !journal_save.synced_dir && external_calls == 2 &&
        Read(file) == bad_journal_text && Read(file.string() + ".tmp") == "tmp-sentinel" &&
        world.ExportCheckpoint() == before, "日志文件持实际锁拒绝坏前缀且零追加与同步");
    const auto rejected_lock_available = worldloom::core::AcquireExclusiveLock(file.string() + ".lock");
    Check(rejected_lock_available, "日志坏前缀拒绝后实际锁可立即重取");
    if (rejected_lock_available) Setup(worldloom::core::ReleaseExclusiveLock(file.string() + ".lock"));
    truncated = true;
    Check(WorldEventJournal::ReplayLatestFromFile(world, file.string(), &truncated, &error) == invalid_log && !truncated &&
        world.ExportCheckpoint() == before, "日志文件拒绝完整坏前缀并保护权威状态");
    truncated = true;
    Check(WorldEventJournal::ReplayLatestFromFile(world, "", &truncated, &error) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        !truncated && world.ExportCheckpoint() == before, "关系日志空路径拒绝并保护权威状态");
    const std::filesystem::path journal_file = "relation-supported.wlj";
    Write(journal_file, ""); external_calls = 0;
    const auto journal_flush = [&](std::string* message) {
        ++external_calls; return worldloom::core::SyncFileSync(journal_file.string(), message);
    };
    const auto journal_file_save = WorldEventJournal::SaveToFile(world, journal_file.string(), journal_flush,
        sync_dir, acquire, release);
    Check(journal_file_save.Succeeded() && journal_file_save.synced_file && journal_file_save.synced_dir &&
        journal_file_save.lock_acquired && journal_file_save.lock_released && external_calls == 4 &&
        Read(journal_file) == complete_logtext && !std::filesystem::exists(journal_file.string() + ".tmp"),
        "关系日志实际空文件首帧完成锁与同步且不使用临时替换");
    external_calls = 0;
    const auto journal_file_retry = WorldEventJournal::SaveToFile(world, journal_file.string(), journal_flush,
        sync_dir, acquire, release);
    Check(journal_file_retry.Succeeded() && journal_file_retry.synced_file && journal_file_retry.synced_dir &&
        journal_file_retry.lock_acquired && journal_file_retry.lock_released && external_calls == 4 &&
        Read(journal_file) == complete_logtext + complete_logtext, "关系日志同字节真实文件重试保留合法重复帧");
    auto file_receiver = receiver(); truncated = true;
    Check(WorldEventJournal::ReplayLatestFromFile(*file_receiver, journal_file.string(), &truncated, &error) ==
        ErrorCode::SUCCESS && !truncated && file_receiver->ExportCheckpoint() == before,
        "关系日志实际文件恢复到独立实际安装目标");
    continue_and_retry(*file_receiver);
    Check(WorldPersistenceStore::SaveToFile(world, "").error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED,
        "空路径原错误优先级");
    Check(WorldCheckpointCodec::Encode(before, nullptr) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "null输出原优先级");
    Check(world.ExportCheckpoint() == before, "Store及关系日志往返与拒绝保持完整源世界");
    std::filesystem::remove(file); std::filesystem::remove(file.string() + ".tmp");
    std::filesystem::remove(file.string() + ".lock");
    std::filesystem::remove(journal_file); std::filesystem::remove(journal_file.string() + ".lock");
}
void Builder(WorldRuntime& world) {
    stage = "builder";
    const std::vector<std::string> fields{"91"}; std::string error;
    const auto attempt = [&](const auto& operation, const char* reason) {
        WorldPackageAuthorEvidenceBuilder builder(world);
        const auto doc = builder.Document(); const auto before = world.ExportCheckpoint();
        Check(operation(builder) == kEvidenceVersion && builder.Document() == doc && world.ExportCheckpoint() == before, reason);
    };
    attempt([&](auto& b) { return b.SetIdentity(6601, 6602, &error); }, "identity拒绝不写文档");
    attempt([&](auto& b) { return b.SetPreviewSessionId("session", &error); }, "session拒绝不写文档");
    attempt([&](auto& b) { return b.RecordAction(501, kRule, &error); }, "固定请求拒绝不执行规则");
    attempt([&](auto& b) { return b.RecordAction(Request(world, 502), RequestKind::SUBMIT_ACTION, &error); }, "完整请求拒绝不执行规则");
    attempt([&](auto& b) { return b.RecordAdvanceLongAction(999, ActionState::COMPLETED, 5, 503, &error); }, "Advance包装在查询行动前拒绝");
    attempt([&](auto& b) { return b.RecordQuery(1, "entity-1", fields, &error); }, "query拒绝不记录旧格式证据");
    attempt([&](auto& b) { return b.DiffSnapshots(world.GetRevision(), &error); }, "Diff拒绝不投影关系或改变基线");
    attempt([&](auto& b) { return b.AddPendingAction(1, 1, "pending", &error); }, "pending拒绝不写文档");
    attempt([&](auto& b) { return b.AddNonAutomatableItem("relation", "needs-upgrade", "author", &error); }, "manual拒绝不写文档");
    attempt([&](auto& b) { return b.SetMigrationPlan(Plan(), &error); }, "plan拒绝不写文档");
    attempt([&](auto& b) { return b.CommitDecision(WorldPackageAuthorEvidenceDecision::ADOPT_PENDING, &error); }, "decision拒绝不能冻结关系文档");
    attempt([&](auto& b) { return b.Freeze(&error); }, "Freeze拒绝关系上下文");
}
void Adoption(WorldRuntime& relation, const WorldPackageAuthorEvidence& evidence) {
    stage = "adoption";
    auto scalar = Runtime(false); const auto relation_before = relation.ExportCheckpoint();
    const auto scalar_before = scalar->ExportCheckpoint();
    std::string error;
    auto patches = OldPatches(); const auto old_patches = patches;
    Check(BuildPatchesFromSnapshotDiff(relation.Snapshot(), relation.Snapshot(), &patches, &error) == kAdoptionVersion &&
        SamePatch(patches, old_patches), "公开snapshot投影拒绝关系-only空差异");
    Check(BuildPatchesFromSnapshotDiff(scalar->Snapshot(), relation.Snapshot(), &patches, &error) == kAdoptionVersion &&
        SamePatch(patches, old_patches), "双侧snapshot均检查完整表示");
    unsigned installers = 0, acceptance = 0, migrations = 0;
    WorldCheckpointMigration migration = [&](const WorldCheckpoint& source, WorldCheckpoint* out, std::string*) {
        ++migrations; *out = source; return ErrorCode::SUCCESS;
    };
    WorldPackageAuthorAdoptionInput input;
    input.evidence = &evidence; input.trunk_checkpoint = &relation_before;
    input.trunk_runtime = &relation; input.fork_source_runtime = &relation;
    input.expected_release_fingerprint = 6601; input.expected_lock_fingerprint = 6602; input.migration = &migration;
    input.rule_installer = [&](WorldRuntime& candidate, const std::vector<std::string>&, std::string*) {
        ++installers; return candidate.RegisterRule(kRule, ScalarRule());
    };
    input.acceptance = [&](const WorldRuntime& candidate, const std::vector<std::string>& ids, std::string*) {
        ++acceptance; return ids == std::vector<std::string>{"read-91"} && candidate.ReadField({1}, 91) == PropertyValue(i64{12}) ?
            ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
    };
    WorldPackageAuthorAdoptionOutput output; output.patch_set = OldPatches(); output.fork_revision_after = 987;
    output.migrated_checkpoint = scalar_before; output.source_boundary = scalar->CaptureAdoptionBoundary();
    output.prepared_runtime = std::shared_ptr<WorldRuntime>(Runtime(false));
    const auto old_pointer = output.prepared_runtime.get(); const auto old_boundary = output.source_boundary;
    const auto unchanged = [&]() { return output.prepared_runtime.get() == old_pointer && output.fork_revision_after == 987 &&
        output.migrated_checkpoint == scalar_before && output.source_boundary.checkpoint == old_boundary.checkpoint &&
        output.source_boundary.owner == old_boundary.owner && SamePatch(output.patch_set, old_patches); };
    Check(AdoptTo(input, &output) == kAdoptionVersion && unchanged() && installers == 0 && acceptance == 0 && migrations == 0,
        "AdoptTo提前拒绝关系来源并保留交付");
    Check(DeriveForkPatches(input, &patches, &output) == kAdoptionVersion && unchanged() && SamePatch(patches, old_patches),
        "Derive独立输出拒绝保护");
    Check(DeriveForkPatches(input, &output.patch_set, &output) == kAdoptionVersion && unchanged(), "Derive内嵌别名拒绝保护");
    input.trunk_runtime = scalar.get(); input.trunk_checkpoint = &scalar_before;
    Check(AdoptTo(input, &output) == kAdoptionVersion && installers == 0 && unchanged(), "关系fork来源独立拒绝");
    input.fork_source_runtime = scalar.get(); input.trunk_checkpoint = &relation_before;
    Check(AdoptTo(input, &output) == kAdoptionVersion && installers == 0 && unchanged(), "独立checkpoint在回调前拒绝");
    // 公共提交入口可以被手工准备调用，不能信任一定经过 AdoptTo。
    WorldPackageAuthorAdoptionOutput manual;
    manual.source_boundary = relation.CaptureAdoptionBoundary(); manual.migrated_checkpoint = relation_before;
    std::unique_ptr<WorldRuntime> clone;
    Setup(relation.CloneForCheckpoint(relation_before, &clone) == ErrorCode::SUCCESS);
    Setup(clone->SubmitAction(Request(*clone, 700)).Succeeded());
    manual.prepared_runtime = std::shared_ptr<WorldRuntime>(std::move(clone));
    manual.migrated_checkpoint = manual.prepared_runtime->ExportCheckpoint();
    Check(CommitAuthorAdoption(relation, manual, &error) == kAdoptionVersion && relation.ExportCheckpoint() == relation_before,
        "公共作者Commit绕过仍拒绝关系");
    Check(scalar->ExportCheckpoint() == scalar_before, "作者准备未改变正式标量世界");
    // 核心仍支持正式完整关系采用，同一候选作为反向控制。
    Check(relation.CommitCandidateIfUnchanged(manual.source_boundary, *manual.prepared_runtime, &error,
        &manual.migrated_checkpoint) == ErrorCode::SUCCESS && relation.ExportCheckpoint() == manual.migrated_checkpoint,
        "核心关系CAS真正采用完整候选");
    input.trunk_checkpoint = &scalar_before;
    WorldPackageAuthorAdoptionOutput successful;
    Check(AdoptTo(input, &successful) == ErrorCode::SUCCESS && installers == 1 && acceptance == 1 &&
        successful.prepared_runtime && successful.migrated_checkpoint.entities.at({1}).fields.at(91) == PropertyValue(i64{12}),
        "真实标量控制到达安装/行动/验收并交付完整候选");
    Check(CommitAuthorAdoption(*scalar, successful, &error) == ErrorCode::SUCCESS &&
        scalar->ExportCheckpoint() == successful.migrated_checkpoint, "受支持作者真实正式采用");
}
struct PreviewFixture {
    std::vector<WorldPackageLockEntry> locks;
    std::vector<u8> bytes{2, 9, 11};
    WorldPackageReleaseDocument release;
    WorldPackagePreviewCheckpoint checkpoint;
    PreviewFixture() {
        WorldPackageLockEntry lock; lock.package_id = 920; lock.version = {1, 0, 0};
        lock.role = WorldPackageRole::FOUNDATION; lock.definition_version = 17; lock.time_domain_version = 23;
        lock.source_descriptor_fingerprint = 8615; locks.push_back(lock);
        std::vector<WorldPackageReleaseContentDescriptor> descriptors{{920, {1, 0, 0},
            ComputeWorldPackageContentFingerprint(bytes), bytes.size()}};
        Setup(WorldPackageReleaseBuilder::Build(locks, descriptors, &release) == ErrorCode::SUCCESS);
        checkpoint.lock_fingerprint = release.lock_fingerprint; checkpoint.scenario_seed = 12;
        checkpoint.world_id = kAddress.world_id; checkpoint.branch_id = 2; checkpoint.time_domain = 7;
        checkpoint.definition_version = 17; checkpoint.time_domain_version = 23;
        checkpoint.preview_revision = 3; checkpoint.phase = WorldPackagePreviewPhase::LOCKED;
        checkpoint.retained_query_ids = {91};
    }
};
void Preview(WorldRuntime& relation) {
    stage = "preview";
    PreviewFixture fixture; auto scalar = Runtime(false); std::string error;
    const std::vector<WorldPackageContentBlob> blobs{{920, {1, 0, 0}, fixture.bytes}};
    unsigned binders = 0;
    const std::vector<WorldPackagePreviewRuntimeBinding> bindings{{920, {1, 0, 0}, 17, 23,
        [&](WorldRuntime& candidate, std::string*) { ++binders; return candidate.RegisterRule(kRule, ScalarRule()); }}};
    const std::vector<WorldPackagePreviewRuntimeContentBinding> content{{920, {1, 0, 0}, 17, 23,
        [&](WorldRuntime& candidate, const WorldPackageLoadedContent& loaded, std::string*) {
            ++binders; return loaded.bytes == fixture.bytes ? candidate.RegisterRule(kRule, ScalarRule()) :
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED;
        }}};
    const std::vector<WorldPackagePreviewSessionBinding> sessions{{920, {1, 0, 0}, 17, 23,
        [&](WorldRuntime& candidate, WorldPackagePreviewContentLease loaded, WorldPackagePreviewResourceScope&, std::string*) {
            ++binders; return loaded->bytes == fixture.bytes ? candidate.RegisterRule(kRule, ScalarRule()) :
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED;
        }}};
    std::unique_ptr<WorldRuntime> output;
    Setup(WorldPackagePreviewRuntimeFactory::CreateWithBindings(fixture.checkpoint, fixture.release.lock_fingerprint,
        fixture.locks, bindings, *scalar, &output, &error) == ErrorCode::SUCCESS);
    Setup(binders == 1 && output->SubmitAction(Request(*output, 800)).Succeeded());
    const auto old_pointer = output.get(); const auto old_output = output->ExportCheckpoint();
    const auto before = relation.ExportCheckpoint(); const auto lock = fixture.release.lock_fingerprint;
    const auto kept = [&]() { return output.get() == old_pointer && output->ExportCheckpoint() == old_output &&
        relation.ExportCheckpoint() == before && binders == 1; };
    Check(WorldPackagePreviewRuntimeFactory::Create(fixture.checkpoint, lock, relation, &output, &error) == kPreviewVersion && kept(),
        "预览Create早拒绝并保旧runtime");
    Check(WorldPackagePreviewRuntimeFactory::CreateWithBindings(fixture.checkpoint, lock, fixture.locks, bindings, relation,
        &output, &error) == kPreviewVersion && kept(), "预览绑定早拒绝零调用");
    Check(WorldPackagePreviewRuntimeFactory::CreateWithReleaseContent(fixture.checkpoint, lock, fixture.release, blobs,
        fixture.locks, content, relation, &output, &error) == kPreviewVersion && kept(), "预览内容早拒绝");
    Check(WorldPackagePreviewRuntimeFactory::CreateWithReleaseDirectory(fixture.checkpoint, lock, fixture.release,
        "missing-content-directory", fixture.locks, content, relation, &output, &error) == kPreviewVersion && kept(),
        "预览目录在加载前拒绝");
    std::unique_ptr<WorldPackagePreviewSession> session;
    Setup(WorldPackagePreviewSessionFactory::CreateWithReleaseContent(fixture.checkpoint, lock, fixture.release, blobs,
        fixture.locks, sessions, *scalar, &session, &error) == ErrorCode::SUCCESS);
    Setup(binders == 2); const auto old_session = session.get();
    WorldPackagePreviewSessionDiagnostic diagnostic;
    Check(WorldPackagePreviewSessionFactory::CreateWithReleaseContent(fixture.checkpoint, lock, fixture.release, blobs,
        fixture.locks, sessions, relation, &session, &error, &diagnostic) == kPreviewVersion && session.get() == old_session &&
        binders == 2 && diagnostic.original_code == kVersion && diagnostic.stage == WorldPackagePreviewSessionStage::VALIDATION,
        "会话friend路线在加载和绑定前拒绝");
    Check(WorldPackagePreviewSessionFactory::CreateWithReleaseDirectory(fixture.checkpoint, lock, fixture.release,
        "missing-content-directory", fixture.locks, sessions, relation, &session, &error, &diagnostic) == kPreviewVersion &&
        session.get() == old_session && binders == 2 && diagnostic.original_code == kVersion &&
        relation.ExportCheckpoint() == before, "会话目录早拒绝保护会话和正式世界");
    Check(WorldPackagePreviewRuntimeFactory::Create(fixture.checkpoint, lock, relation, nullptr, &error) ==
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID, "预览null输出旧优先级");
}
void MigrationOutput(const WorldPackageAuthorEvidence& initial_evidence) {
    stage = "migration-output";
    auto world = Runtime(false); const auto before = world->ExportCheckpoint();
    auto evidence = initial_evidence; evidence.migration_plan.target_definition_version = 18;
    evidence.migration_plan.target_time_domain_version = 24;
    unsigned install = 0, migrate = 0, target_install = 0, acceptance = 0;
    bool hidden = true;
    WorldCheckpointMigration migration = [&](const WorldCheckpoint& source, WorldCheckpoint* out, std::string*) {
        ++migrate; *out = source; out->definition_version = 18; out->time_domain_version = 24;
        if (hidden) out->events.back().relation_effect_count = 1;
        return ErrorCode::SUCCESS;
    };
    WorldPackageAuthorAdoptionInput input;
    input.evidence = &evidence; input.trunk_checkpoint = &before; input.trunk_runtime = world.get();
    input.fork_source_runtime = world.get(); input.expected_release_fingerprint = 6601; input.expected_lock_fingerprint = 6602;
    input.rule_installer = [&](WorldRuntime& candidate, const auto&, std::string*) {
        ++install; return candidate.RegisterRule(kRule, ScalarRule());
    };
    input.target_rule_installer = [&](WorldRuntime& candidate, const auto&, std::string*) {
        ++target_install; return candidate.RegisterRule(kRule, ScalarRule());
    };
    input.acceptance = [&](const WorldRuntime& candidate, const auto&, std::string*) {
        ++acceptance; return candidate.ReadField({1}, 91) == PropertyValue(i64{12}) &&
            candidate.GetDefinitionVersion() == 18 && candidate.GetTimeDomainVersion() == 24 ? ErrorCode::SUCCESS :
            ErrorCode::ERR_WORLD_PACKAGE_AUTHOR_ADOPTION_RUNTIME_REJECTED;
    };
    input.migration = &migration;
    WorldPackageAuthorAdoptionOutput output;
    output.migrated_checkpoint = before; output.patch_set = OldPatches(); output.fork_revision_after = 876;
    output.trunk_patches = output.fork_patches = output.merged_patches = output.patch_set.patches;
    output.adopted_requests = {Request(*world, 902)}; output.source_boundary = world->CaptureAdoptionBoundary();
    output.prepared_runtime = std::shared_ptr<WorldRuntime>(Runtime(false)); output.scalar_projection_complete = true;
    const auto old = output;
    Check(AdoptTo(input, &output) == kAdoptionVersion && SameOutput(output, old) &&
        install == 1 && migrate == 1 && target_install == 0 && acceptance == 0 && world->ExportCheckpoint() == before,
        "迁移回调隐藏关系在目标构造/安装/验收前拒绝且旧完整交付不变");
    hidden = false;
    Check(AdoptTo(input, &output) == ErrorCode::SUCCESS && install == 2 && migrate == 2 && target_install == 1 &&
        acceptance == 1 && output.prepared_runtime && output.migrated_checkpoint.definition_version == 18 &&
        world->ExportCheckpoint() == before, "实际标量显式迁移到达目标安装/验收");
}
void HiddenMetadata() {
    stage = "hidden-metadata";
    auto scalar = Runtime(false); Setup(scalar->SubmitAction(Request(*scalar, 901)).Succeeded());
    const auto clean = scalar->ExportCheckpoint(); auto output = std::vector<u8>{7, 1}; const auto old = output;
    std::string error;
    const auto evidence = Evidence(); unsigned callbacks = 0;
    WorldPackageAuthorAdoptionInput input;
    input.evidence = &evidence; input.trunk_runtime = scalar.get(); input.fork_source_runtime = scalar.get();
    input.expected_release_fingerprint = 6601; input.expected_lock_fingerprint = 6602;
    input.rule_installer = [&](WorldRuntime& candidate, const auto&, std::string*) {
        ++callbacks; return candidate.RegisterRule(kRule, ScalarRule());
    };
    WorldPackageAuthorAdoptionOutput prepared;
    prepared.source_boundary = scalar->CaptureAdoptionBoundary(); prepared.migrated_checkpoint = clean;
    std::unique_ptr<WorldRuntime> clone; Setup(scalar->CloneForCheckpoint(clean, &clone) == ErrorCode::SUCCESS);
    prepared.prepared_runtime = std::shared_ptr<WorldRuntime>(std::move(clone)); prepared.patch_set = OldPatches();
    const auto old_prepared = prepared;
    const auto relation_checkpoint = Runtime(true, true)->ExportCheckpoint();
    const auto published = relation_checkpoint.actions.begin()->second.origin;
    const auto check = [&](auto change, const WorldCheckpoint* base = nullptr) {
        auto hidden = base ? *base : clean; change(hidden);
        const auto original_hidden = hidden;
        Check(!WorldRuntime::IsScalarCheckpointRepresentation(hidden) &&
            WorldCheckpointCodec::Encode(hidden, &output, &error) == kVersion && output == old,
            "schema2手改tag不能丢失隐藏关系元数据");
        Check(scalar->RestoreCheckpoint(hidden) == kVersion && scalar->ExportCheckpoint() == clean &&
            hidden == original_hidden, "隐藏元数据普通恢复提前拒绝且保护正式世界与输入");
        input.trunk_checkpoint = &hidden;
        Check(AdoptTo(input, &prepared) == kAdoptionVersion && callbacks == 0 && SameOutput(prepared, old_prepared),
            "作者独立检查点全部隐藏元数据在安装前拒绝");
        auto tampered = old_prepared; tampered.source_boundary.checkpoint = hidden;
        const auto saved_source = tampered;
        Check(CommitAuthorAdoption(*scalar, tampered, &error) == kAdoptionVersion && scalar->ExportCheckpoint() == clean &&
            SameOutput(tampered, saved_source), "public Commit来源隐藏表示拒绝");
        tampered = old_prepared; tampered.migrated_checkpoint = hidden;
        const auto saved = tampered;
        Check(CommitAuthorAdoption(*scalar, tampered, &error) == kAdoptionVersion && scalar->ExportCheckpoint() == clean &&
            SameOutput(tampered, saved), "public Commit目标隐藏表示拒绝");
    };
    check([](auto& c) { c.schema_version = 3; });
    check([](auto& c) { c.profile = WorldRuntimeProfile::RELATIONS; });
    check([](auto& c) { c.relations = Runtime(true)->ExportCheckpoint().relations; });
    check([](auto& c) { c.actions.begin()->second.rule_source = {"hidden", 1, 8}; });
    check([](auto& c) { c.actions.begin()->second.relation_effect_count = 1; });
    check([](auto& c) { c.actions.begin()->second.relation_changes = {{RelationEffectKind::CLOSE, {1}}}; });
    check([](auto& c) { c.actions.begin()->second.relation_contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 1}}; });
    check([](auto& c) { c.actions.begin()->second.phases.back().rule_source = {"hidden", 1, 8}; });
    check([](auto& c) { c.actions.begin()->second.phases.back().relation_effect_count = 1; });
    check([](auto& c) { c.actions.begin()->second.phases.back().relation_changes = {{RelationEffectKind::CLOSE, {1}}}; });
    check([](auto& c) { c.actions.begin()->second.phases.back().relation_contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 1}}; });
    check([](auto& c) { c.receipts.begin()->second.receipt.rule_source = {"hidden", 1, 8}; });
    check([](auto& c) { c.receipts.begin()->second.receipt.relation_effect_count = 1; });
    check([](auto& c) { c.receipts.begin()->second.receipt.relation_changes = {{RelationEffectKind::CLOSE, {1}}}; });
    check([](auto& c) { c.receipts.begin()->second.receipt.relation_contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 1}}; });
    check([](auto& c) { c.events.back().relation_effect_count = 1; });
    check([](auto& c) { ActiveLongAction active; active.rule_source = {"hidden", 1, 8}; c.active_actions.emplace(22, active); });
    check([&](auto& c) { c.branch = relation_checkpoint.branch; });
    check([&](auto& c) { c.entities.begin()->second.born = relation_checkpoint.entities.begin()->second.born; });
    check([&](auto& c) { c.actions.begin()->second.origin = published; });
    check([&](auto& c) { c.actions.begin()->second.phases.back().origin = published; });
    check([&](auto& c) { c.receipts.begin()->second.receipt.origin = published; });
    check([&](auto& c) { c.events.back().origin = published; });
    check([](auto& c) { c.events.front().entity_identity = c.entities.begin()->first; });
    auto active_scalar = Runtime(false);
    Setup(active_scalar->RegisterRule(79, [](const ActionSnapshot& view) {
        ActionEvaluation value; value.state = view.request.requested_state;
        if (view.request.action_id == 0)
            value.reservation_mutations = {{view.request.actor, 91, MutationOp::ADD, PropertyValue(i64{-1})}};
        return value;
    }) == ErrorCode::SUCCESS);
    auto active_request = Request(*active_scalar, 903); active_request.rule_id = 79;
    Setup(active_scalar->StartLongAction(active_request).Succeeded());
    const auto active_clean = active_scalar->ExportCheckpoint();
    Setup(WorldRuntime::CheckCheckpoint(active_clean) == ErrorCode::SUCCESS);
    check([&](auto& c) { c.active_actions.begin()->second.start_origin = published; }, &active_clean);
    std::vector<u8> encoded; Setup(WorldCheckpointCodec::Encode(clean, &encoded) == ErrorCode::SUCCESS);
    WorldCheckpoint restored; Check(WorldCheckpointCodec::Decode(encoded, &restored) == ErrorCode::SUCCESS && restored == clean,
        "原schema2真实字节往返不变");
    std::vector<u8> journal; Setup(WorldEventJournal::Append(clean.revision, encoded, &journal) == ErrorCode::SUCCESS);
    Check(WorldEventJournal::ReadLatest(journal).Succeeded(), "独立旧日志读写继续支持");
    unsigned calls = 0; std::vector<u8> written;
    Check(WorldPersistenceStore::Save(*scalar, [&](std::span<const u8> bytes) {
        ++calls; written.assign(bytes.begin(), bytes.end()); return WorldCheckpointCodec::Decode(bytes, &restored);
    }).Succeeded() && calls == 1 && written == encoded && restored == clean, "真实标量writer控制");
    auto hidden_snapshot = scalar->Snapshot(); hidden_snapshot.relations = Runtime(true)->Snapshot().relations;
    auto patches = OldPatches(); const auto saved_patches = patches;
    Check(BuildPatchesFromSnapshotDiff(hidden_snapshot, scalar->Snapshot(), &patches, &error) == kAdoptionVersion &&
        SamePatch(patches, saved_patches), "手改标量profile仍不能隐藏关系section");
    const auto check_snapshot = [&](auto change) {
        const auto current = scalar->Snapshot(); auto hidden = current; change(hidden);
        Check(!WorldRuntime::IsScalarSnapshotRepresentation(hidden), "标量快照不能携带独立分支或出生来源");
        for (const bool source_side : {true, false}) {
            Check(BuildPatchesFromSnapshotDiff(source_side ? hidden : current,
                source_side ? current : hidden, &patches, &error) == kAdoptionVersion &&
                SamePatch(patches, saved_patches) && scalar->ExportCheckpoint() == clean && callbacks == 0,
                "快照双侧来源保护在投影或安装前拒绝且旧补丁不变");
        }
    };
    check_snapshot([&](auto& s) { s.branch = relation_checkpoint.branch; });
    check_snapshot([&](auto& s) { s.entities.begin()->second.born = relation_checkpoint.entities.begin()->second.born; });
    const std::filesystem::path file = "scalar-positive.wlc";
    const auto saved = WorldPersistenceStore::SaveToFile(*scalar, file.string());
    auto target = Runtime(false);
    Check(saved.Succeeded() && saved.lock_acquired && saved.lock_released &&
        WorldPersistenceStore::RestoreFromFile(*target, file.string(), &error) == ErrorCode::SUCCESS &&
        target->ExportCheckpoint() == clean, "受支持标量真实文件保存/恢复控制");
    std::filesystem::remove(file); std::filesystem::remove(file.string() + ".lock");
}
}
int main() {
    const auto evidence = Evidence();
    for (const bool facts : {false, true}) {
        auto relation = Runtime(true, facts);
        Persistence(*relation); Builder(*relation); Adoption(*relation, evidence); Preview(*relation);
    }
    HiddenMetadata();
    MigrationOutput(evidence);
    std::printf("workflow guards checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
