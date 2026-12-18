// 完整历史中的错误不能被最后一条有效记录掩盖；非法帧只作为读取边界输入。
#include <worldloom/kernel/world_persistence.hpp>
#include "../support/checkpoint_schema2_compatibility.hpp"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace {
using namespace worldloom::kernel;
using worldloom::core::ErrorCode;
int checks = 0, failures = 0;
void Check(bool value, const char* reason) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL %s\n", reason); }
}
std::vector<u8> Encode(const WorldCheckpoint& point) {
    std::vector<u8> bytes;
    Check(WorldCheckpointCodec::Encode(point, &bytes) == ErrorCode::SUCCESS, "encode actual checkpoint");
    return bytes;
}
void Put32(std::vector<u8>& bytes, u32 value) {
    for (unsigned i = 0; i < 32; i += 8) bytes.push_back(static_cast<u8>(value >> i));
}
void Put64(std::vector<u8>& bytes, u64 value) {
    for (unsigned i = 0; i < 64; i += 8) bytes.push_back(static_cast<u8>(value >> i));
}
// 独立按公开小端布局构造外部字节，不能依赖受测 Appender 接受非法数据。
std::vector<u8> Frame(Revision revision, std::span<const u8> payload,
                      u32 version = kWorldCheckpointSchemaVersion) {
    u64 checksum = 14695981039346656037ull;
    for (const auto value : payload) { checksum ^= value; checksum *= 1099511628211ull; }
    std::vector<u8> result;
    Put32(result, kWorldCheckpointJournalMagic); Put32(result, version);
    Put64(result, revision); Put64(result, payload.size()); Put64(result, checksum);
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}
void Patch64(std::vector<u8>& bytes, std::size_t offset, u64 value) {
    for (unsigned i = 0; i < 8; ++i) bytes.at(offset + i) = static_cast<u8>(value >> (i * 8));
}
struct Fixture {
    WorldCheckpoint pending, completed;
    std::vector<u8> first, last, first_frame, last_frame;
};
Fixture MakeFixture() {
    WorldRuntime source({901, 1});
    Check(source.CreateEntity({9}, {{1, PropertyValue(i64{7})}, {2, PropertyValue("history")}}).Succeeded(),
          "create actual actor with integer and text");
    Check(source.CreateEntity({10}, {{1, PropertyValue(i64{0})}}).Succeeded(), "create actual target");
    Check(source.RegisterRule(41, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        if (!snapshot.HasEntity(snapshot.request.actor) || !snapshot.HasEntity(snapshot.request.target)) {
            result.state = ActionState::REJECTED; result.reason = "关系端点不存在"; return result;
        }
        if (snapshot.request.requested_state == ActionState::COMPLETED) {
            result.state = ActionState::COMPLETED;
            result.mutations.push_back({snapshot.request.target, 1, MutationOp::SET, PropertyValue(i64{9})});
        } else {
            result.state = ActionState::RUNNING;
            result.reservation_mutations.push_back({snapshot.request.actor, 1, MutationOp::ADD, PropertyValue(i64{-2})});
        }
        result.reason = "真实预约和完成";
        return result;
    }) == ErrorCode::SUCCESS, "register actual reservation rule");
    const ActionRequest request{source.GetAddress(), {9}, {10}, 41, 900, 0, WorldTime{0},
                                "reserve", 0, ActionState::PREPARED};
    const auto started = source.StartLongAction(request);
    Check(started.Succeeded(), "start actual long action");
    Fixture fixture;
    fixture.pending = source.ExportCheckpoint();
    Check(source.AdvanceLongAction(started.action_id, ActionState::COMPLETED, 2, 901).Succeeded(),
          "complete actual long action");
    fixture.completed = source.ExportCheckpoint();
    fixture.first = Encode(fixture.pending); fixture.last = Encode(fixture.completed);
    fixture.first_frame = Frame(fixture.pending.revision, fixture.first);
    fixture.last_frame = Frame(fixture.completed.revision, fixture.last);
    return fixture;
}
void RejectWhole(const std::vector<u8>& journal, const char* reason) {
    WorldRuntime receiver({901, 1});
    Check(receiver.CreateEntity({99}, {{1, PropertyValue(i64{17})}, {2, PropertyValue("receiver")}}).Succeeded(),
          "receiver has actual nonempty old state");
    const auto before = receiver.ExportCheckpoint();
    const auto read = WorldEventJournal::ReadLatest(journal);
    Check(read.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && read.payload.empty(), reason);
    bool truncated = true;
    Check(WorldEventJournal::ReplayLatest(receiver, journal, &truncated) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
          receiver.ExportCheckpoint() == before && !truncated, "whole-history rejection retains complete receiver");
    const std::string text(reinterpret_cast<const char*>(journal.data()), journal.size());
    std::istringstream input(text, std::ios::binary);
    Check(WorldEventJournal::ReplayLatestFromStream(receiver, input, &truncated) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
          receiver.ExportCheckpoint() == before, "real stream rejects the same invalid history");
}
void RejectPayload(const Fixture& fixture, const std::vector<u8>& payload, Revision revision, const char* reason) {
    auto journal = Frame(revision, payload);
    journal.insert(journal.end(), fixture.last_frame.begin(), fixture.last_frame.end());
    RejectWhole(journal, reason);
    WorldRuntime empty({901, 1});
    auto previous = Frame(0, Encode(empty.ExportCheckpoint()));
    const auto old_bytes = previous;
    Check(WorldEventJournal::Append(revision, payload, &previous) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
          previous == old_bytes, "invalid append retains the complete previous bytes");
}
void EarlierRecords(const Fixture& fixture) {
    auto invalid = fixture.first; invalid[4] = 1;
    RejectPayload(fixture, invalid, fixture.pending.revision, "reject unknown internal checkpoint schema");
    invalid = fixture.first; invalid[0] ^= 1;
    RejectPayload(fixture, invalid, fixture.pending.revision, "reject complete invalid inner magic");
    RejectPayload(fixture, fixture.first, fixture.pending.revision - 1, "frame revision equals actual checkpoint revision");
    auto point = fixture.pending; point.next_identity = 0;
    RejectPayload(fixture, Encode(point), point.revision, "validate earlier identity sequence");
    // 活动行动自身 ID 由映射键编码；修改真正进入载荷的请求 ID，不能测未序列化副本。
    point = fixture.pending; point.active_actions.begin()->second.request.action_id += 100;
    RejectPayload(fixture, Encode(point), point.revision, "validate earlier nonempty active action");

    for (const auto address : {WorldAddress{902, 1}, WorldAddress{901, 2}}) {
        WorldRuntime other(address);
        Check(other.CreateEntity({9}, {{1, PropertyValue(i64{8})}}).Succeeded(), "create actual alternate context");
        auto prefix = Frame(other.GetRevision(), Encode(other.ExportCheckpoint()));
        prefix.insert(prefix.end(), fixture.last_frame.begin(), fixture.last_frame.end());
        RejectWhole(prefix, "one journal cannot silently switch world or branch");
    }
    WorldRuntime domain({901, 1}, 2);
    Check(domain.CreateEntity({9}, {{1, PropertyValue(i64{8})}}).Succeeded(), "create actual alternate time domain");
    auto prefix = Frame(domain.GetRevision(), Encode(domain.ExportCheckpoint()));
    prefix.insert(prefix.end(), fixture.last_frame.begin(), fixture.last_frame.end());
    RejectWhole(prefix, "one journal cannot silently switch time domain");

    auto tail = fixture.last_frame; tail.resize(kWorldCheckpointJournalHeaderBytes);
    Patch64(tail, 16, kWorldCheckpointMaxPayloadBytes + kWorldCheckpointHeaderBytes + 1);
    prefix = fixture.first_frame; prefix.insert(prefix.end(), tail.begin(), tail.end());
    RejectWhole(prefix, "oversize complete header is invalid, not a tolerated truncated tail");
    tail = Frame(fixture.completed.revision, {});
    prefix = fixture.first_frame; prefix.insert(prefix.end(), tail.begin(), tail.end());
    RejectWhole(prefix, "complete empty payload is invalid");
}
void RejectSemanticPoint(const Fixture& fixture, const WorldCheckpoint& point, const char* reason) {
    Check(WorldRuntime::CheckCheckpoint(point) != ErrorCode::SUCCESS, reason);
    WorldRuntime receiver({901, 1});
    Check(receiver.RestoreCheckpoint(fixture.completed) == ErrorCode::SUCCESS,
          "semantic receiver has actual completed action, receipts and event history");
    const auto before = receiver.ExportCheckpoint();
    Check(receiver.RestoreCheckpoint(point) != ErrorCode::SUCCESS &&
          receiver.ExportCheckpoint() == before, "invalid semantic checkpoint retains complete adopted receiver");
    const auto payload = Encode(point);
    Check(WorldPersistenceStore::Restore(receiver, payload) != ErrorCode::SUCCESS &&
          receiver.ExportCheckpoint() == before, "invalid encoded semantic checkpoint retains complete receiver");
    const auto frame = Frame(point.revision, payload);
    const auto read = WorldEventJournal::ReadLatest(frame);
    Check(read.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && read.payload.empty(),
          "invalid semantic checkpoint cannot be the only complete journal frame");
    WorldRuntime journal_receiver({901, 1});
    Check(journal_receiver.RestoreCheckpoint(fixture.completed) == ErrorCode::SUCCESS,
          "journal receiver starts with complete completed-action history");
    bool truncated = true;
    Check(WorldEventJournal::ReplayLatest(journal_receiver, frame, &truncated) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
          journal_receiver.ExportCheckpoint() == fixture.completed && !truncated,
          "semantic journal rejection retains old entities, actions, reservations, receipts and events");
    // 必须同时检查直接恢复和较早完整帧；最后合法记录不能掩盖错误预约/阶段。
    RejectPayload(fixture, payload, point.revision, reason);
}
void ActionConsistency(const Fixture& fixture) {
    Check(WorldRuntime::CheckCheckpoint(fixture.pending) == ErrorCode::SUCCESS &&
          WorldRuntime::CheckCheckpoint(fixture.completed) == ErrorCode::SUCCESS,
          "actual pending and consumed-reservation boundaries remain valid");
    auto point = fixture.completed;
    // 完成已经消费预约；重新挂入旧待办会允许后续取消退款，不能当成合法历史。
    point.active_actions = fixture.pending.active_actions;
    RejectSemanticPoint(fixture, point, "completed action cannot regain old pending reservations");

    point = fixture.pending;
    point.active_actions.begin()->second.state = ActionState::WAITING;
    point.active_actions.begin()->second.request.requested_state = ActionState::WAITING;
    RejectSemanticPoint(fixture, point, "active state agrees with the current action phase");
    point = fixture.pending;
    point.actions.begin()->second.request.requested_state = ActionState::WAITING;
    RejectSemanticPoint(fixture, point, "long action request agrees with its recorded current phase");
    point = fixture.pending;
    point.active_actions.clear();
    RejectSemanticPoint(fixture, point, "nonterminal long action retains its active lifecycle record");

    // 两份记录由正式入口同时写入同一个完整请求；不能只核对非零身份和世界地址。
    point = fixture.pending;
    point.active_actions.begin()->second.request.actor = {10};
    RejectSemanticPoint(fixture, point, "active request retains recorded actor");
    point = fixture.pending;
    point.active_actions.begin()->second.request.target = {9};
    RejectSemanticPoint(fixture, point, "active request retains recorded target");
    point = fixture.pending;
    point.active_actions.begin()->second.request.rule_id = 42;
    RejectSemanticPoint(fixture, point, "active request retains recorded rule");
    point = fixture.pending;
    point.active_actions.begin()->second.request.parameters = "different reservation source";
    RejectSemanticPoint(fixture, point, "active request retains recorded parameters");
    point = fixture.pending;
    point.active_actions.begin()->second.request.request_id = 902;
    RejectSemanticPoint(fixture, point, "active request retains recorded request key");
    point = fixture.pending;
    point.active_actions.begin()->second.request.expected_revision = fixture.pending.revision - 1;
    RejectSemanticPoint(fixture, point, "active request retains recorded expected revision");
    point = fixture.pending;
    point.active_actions.begin()->second.request.at_time = 1;
    RejectSemanticPoint(fixture, point, "active request retains recorded request time");

    point = fixture.pending;
    --point.active_actions.begin()->second.started_revision;
    RejectSemanticPoint(fixture, point, "active start revision is the actual first adopted phase");
    point = fixture.pending;
    --point.active_actions.begin()->second.started_time;
    RejectSemanticPoint(fixture, point, "active start time is the actual first adopted phase");

    // schema 2 未保存初始效果全集，不能从现有余额反推预约金额；这里只检查已有预约契约。
    point = fixture.pending;
    point.active_actions.begin()->second.reservations.front().operation = MutationOp::SET;
    RejectSemanticPoint(fixture, point, "restored reservations remain numeric ADD deductions");
    point = fixture.pending;
    point.active_actions.begin()->second.reservations.front().value = PropertyValue(i64{2});
    RejectSemanticPoint(fixture, point, "restored reservations cannot invent positive deductions");
    point = fixture.pending;
    point.active_actions.begin()->second.reservations.front().entity = {99};
    RejectSemanticPoint(fixture, point, "restored reservations retain existing target identities");
}
void ValidAndTruncated(const Fixture& fixture) {
    std::vector<u8> journal;
    Check(WorldEventJournal::Append(fixture.pending.revision, fixture.first, &journal) == ErrorCode::SUCCESS &&
          journal == fixture.first_frame, "valid append preserves original schema 2 frame bytes");
    Check(WorldEventJournal::Append(fixture.completed.revision, fixture.last, &journal) == ErrorCode::SUCCESS,
          "append complete actual terminal state");
    const auto read = WorldEventJournal::ReadLatest(journal);
    Check(read.error_code == ErrorCode::SUCCESS && read.payload == fixture.last &&
          read.revision == fixture.completed.revision && !read.truncated_tail, "validated full history selects actual last boundary");
    WorldRuntime restored({901, 1});
    Check(WorldEventJournal::ReplayLatest(restored, journal) == ErrorCode::SUCCESS &&
          restored.ExportCheckpoint() == fixture.completed, "complete recovery retains actions, cached receipts and events");
    const auto before = restored.ExportCheckpoint();
    Check(restored.AdvanceLongAction(fixture.completed.actions.begin()->first, ActionState::COMPLETED, 2, 901).Succeeded() &&
          restored.ExportCheckpoint() == before, "replayed request does not consume resources twice");
    auto repeated = journal; repeated.insert(repeated.end(), fixture.last_frame.begin(), fixture.last_frame.end());
    Check(WorldEventJournal::ReadLatest(repeated).error_code == ErrorCode::SUCCESS, "identical same-revision records remain valid");
    auto different = fixture.completed;
    different.entities.at({9}).fields.at(2) = PropertyValue("different same-revision value");
    const auto different_frame = Frame(different.revision, Encode(different));
    repeated = journal; repeated.insert(repeated.end(), different_frame.begin(), different_frame.end());
    RejectWhole(repeated, "different same-revision checkpoint is rejected");
    auto backwards = fixture.last_frame;
    backwards.insert(backwards.end(), fixture.first_frame.begin(), fixture.first_frame.end());
    RejectWhole(backwards, "actual earlier valid boundary cannot follow later revision");
    for (const auto clipped : {std::size_t{1}, std::size_t{15}, std::size_t{31}, std::size_t{32},
                               fixture.last_frame.size() - 1}) {
        auto truncated = fixture.first_frame;
        truncated.insert(truncated.end(), fixture.last_frame.begin(), fixture.last_frame.begin() + clipped);
        const auto prefix = WorldEventJournal::ReadLatest(truncated);
        Check(prefix.error_code == ErrorCode::SUCCESS && prefix.truncated_tail && prefix.payload == fixture.first,
              "supported in-capacity incomplete tail keeps only the actual complete prefix");
        WorldRuntime pending({901, 1}); bool tail = false;
        Check(WorldEventJournal::ReplayLatest(pending, truncated, &tail) == ErrorCode::SUCCESS && tail &&
              pending.ExportCheckpoint() == fixture.pending, "truncated tail restores complete actual reservation state");
    }
    Check(WorldEventJournal::ReadLatest({}).error_code == ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED,
          "empty journal has no invented checkpoint");

    // 非零身份游标可以从空闲槽位开始搜索；不能为修正夹具而拒绝合法旧记录。
    auto lower_cursor = fixture.pending; lower_cursor.next_identity = 1;
    const auto lower_frame = Frame(lower_cursor.revision, Encode(lower_cursor));
    WorldRuntime holes({901, 1});
    Check(WorldEventJournal::ReplayLatest(holes, lower_frame) == ErrorCode::SUCCESS &&
          holes.ExportCheckpoint() == lower_cursor, "valid nonzero lower identity cursor remains readable");
    const auto allocated = holes.CreateEntity({}, {{1, PropertyValue(i64{19})}});
    Check(allocated.Succeeded() && allocated.identity == PersistentIdentity{1} && holes.Snapshot().HasEntity({9}) &&
          holes.Snapshot().HasEntity({10}), "restored cursor allocates a free identity without replacing old objects");

    // 使用正式迁移入口生成兼容的新版边界，较早记录按自己的版本验证。
    WorldRuntime upgraded({901, 1}, 1, 0, 2, 2);
    Check(upgraded.RestoreCheckpointWithMigration(fixture.completed, [](const WorldCheckpoint& source,
        WorldCheckpoint* target, std::string*) {
        *target = source; target->definition_version = 2; target->time_domain_version = 2;
        return ErrorCode::SUCCESS;
    }) == ErrorCode::SUCCESS, "generate actual compatible definition and time-version migration");
    const auto new_point = upgraded.ExportCheckpoint();
    const auto new_frame = Frame(new_point.revision, Encode(new_point));
    auto mixed = fixture.first_frame; mixed.insert(mixed.end(), new_frame.begin(), new_frame.end());
    WorldRuntime current({901, 1}, 1, 0, 2, 2);
    Check(WorldEventJournal::ReplayLatest(current, mixed) == ErrorCode::SUCCESS &&
          current.ExportCheckpoint() == new_point, "older complete records retain their own definition/time versions");
}
void LegacySchema2Bytes() {
    // 直接读取 schema 2 兼容夹具字节；当前编码只用于证明往返不改变这些旧输入。
    for (const auto& sample : worldloom::tests::checkpoint_schema2_compatibility::samples) {
        std::printf("legacy_schema2_sample=%.*s bytes=%zu\n", static_cast<int>(sample.name.size()),
                    sample.name.data(), sample.bytes.size());
        WorldCheckpoint point;
        const auto decoded = WorldCheckpointCodec::Decode(sample.bytes, &point);
        Check(decoded == ErrorCode::SUCCESS, "decode nonempty schema 2 compatibility bytes");
        if (decoded != ErrorCode::SUCCESS) continue;
        Check(point.schema_version == 2 && !point.entities.empty() && !point.actions.empty() &&
              !point.receipts.empty() && !point.events.empty() &&
              (sample.name.ends_with("-pending") ? !point.active_actions.empty() : point.active_actions.empty()),
              "original sample retains actual entities, actions, receipts, events and declared lifecycle");
        Check(WorldRuntime::CheckCheckpoint(point) == ErrorCode::SUCCESS,
              "original schema 2 source passes complete semantic validation");
        WorldRuntime restored(point.address, point.time_domain, point.time,
                              point.definition_version, point.time_domain_version);
        Check(restored.RestoreCheckpoint(point) == ErrorCode::SUCCESS && restored.ExportCheckpoint() == point,
              "original sample restores complete checkpoint without inventing or dropping state");
        std::vector<u8> reencoded;
        Check(WorldCheckpointCodec::Encode(point, &reencoded) == ErrorCode::SUCCESS &&
              reencoded.size() == sample.bytes.size() &&
              std::equal(reencoded.begin(), reencoded.end(), sample.bytes.begin(), sample.bytes.end()),
              "current schema 2 encoding preserves every original saved byte");
        const auto frame = Frame(point.revision, sample.bytes, point.schema_version);
        const auto read = WorldEventJournal::ReadLatest(frame);
        Check(read.error_code == ErrorCode::SUCCESS && read.revision == point.revision && !read.truncated_tail &&
              read.payload.size() == sample.bytes.size() &&
              std::equal(read.payload.begin(), read.payload.end(), sample.bytes.begin(), sample.bytes.end()),
              "journal frame retains exact schema 2 compatibility checkpoint bytes");
        Check(WorldEventJournal::ReplayLatest(restored, frame) == ErrorCode::SUCCESS &&
              restored.ExportCheckpoint() == point, "original framed sample replays to the same complete boundary");
    }
}
}
int main() {
    const auto fixture = MakeFixture();
    EarlierRecords(fixture); ActionConsistency(fixture); ValidAndTruncated(fixture); LegacySchema2Bytes();
    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
