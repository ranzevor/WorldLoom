// 完整关系日志保留逐发布来源，追加和恢复均检查真实已有历史。
#include <worldloom/kernel/world_persistence.hpp>
#include "../support/checkpoint_schema2_compatibility.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <sstream>
#include <span>
#include <string>
#include <vector>

namespace {
using namespace worldloom::kernel;
unsigned checks = 0, failures = 0;
void Check(bool value, const char* reason) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL %s\n", reason); }
}
void Require(bool value, const char* reason) {
    Check(value, reason);
    if (!value) std::exit(1);
}
RelationOptions Options() {
    RelationOptions result;
    result.limits.source = {"journal-limit", 1, 9311};
    RelationTypeDefinition type;
    type.key = {100, 1}; type.meaning = "保管";
    type.source = {"journal-custody", 1, 9312};
    type.roles = {{1, "物件", 1, 1, true}, {2, "保管人", 1, 1, false}};
    result.types.emplace(type.key, type);
    return result;
}
RuleDefinition Rule(RuleId id) {
    RuleDefinition rule;
    rule.source = {"journal-rule", id, 9400 + id};
    rule.evaluator = [id](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        if (!snapshot.HasEntity({1}) || !snapshot.HasEntity({2}) || !snapshot.HasEntity({3})) {
            result.state = ActionState::REJECTED; result.reason = "保管参与者不存在"; return result;
        }
        RelationFactSpec spec;
        spec.type = {100, 1}; spec.endpoints = {{1, {1}}, {2, {id == 11 ? 2ull : 3ull}}};
        spec.begin = snapshot.time;
        if (id == 12) result.relation_effects.push_back({RelationEffectKind::CLOSE, {1}, {}});
        result.relation_effects.push_back({RelationEffectKind::CREATE, {}, spec});
        return result;
    };
    return rule;
}
void Bind(WorldRuntime& world) {
    for (auto id : {11ull, 12ull})
        Require(world.RegisterRuleSet(id, Rule(id)) == ErrorCode::SUCCESS, "安装真实保管规则");
}
ActionRequest Request(const WorldRuntime& world, RuleId id, u64 key) {
    return {.address = world.GetAddress(), .actor = {2}, .target = {1}, .rule_id = id,
        .request_id = key, .expected_revision = world.GetRevision(), .at_time = world.GetWorldTime()};
}
std::unique_ptr<WorldRuntime> Source() {
    auto world = std::make_unique<WorldRuntime>(WorldAddress{931, 1}, 7, 0, 2, 3, Options());
    for (u64 id = 1; id <= 3; ++id)
        Require(world->CreateEntity({id}, {{1, PropertyValue(std::string(145, 'p'))}}).Succeeded(),
            "正式创建保管参与者");
    Bind(*world);
    Require(world->SubmitAction(Request(*world, 11, 111)).Succeeded(), "正式建立保管事实");
    return world;
}
std::vector<u8> Encode(const WorldCheckpoint& point) {
    Require(WorldRuntime::CheckCheckpoint(point) == ErrorCode::SUCCESS, "帧来源单独完整有效");
    std::vector<u8> result;
    Require(WorldCheckpointCodec::Encode(point, &result) == ErrorCode::SUCCESS, "正式编码完整来源");
    return result;
}
void Put32(std::vector<u8>& output, u32 value) {
    for (unsigned shift = 0; shift < 32; shift += 8) output.push_back(static_cast<u8>(value >> shift));
}
void Put64(std::vector<u8>& output, u64 value) {
    for (unsigned shift = 0; shift < 64; shift += 8) output.push_back(static_cast<u8>(value >> shift));
}
// 非法段由独立外帧构造，不能要求受测追加器接受非法前缀。
std::vector<u8> Frame(const WorldCheckpoint& point, std::span<const u8> payload) {
    u64 checksum = 14695981039346656037ull;
    for (auto byte : payload) { checksum ^= byte; checksum *= 1099511628211ull; }
    std::vector<u8> result;
    Put32(result, kWorldCheckpointJournalMagic); Put32(result, point.schema_version);
    Put64(result, point.revision); Put64(result, payload.size()); Put64(result, checksum);
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}
std::vector<u8> Frame(const WorldCheckpoint& point) {
    const auto payload = Encode(point);
    return Frame(point, payload);
}
std::vector<u8> Joined(const WorldCheckpoint& before, const WorldCheckpoint& after) {
    auto result = Frame(before); const auto next = Frame(after);
    result.insert(result.end(), next.begin(), next.end()); return result;
}
template<class Runtime>
void PublicHistory(const WorldCheckpoint& before, const WorldCheckpoint& after, bool accepted) {
    if constexpr (requires { Runtime::CheckCheckpointHistory(before, after); }) {
        Check((Runtime::CheckCheckpointHistory(before, after) == ErrorCode::SUCCESS) == accepted,
            "公开完整历史校验符合两端真实状态");
    } else {
        Check(false, "缺少公开完整历史校验入口");
    }
}
void RejectPair(const WorldCheckpoint& before, const WorldCheckpoint& after, bool history_valid = false) {
    const auto before_bytes = Encode(before), after_bytes = Encode(after);
    PublicHistory<WorldRuntime>(before, after, history_valid);
    const auto log = Joined(before, after);
    const auto read = WorldEventJournal::ReadLatest(log);
    Check(read.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && read.payload.empty() &&
        !read.truncated_tail, "完整非法关系段拒绝且不交付最后载荷");
    auto old = Frame(before); const auto prior = old;
    Check(WorldEventJournal::Append(after.revision, after_bytes, &old) ==
        ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && old == prior, "非法续帧保护全部旧字节");
    auto receiver = Source(); const auto target_before = receiver->ExportCheckpoint();
    bool tail = true;
    Check(WorldEventJournal::ReplayLatest(*receiver, log, &tail) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        receiver->ExportCheckpoint() == target_before && !tail, "非法全历史恢复保持旧关系世界");
    const std::string text(reinterpret_cast<const char*>(log.data()), log.size());
    std::istringstream stream(text, std::ios::binary);
    Check(WorldEventJournal::ReplayLatestFromStream(*receiver, stream, &tail) ==
        ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && receiver->ExportCheckpoint() == target_before,
        "实际流拒绝完整非法关系历史");
    Check(Encode(before) == before_bytes && Encode(after) == after_bytes, "校验不改写两端来源");
}
void ValidRelations() {
    auto world = Source(); const auto first = world->ExportCheckpoint();
    Require(world->AdvanceTime(5) == ErrorCode::SUCCESS, "正式推进移交时刻");
    const auto request = Request(*world, 12, 112);
    const auto receipt = world->SubmitAction(request);
    Require(receipt.Succeeded(), "正式移交保管");
    const auto last = world->ExportCheckpoint();
    PublicHistory<WorldRuntime>(first, last, true);
    const auto bytes = Encode(last), log = Joined(first, last);
    const auto read = WorldEventJournal::ReadLatest(log);
    Check(read.Succeeded() && !read.truncated_tail && read.payload == bytes && read.revision == last.revision,
        "关系日志恢复最后完整原字节");
    std::vector<u8> appended;
    Check(WorldEventJournal::Save(*Source(), &appended).Succeeded(), "正式关系首帧保存");
    Check(WorldEventJournal::Save(*world, &appended).Succeeded() && appended == log, "关系续帧保留完整历史");
    const auto prior = appended;
    Check(WorldEventJournal::Save(*world, &appended).Succeeded() && appended.size() > prior.size() &&
        WorldEventJournal::ReadLatest(appended).payload == bytes, "同修订同字节重试保留重复帧政策");
    auto receiver = Source();
    Check(WorldEventJournal::ReplayLatest(*receiver, log) == ErrorCode::SUCCESS &&
        receiver->ExportCheckpoint() == last, "真实关系目标经正式恢复采用完整边界");
    if (receiver->ExportCheckpoint() == last) {
        Check(receiver->SubmitAction(request) == receipt && receiver->ExportCheckpoint() == last,
            "恢复后原移交请求只返回原回执");
        Require(receiver->CreateEntity({4}, {{1, PropertyValue(i64{9})}}).Succeeded(), "恢复后正式创建新实体");
        Check(receiver->ExportCheckpoint().entities.size() == 4, "恢复后完整发行边界可继续运行");
    }
    auto tail = log; tail.push_back(0x47);
    const auto partial = WorldEventJournal::ReadLatest(tail);
    Check(partial.Succeeded() && partial.truncated_tail && partial.payload == bytes, "关系短头尾保留末完整边界");
    const auto old = tail;
    Check(WorldEventJournal::Append(last.revision, bytes, &tail) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        tail == old, "可读关系截断尾不可继续追加");
    auto child = std::unique_ptr<WorldRuntime>{};
    Require(world->CloneForBranch({931, 2}, &child) == ErrorCode::SUCCESS, "实际关系边界形成子分支");
    const auto child_first = child->ExportCheckpoint();
    Require(child->CreateEntity({4}, {{1, PropertyValue(i64{12})}}).Succeeded(), "子分支正式创建新实体");
    const auto child_last = child->ExportCheckpoint();
    Check(WorldEventJournal::ReadLatest(Joined(child_first, child_last)).payload == Encode(child_last),
        "同子分支日志保留完整祖先来源");
    RejectPair(first, child_last);
}
void InvalidHistory() {
    auto world = Source(); const auto basic = world->ExportCheckpoint();
    Require(world->CreateEntity({4}, {{1, PropertyValue(i64{44})}}).Succeeded(), "真实非关系实体进入已知历史");
    const auto with_entity = world->ExportCheckpoint();
    auto alternate = Source();
    Require(alternate->AdvanceTime(5) == ErrorCode::SUCCESS, "独立有效来源推进时间");
    Require(alternate->SubmitAction(Request(*alternate, 12, 112)).Succeeded(), "独立有效来源完成移交");
    const auto without_entity = alternate->ExportCheckpoint();
    RejectPair(with_entity, without_entity);
    auto changed_options = with_entity;
    changed_options.relations.Get()->options.limits.source.content_fingerprint += 1;
    RejectPair(basic, changed_options);
    auto different_version = with_entity;
    ++different_version.definition_version;
    RejectPair(basic, different_version, true);
    different_version = with_entity;
    ++different_version.time_domain_version;
    RejectPair(basic, different_version, true);
    WorldRuntime scalar({931, 1}, 7, 0, 2, 3);
    for (u64 id = 1; id <= basic.revision + 1; ++id)
        Require(scalar.CreateEntity({id}, {{1, PropertyValue(i64{1})}}).Succeeded(), "显式标量来源有效");
    Require(scalar.GetRevision() > basic.revision, "profile切换控制不伴随修订倒退");
    RejectPair(basic, scalar.ExportCheckpoint());
}
void ScalarAppend() {
    WorldRuntime world({941, 1});
    Require(world.CreateEntity({1}, {{1, PropertyValue(i64{5})}}).Succeeded(), "真实标量首边界");
    const auto first = world.ExportCheckpoint();
    Require(world.CreateEntity({2}, {{1, PropertyValue(i64{6})}}).Succeeded(), "真实标量后边界");
    const auto last = world.ExportCheckpoint();
    const auto last_bytes = Encode(last);
    for (unsigned mode = 0; mode < 4; ++mode) {
        auto prior = Frame(mode == 1 ? last : first);
        if (mode == 0) prior[0] ^= 1;
        if (mode == 2) prior.push_back(0x47);
        auto incoming = first;
        if (mode == 3) incoming.entities.at({1}).fields.at(1) = PropertyValue(i64{99});
        const auto bytes = Encode(incoming), old = prior;
        Check(WorldEventJournal::Append(incoming.revision, bytes, &prior) ==
            ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && prior == old,
            "标量坏前缀、倒退、截断尾或同修订异载荷追加拒绝");
    }
    auto valid = Frame(first);
    Check(WorldEventJournal::Append(last.revision, last_bytes, &valid) == ErrorCode::SUCCESS &&
        WorldEventJournal::ReadLatest(valid).payload == last_bytes, "合法标量顺序追加控制");
    for (const auto& sample : worldloom::tests::checkpoint_schema2_compatibility::samples) {
        WorldCheckpoint point;
        Require(WorldCheckpointCodec::Decode(sample.bytes, &point) == ErrorCode::SUCCESS, "四份原字节解码");
        const auto frame = Frame(point);
        Check(WorldEventJournal::ReadLatest(frame).payload ==
            std::vector<u8>(sample.bytes.begin(), sample.bytes.end()), "旧标量日志保留原检查点字节");
    }
}
void ScalarCompatibleVersions() {
    for (unsigned mode = 0; mode != 3; ++mode) {
        const auto first_version = mode == 0 ? 1ull : 3ull;
        const auto last_version = mode == 0 ? 3ull : mode == 1 ? 1ull : 3ull;
        const auto first_time = mode == 2 ? WorldTime{5} : WorldTime{0};
        WorldRuntime before({946, 1}, 7, first_time, first_version, first_version);
        Require(before.CreateEntity({1}, {{1, PropertyValue(i64{5})}}).Succeeded(),
            "各自正式生成标量前边界");
        WorldRuntime after({946, 1}, 7, 0, last_version, last_version);
        Require(after.CreateEntity({1}, {{1, PropertyValue(i64{5})}}).Succeeded() &&
            after.CreateEntity({2}, {{1, PropertyValue(i64{6})}}).Succeeded(),
            "各自正式生成修订递增标量后边界");
        const auto first = before.ExportCheckpoint(), last = after.ExportCheckpoint();
        const auto last_bytes = Encode(last), log = Joined(first, last);
        Require(last.revision > first.revision &&
            (mode != 0 || last.definition_version > first.definition_version) &&
            (mode != 1 || last.definition_version < first.definition_version) &&
            (mode != 2 || last.time < first.time), "合法标量控制分别区分版本提升、版本下降和时间回退");
        PublicHistory<WorldRuntime>(first, last, true);
        const auto read = WorldEventJournal::ReadLatest(log);
        Check(read.Succeeded() && !read.truncated_tail && read.payload == last_bytes && read.revision == last.revision,
            "标量逐帧自身版本有效，不套用关系版本或时间非降约束");
        auto append = Frame(first);
        Check(WorldEventJournal::Append(last.revision, last_bytes, &append) == ErrorCode::SUCCESS && append == log,
            "标量升降安装版本和时间回退的合法新帧可继续追加");
        WorldRuntime receiver({946, 1}, 7, 0, last_version, last_version);
        Check(WorldEventJournal::ReplayLatest(receiver, log) == ErrorCode::SUCCESS &&
            receiver.ExportCheckpoint() == last, "目标实际标量版本匹配末帧时完整恢复");
    }
}
void SameRevisionRawBytes() {
    WorldRuntime negative({947, 1}, 7, 0, 2, 3), positive({947, 1}, 7, 0, 2, 3);
    Require(negative.CreateEntity({1}, {{1, PropertyValue(-0.0)},
        {2, PropertyValue(std::string(137, 'z'))}}).Succeeded() &&
        positive.CreateEntity({1}, {{1, PropertyValue(0.0)},
        {2, PropertyValue(std::string(137, 'z'))}}).Succeeded(), "正式生成同修订的正负零来源");
    const auto first = negative.ExportCheckpoint(), last = positive.ExportCheckpoint();
    const auto first_bytes = Encode(first), last_bytes = Encode(last);
    const auto& negative_value = first.entities.at({1}).fields.at(1);
    const auto& positive_value = last.entities.at({1}).fields.at(1);
    Require(std::get<f64>(negative_value.StorageValue()) == std::get<f64>(positive_value.StorageValue()) &&
        negative_value != positive_value && first != last && first_bytes != last_bytes && first.revision == last.revision,
        "正负零底层实数数值相等，属性和检查点按位不同且原字节不同");
    PublicHistory<WorldRuntime>(first, last, true);
    const auto log = Joined(first, last);
    const auto original = log;
    const auto read = WorldEventJournal::ReadLatest(log);
    Check(read.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && read.payload.empty() &&
        !read.truncated_tail, "同修订正负零位模式不同须拒绝不同原字节");
    auto append = Frame(first);
    const auto prior = append;
    Check(WorldEventJournal::Append(last.revision, last_bytes, &append) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        append == prior, "正负零数值相等不能绕过完整状态和原字节追加契约");
    const auto saved = WorldEventJournal::Save(positive, &append);
    Check(saved.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && saved.encoded && !saved.persisted &&
        append == prior, "正式保存拒绝同修订不同原字节并保护完整旧日志");
    WorldRuntime receiver({947, 1}, 7, 0, 2, 3);
    Require(receiver.RestoreCheckpoint(first) == ErrorCode::SUCCESS, "正负零恢复控制具有完整非空旧世界");
    bool truncated = true;
    Check(WorldEventJournal::ReplayLatest(receiver, log, &truncated) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        !truncated && Encode(receiver.ExportCheckpoint()) == first_bytes,
        "整段恢复拒绝原字节冲突并保留旧世界的负零位模式");
    const std::string text(reinterpret_cast<const char*>(log.data()), log.size());
    std::istringstream input(text, std::ios::binary);
    const auto streamed = WorldEventJournal::ReadLatestFromStream(input);
    Check(streamed.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && streamed.payload.empty() &&
        !streamed.truncated_tail, "流读取也按完整原字节拒绝正负零冲突");
    std::istringstream replay_input(text, std::ios::binary);
    Check(WorldEventJournal::ReplayLatestFromStream(receiver, replay_input, &truncated) ==
        ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && !truncated && Encode(receiver.ExportCheckpoint()) == first_bytes,
        "流恢复拒绝同修订原字节冲突并保留完整旧编码");
    Check(log == original && Encode(negative.ExportCheckpoint()) == first_bytes &&
        Encode(positive.ExportCheckpoint()) == last_bytes, "正负零拒绝保持两个正式来源及借用日志原字节");
}
u64 Little(std::span<const u8> bytes, std::size_t offset, unsigned width) {
    Require(width <= 8 && offset <= bytes.size() && width <= bytes.size() - offset,
        "独立小端字段读取范围有效");
    u64 value = 0;
    for (unsigned index = 0; index != width; ++index)
        value |= static_cast<u64>(bytes[offset + index]) << (8 * index);
    return value;
}
std::vector<u8> ReorderedScalarFields(const WorldCheckpoint& point, const std::vector<u8>& canonical) {
    // schema2固定语境为76B；首实体的数量、身份和字段数量各为8B，signed字段记录为13B。
    constexpr std::size_t prefix = 9 * 8 + 4;
    constexpr std::size_t entities = kWorldCheckpointHeaderBytes + prefix;
    constexpr std::size_t fields = entities + 3 * 8;
    constexpr std::size_t field_bytes = 4 + 1 + 8;
    Require(point.profile == WorldRuntimeProfile::SCALAR && point.schema_version == 2 &&
        canonical.size() >= fields + 2 * field_bytes && Little(canonical, 4, 4) == 2 &&
        Little(canonical, 8, 8) == canonical.size() - kWorldCheckpointHeaderBytes &&
        Little(canonical, entities, 8) == 1 && Little(canonical, entities + 8, 8) == 1 &&
        Little(canonical, entities + 16, 8) == 2,
        "schema2独立参考布局确认为一个实体和两个字段");
    Require(Little(canonical, fields, 4) == 31 && canonical.at(fields + 4) == 2 &&
        Little(canonical, fields + 5, 8) == 11 && Little(canonical, fields + field_bytes, 4) == 67 &&
        canonical.at(fields + field_bytes + 4) == 2 && Little(canonical, fields + field_bytes + 5, 8) == 19,
        "独立读取两个不同signed字段的实际编码和值");
    auto reordered = canonical;
    for (std::size_t index = 0; index != field_bytes; ++index) {
        const auto value = reordered[fields + index];
        reordered[fields + index] = reordered[fields + field_bytes + index];
        reordered[fields + field_bytes + index] = value;
    }
    u64 checksum = 14695981039346656037ull;
    for (std::size_t index = kWorldCheckpointHeaderBytes; index != reordered.size(); ++index) {
        checksum ^= reordered[index]; checksum *= 1099511628211ull;
    }
    for (unsigned index = 0; index != 8; ++index)
        reordered[16 + index] = static_cast<u8>(checksum >> (8 * index));
    WorldCheckpoint decoded;
    Require(WorldCheckpointCodec::Decode(reordered, &decoded) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpoint(decoded) == ErrorCode::SUCCESS && decoded == point &&
        Encode(decoded) == canonical && reordered != canonical,
        "字段次序互换原载荷实际解码为相同完整检查点，重新编码恢复规范次序且原字节不同");
    return reordered;
}
void SameStateDifferentRawBytes() {
    WorldRuntime source({950, 1}, 7, 0, 2, 3);
    Require(source.CreateEntity({1}, {{31, PropertyValue(i64{11})}, {67, PropertyValue(i64{19})}}).Succeeded(),
        "正式生成两个不同整数字段的schema2来源");
    const auto point = source.ExportCheckpoint();
    const auto canonical = Encode(point), reordered = ReorderedScalarFields(point, canonical);
    const auto canonical_frame = Frame(point, canonical), reordered_frame = Frame(point, reordered);
    PublicHistory<WorldRuntime>(point, point, true);
    const auto single = WorldEventJournal::ReadLatest(reordered_frame);
    Check(single.Succeeded() && !single.truncated_tail && single.revision == point.revision && single.payload == reordered,
        "单独合法schema2乱序字段原帧必须保留原字节，不先规范化");
    auto doubled = reordered_frame;
    doubled.insert(doubled.end(), reordered_frame.begin(), reordered_frame.end());
    auto repeated = reordered_frame;
    Check(WorldEventJournal::Append(point.revision, reordered, &repeated) == ErrorCode::SUCCESS && repeated == doubled &&
        WorldEventJournal::ReadLatest(repeated).payload == reordered, "同修订同原乱序载荷仍允许完整重复帧");
    auto conflict = canonical_frame;
    conflict.insert(conflict.end(), reordered_frame.begin(), reordered_frame.end());
    const auto read = WorldEventJournal::ReadLatest(conflict);
    Check(read.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && read.payload.empty() && !read.truncated_tail,
        "完整状态相等不能替代同修订的原载荷字节一致");
    auto appended = canonical_frame;
    Check(WorldEventJournal::Append(point.revision, reordered, &appended) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        appended == canonical_frame, "追加拒绝解码状态相等但字段原次序不同的同修订载荷");
    auto saved_bytes = reordered_frame;
    const auto saved = WorldEventJournal::Save(source, &saved_bytes);
    Check(saved.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && saved.encoded && !saved.persisted &&
        saved_bytes == reordered_frame, "正式规范编码保存不能改写同修订已有不同原载荷");
    WorldRuntime target({950, 1}, 7, 0, 2, 3);
    Require(target.RestoreCheckpoint(point) == ErrorCode::SUCCESS, "原字节冲突恢复控制保有完整非空旧状态");
    const auto boundary = target.CaptureAdoptionBoundary();
    bool truncated = true;
    Check(WorldEventJournal::ReplayLatest(target, conflict, &truncated) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID &&
        !truncated && target.ExportCheckpoint() == point && target.MatchesAdoptionBoundary(boundary),
        "原字节冲突拒绝恢复，状态相同也不能改变已知采用边界");
    const std::string text(reinterpret_cast<const char*>(conflict.data()), conflict.size());
    std::istringstream input(text, std::ios::binary);
    const auto streamed = WorldEventJournal::ReadLatestFromStream(input);
    Check(streamed.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && streamed.payload.empty() && !streamed.truncated_tail,
        "流读取拒绝完整解码状态相等但同修订原字节不同的全段");
    Check(Encode(source.ExportCheckpoint()) == canonical && WorldEventJournal::ReadLatest(reordered_frame).payload == reordered,
        "原载荷次序控制保持正式来源及借用原字节");
}
void AppendOptions() {
    WorldRuntime source({948, 1}, 7, 0, 2, 3);
    Require(source.CreateEntity({1}, {{1, PropertyValue(i64{5})},
        {2, PropertyValue(std::string(153, 'q'))}}).Succeeded(), "追加额度控制正式生成首帧来源");
    const auto first = source.ExportCheckpoint();
    Require(source.CreateEntity({2}, {{1, PropertyValue(i64{6})}}).Succeeded(), "追加额度控制正式生成后帧来源");
    const auto last = source.ExportCheckpoint();
    const auto payload = Encode(last), prefix = Frame(first), expected = Joined(first, last);
    struct Case { const char* label; WorldJournalReadOptions options; bool permitted; };
    const std::array<Case, 8> cases{{
        {"exact-bytes-and-frames", {static_cast<u64>(expected.size()), 2}, true},
        {"one-byte-short", {static_cast<u64>(expected.size() - 1), 2}, false},
        {"zero-total-bytes", {0, 2}, false},
        {"zero-frames", {static_cast<u64>(expected.size()), 0}, false},
        {"zero-both", {0, 0}, false},
        {"existing-frame-fills-budget", {static_cast<u64>(expected.size()), 1}, false},
        {"existing-prefix-over-total", {static_cast<u64>(prefix.size() - 1), 2}, false},
        {"u64-maxima", {std::numeric_limits<u64>::max(), std::numeric_limits<u64>::max()}, true}
    }};
    for (const auto& scenario : cases) {
        auto appended = prefix;
        std::string diagnostic;
        const auto code = WorldEventJournal::Append(last.revision, payload, &appended, &diagnostic, scenario.options);
        Check(code == (scenario.permitted ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_EVENT_LOG_INVALID) &&
            appended == (scenario.permitted ? expected : prefix),
            "显式追加额度精确接受或完整拒绝，不能先改写旧字节");
        auto saved_bytes = prefix;
        const auto saved = WorldEventJournal::Save(source, &saved_bytes, scenario.options);
        Check(saved.error_code == (scenario.permitted ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_EVENT_LOG_INVALID) &&
            saved.encoded && saved.persisted == scenario.permitted && saved.revision == last.revision &&
            saved.bytes == payload.size() && saved_bytes == (scenario.permitted ? expected : prefix),
            "正式保存采用相同总字节和帧预算并保护完整旧输出");
        Check(source.ExportCheckpoint() == last && Encode(source.ExportCheckpoint()) == payload,
            "追加额度成功和拒绝都保持实际完整源世界");
        std::printf("append_options_case=%s permitted=%u\n", scenario.label, scenario.permitted ? 1u : 0u);
    }
    const auto repeated = Joined(first, first);
    auto full = repeated;
    WorldJournalReadOptions options{static_cast<u64>(repeated.size() + Frame(last).size()), 2};
    Check(WorldEventJournal::Append(last.revision, payload, &full, nullptr, options) ==
        ErrorCode::ERR_WORLD_EVENT_LOG_INVALID && full == repeated,
        "相同原字节重复帧各占一次尝试，帧满时拒绝第三帧");
    ++options.max_frames;
    Check(WorldEventJournal::Append(last.revision, payload, &full, nullptr, options) == ErrorCode::SUCCESS &&
        WorldEventJournal::ReadLatest(full, options).payload == payload,
        "提高实际帧预算后保留全部重复历史并立即追加成功");
}
}
int main() {
    ValidRelations(); InvalidHistory(); ScalarAppend(); ScalarCompatibleVersions();
    SameRevisionRawBytes(); SameStateDifferentRawBytes(); AppendOptions();
    std::printf("checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
