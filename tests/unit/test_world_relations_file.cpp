// 完整关系存档经真实写入、实际安装恢复与正式行动继续使用。
#include <worldloom/kernel/world_persistence.hpp>
#include "../support/checkpoint_schema2_compatibility.hpp"
#include "../support/relations_checkpoint_schema3_golden.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <vector>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kRoot{821, 1};
const std::filesystem::path kFiles = "rel-file";
unsigned checks = 0, failures = 0;
void Check(bool value, const char* reason) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL check=%u reason=%s\n", checks, reason); }
}
void Require(bool value, const char* reason) {
    Check(value, reason);
    if (!value) std::exit(1);
}
RelationOptions Options() {
    RelationOptions result;
    result.limits.source = {"file-constraints", 1, 8211};
    RelationTypeDefinition type;
    type.key = {100, 1}; type.meaning = "物件归属";
    type.source = {"file-ownership", 1, 8212};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}};
    type.attributes = {{31, {31, PropertyValueKind::TEXT, true, "移交说明", "字节"}}};
    result.types.emplace(type.key, type);
    return result;
}
RelationFactSpec Spec(u64 object, u64 owner, WorldTime begin) {
    RelationFactSpec result;
    result.type = {100, 1}; result.endpoints = {{1, {object}}, {2, {owner}}};
    result.attributes = {{31, PropertyValue(std::string(257, 'a'))}};
    result.begin = begin;
    return result;
}
RuleDefinition Rule(RuleId id) {
    RuleDefinition result;
    result.source = {"file-rule", id, 8300 + id};
    result.evaluator = [id](const ActionSnapshot& view) {
        ActionEvaluation value;
        value.state = view.request.action_id == 0 && id != 31 ? ActionState::COMPLETED : view.request.requested_state;
        if (id == 11) value.relation_effects = {{RelationEffectKind::CREATE, {}, Spec(1, 2, view.time)}};
        if (id == 12) value.relation_effects = {{RelationEffectKind::CLOSE, {1}, {}},
            {RelationEffectKind::CREATE, {}, Spec(1, 3, view.time)}};
        if (id == 13) value.relation_effects = {{RelationEffectKind::CLOSE, {2}, {}},
            {RelationEffectKind::CREATE, {}, Spec(1, 2, view.time)}};
        if (id == 31 && view.request.action_id == 0) {
            value.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-2})}};
            auto planned = Spec(4, 2, 10); planned.planned_end = 30;
            value.relation_effects = {{RelationEffectKind::CREATE, {}, planned}};
        }
        if (id == 31 && view.request.action_id != 0 && view.request.requested_state == ActionState::CANCELLED)
            value.relation_effects = {{RelationEffectKind::CLOSE, {3}, {}}};
        return value;
    };
    return result;
}
ActionRequest Request(const WorldRuntime& world, RuleId id, u64 key) {
    return {.address = world.GetAddress(), .actor = {2}, .target = {1}, .rule_id = id,
        .request_id = key, .expected_revision = world.GetRevision(), .at_time = world.GetWorldTime()};
}
void Bind(WorldRuntime& world) {
    for (auto id : {11ull, 12ull, 13ull, 31ull})
        Require(world.RegisterRuleSet(id, Rule(id)) == ErrorCode::SUCCESS, "安装实际关系规则");
}
std::unique_ptr<WorldRuntime> Populated(bool descendants = true) {
    auto world = std::make_unique<WorldRuntime>(kRoot, 4, 0, 2, 3, Options());
    for (u64 id = 1; id <= 4; ++id)
        Require(world->CreateEntity({id}, {{1, PropertyValue(i64{10})},
            {2, PropertyValue(std::string(240, 'e'))}}).Succeeded(), "正式创建非空字段实体");
    Bind(*world);
    Require(world->SubmitAction(Request(*world, 11, 111)).Succeeded(), "正式建立初始归属");
    Require(world->AdvanceTime(5) == ErrorCode::SUCCESS, "推进正式移交时刻");
    Require(world->SubmitAction(Request(*world, 12, 112)).Succeeded(), "正式关闭旧归属并移交");
    const auto started = world->StartLongAction(Request(*world, 31, 131));
    Require(started.Succeeded(), "正式采用活动预约和未来关系");
    if (!descendants) return world;
    std::unique_ptr<WorldRuntime> child;
    Require(world->CloneForBranch({821, 2}, &child) == ErrorCode::SUCCESS, "非空根边界形成子分支");
    Require(child->AdvanceLongAction(started.action_id, ActionState::RUNNING, 6, 132).Succeeded(),
        "子分支正式推进祖先活动行动");
    std::unique_ptr<WorldRuntime> grand;
    Require(child->CloneForBranch({821, 3}, &grand) == ErrorCode::SUCCESS, "非空子边界形成孙分支");
    const auto checkpoint = grand->ExportCheckpoint();
    auto upgraded = std::make_unique<WorldRuntime>(checkpoint.address, 4, checkpoint.time, 3, 3, Options());
    Bind(*upgraded);
    Require(upgraded->RestoreCheckpointWithMigration(checkpoint, [](const auto& source, auto* target, auto*) {
        WorldCheckpoint migrated(source); migrated.definition_version = 3;
        migrated.entities.at({2}).fields.at(2) = PropertyValue(std::string("升级字段"));
        target->Swap(migrated); return ErrorCode::SUCCESS;
    }) == ErrorCode::SUCCESS, "真实定义版本迁移保留祖先历史");
    return upgraded;
}
WorldRuntimeInstallation Installation(const WorldCheckpoint& checkpoint) {
    WorldRuntimeInstallation result;
    result.address = checkpoint.address; result.profile = checkpoint.profile;
    result.time_domain = checkpoint.time_domain; result.definition_version = checkpoint.definition_version;
    result.time_domain_version = checkpoint.time_domain_version;
    if (checkpoint.profile == WorldRuntimeProfile::RELATIONS) {
        result.relations = Options();
        for (auto id : {11ull, 12ull, 13ull, 31ull}) result.rules.emplace(id, Rule(id));
    }
    return result;
}
std::unique_ptr<WorldRuntime> Empty(const WorldCheckpoint& checkpoint) {
    auto result = std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain, checkpoint.time,
        checkpoint.definition_version, checkpoint.time_domain_version, Options());
    Bind(*result);
    return result;
}
std::vector<u8> Encoded(const WorldCheckpoint& checkpoint) {
    std::vector<u8> result;
    Require(WorldCheckpointCodec::Encode(checkpoint, &result) == ErrorCode::SUCCESS,
        "完整合法边界经正式codec编码");
    return result;
}
std::string Text(std::span<const u8> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
std::vector<u8> Read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(input.is_open(), "真实文件可打开读取");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Write(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    Require(!output.fail(), "独立参考字节完整写入真实文件");
}
void Continue(WorldRuntime& world) {
    const auto before = world.ExportCheckpoint();
    Require(before.active_actions.size() == 1, "恢复后的活动预约仍存在");
    const auto action = before.active_actions.begin()->first;
    const auto cancelled = world.AdvanceLongAction(action, ActionState::CANCELLED, 7, 133);
    Check(cancelled.Succeeded(), "恢复后正式取消原活动行动");
    if (!cancelled.Succeeded()) return;
    const auto after_cancel = world.ExportCheckpoint();
    Check(after_cancel.active_actions.empty() && after_cancel.relations.Get()->facts.at({3}).IsCancelled() &&
        after_cancel.entities.at({2}).fields.at(1) == PropertyValue(i64{10}),
        "取消保留关系历史并只释放一次实际预约");
    Check(world.AdvanceLongAction(action, ActionState::CANCELLED, 7, 133) == cancelled &&
        world.ExportCheckpoint() == after_cancel, "恢复后取消重复请求不重复退款或结算");
    const auto request = Request(world, 13, 113);
    const auto transferred = world.SubmitAction(request);
    Check(transferred.Succeeded(), "恢复后再次正式移交物件");
    if (!transferred.Succeeded()) return;
    const auto after = world.ExportCheckpoint();
    Check(after.relations.Get()->facts.size() == 4 && after.relations.Get()->next_relation_id == 5 &&
        after.relations.Get()->facts.at({2}).closed.has_value(), "移交追加新事实且关闭旧事实不删历史");
    const auto old_identity = world.ResolveRelationIdentity({2});
    const auto new_identity = world.ResolveRelationIdentity({4});
    Check(old_identity && new_identity && world.GetRelation(*old_identity, 6).status == RelationQueryStatus::ACTIVE &&
        world.GetRelation(*old_identity, 7).status == RelationQueryStatus::INACTIVE &&
        world.GetRelation(*new_identity, 7).status == RelationQueryStatus::ACTIVE,
        "恢复后的公开关系查询保留移交半开区间");
    Check(world.SubmitAction(request) == transferred && world.ExportCheckpoint() == after,
        "恢复后移交重复请求保留完整边界");
    Check(WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS, "后续完整正式历史有效");
}
void Saving() {
    namespace reference = worldloom::tests::relations_checkpoint_schema3_golden;
    auto golden_world = reference::RebuildRuntime();
    const std::vector<u8> golden(reference::ownership_created.begin(), reference::ownership_created.end());
    const auto golden_before = golden_world->ExportCheckpoint();
    Require(golden_before == reference::ExpectedCheckpoint(), "独立非空样本等于公开规则重建边界");
    for (unsigned mode = 0; mode != 3; ++mode) {
        auto world = mode == 0 ? std::move(golden_world) : Populated(mode == 2);
        const auto before = world->ExportCheckpoint();
        const auto expected = mode == 0 ? golden : Encoded(before);
        if (mode == 2) Require(before.branch.Get()->forks.size() == 2 &&
            before.definition_version > before.events.back().origin.definition_version &&
            before.relations.Get()->facts.at({1}).closed.has_value() && !before.active_actions.empty(),
            "真实孙分支输入包含关闭历史、活动预约与不同发布版本");
        std::vector<u8> output{7, 8, 9}; std::vector<u8> written;
        unsigned calls = 0;
        const auto saved = WorldPersistenceStore::Save(*world, [&](std::span<const u8> bytes) {
            ++calls; written.assign(bytes.begin(), bytes.end());
            return written == expected ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
        }, &output);
        Check(saved.Succeeded() && saved.encoded && saved.persisted && saved.bytes == expected.size() &&
            saved.revision == before.revision && calls == 1 && written == expected && output == expected,
            "关系写入器完整确认实际字节与非空输出");
        std::ostringstream stream(std::ios::out | std::ios::binary);
        const auto streamed = WorldPersistenceStore::SaveToStream(*world, stream, &output);
        Check(streamed.Succeeded() && stream.str() == Text(expected) && output == expected,
            "关系输出流保存与实际codec完整字节一致");
        const auto path = kFiles / ("round-" + std::to_string(mode) + ".wlc");
        Write(path, std::array<u8, 3>{1, 2, 3});
        const auto file = WorldPersistenceStore::SaveToFile(*world, path.string(), &output);
        Check(file.Succeeded() && file.synced_file && file.synced_dir && file.lock_acquired && file.lock_released,
            "关系真实文件保存全部阶段确认");
        Check(Read(path) == expected && output == expected && !std::filesystem::exists(path.string() + ".tmp"),
            "真实目标完整替换且临时文件清理");
        Check(world->ExportCheckpoint() == before, "所有保存路径保持源完整边界");
    }
    WorldRuntime empty(kRoot, 4, -7, 2, 3, Options());
    std::vector<u8> empty_bytes;
    std::ostringstream empty_stream;
    const auto saved = WorldPersistenceStore::SaveToStream(empty, empty_stream, &empty_bytes);
    WorldCheckpoint decoded;
    Check(saved.Succeeded() && WorldCheckpointCodec::Decode(empty_bytes, &decoded) == ErrorCode::SUCCESS &&
        decoded == empty.ExportCheckpoint() && decoded.schema_version == 3,
        "空事实仍按完整关系profile保存schema3");
}
void ExistingRestore() {
    auto source = Populated(); const auto before = source->ExportCheckpoint();
    const auto bytes = Encoded(before); const auto path = kFiles / "restore.wlc"; Write(path, bytes);
    for (unsigned mode = 0; mode != 3; ++mode) {
        auto target = Empty(before); const auto old = target->ExportCheckpoint();
        std::string diagnostic;
        std::istringstream input(Text(bytes), std::ios::in | std::ios::binary);
        const auto code = mode == 0 ? WorldPersistenceStore::Restore(*target, bytes, &diagnostic)
            : mode == 1 ? WorldPersistenceStore::RestoreFromStream(*target, input, &diagnostic)
            : WorldPersistenceStore::RestoreFromFile(*target, path.string(), &diagnostic);
        Check(code == ErrorCode::SUCCESS && target->ExportCheckpoint() == before,
            "已有字节、流和文件入口恢复完整关系边界");
        if (code == ErrorCode::SUCCESS) Continue(*target);
        else Check(target->ExportCheckpoint() == old, "恢复失败保持旧正式边界");
    }
    Check(source->ExportCheckpoint() == before && Read(path) == bytes, "恢复与继续行动保持源世界及原文件");
}
template<class Store>
void NewFactories() {
    if constexpr (requires(std::span<const u8> bytes, std::istream& stream, const std::string& path,
                           const WorldRuntimeInstallation& installation, std::unique_ptr<WorldRuntime>* output,
                           std::string* diagnostic) {
        Store::CreateFromBytes(bytes, installation, output, diagnostic);
        Store::CreateFromStream(stream, installation, output, diagnostic);
        Store::CreateFromFile(path, installation, output, diagnostic);
    }) {
        auto source = Populated(); const auto before = source->ExportCheckpoint();
        const auto bytes = Encoded(before); const auto installation = Installation(before);
        const auto path = kFiles / "factory.wlc"; Write(path, bytes);
        for (unsigned mode = 0; mode != 3; ++mode) {
            auto output = Populated(false); auto* old = output.get();
            const auto old_boundary = output->ExportCheckpoint();
            std::string diagnostic;
            auto invoke = [&](const WorldRuntimeInstallation& actual, std::unique_ptr<WorldRuntime>* owner) {
                std::istringstream stream(Text(bytes), std::ios::in | std::ios::binary);
                return mode == 0 ? Store::CreateFromBytes(bytes, actual, owner, &diagnostic)
                    : mode == 1 ? Store::CreateFromStream(stream, actual, owner, &diagnostic)
                    : Store::CreateFromFile(path.string(), actual, owner, &diagnostic);
            };
            for (unsigned bad = 0; bad != 9; ++bad) {
                auto actual = installation;
                switch (bad) {
                    case 0: actual.rules.erase(31); break;
                    case 1: ++actual.rules.at(31).source.content_fingerprint; break;
                    case 2: ++actual.relations->limits.source.content_fingerprint; break;
                    case 3: ++actual.relations->types.at({100, 1}).source.content_fingerprint; break;
                    case 4: ++actual.address.branch_id; break;
                    case 5: actual.profile = WorldRuntimeProfile::SCALAR; break;
                    case 6: ++actual.definition_version; break;
                    case 7: ++actual.time_domain_version; break;
                    case 8: ++actual.time_domain; break;
                }
                Check(invoke(actual, &output) != ErrorCode::SUCCESS && output.get() == old &&
                    output->ExportCheckpoint() == old_boundary, "实际安装不符拒绝并保留非空旧所有者");
            }
            Check(invoke(installation, nullptr) != ErrorCode::SUCCESS, "新工厂空输出拒绝");
            const auto code = invoke(installation, &output);
            Check(code == ErrorCode::SUCCESS && output && output.get() != old &&
                output->ExportCheckpoint() == before, "同输入纠正实际安装后交付完整新实例");
            if (code == ErrorCode::SUCCESS && output) Continue(*output);
        }
        Check(source->ExportCheckpoint() == before && Read(path) == bytes, "新实例工厂保护源世界和输入文件");
        namespace reference = worldloom::tests::relations_checkpoint_schema3_golden;
        const auto golden_expected = reference::ExpectedCheckpoint();
        WorldRuntimeInstallation golden_installation;
        golden_installation.address = reference::address; golden_installation.time_domain = 4;
        golden_installation.definition_version = 2; golden_installation.time_domain_version = 3;
        golden_installation.profile = WorldRuntimeProfile::RELATIONS;
        golden_installation.relations = reference::Options();
        auto golden_output = Populated(false);
        const auto golden_code = Store::CreateFromBytes(reference::ownership_created, golden_installation, &golden_output);
        Check(golden_code == ErrorCode::SUCCESS && golden_output &&
            golden_output->ExportCheckpoint() == golden_expected, "独立2700字节样本经实际安装新实例恢复");
        if (golden_code == ErrorCode::SUCCESS && golden_output) {
            Require(golden_output->RegisterRule(71, [](const ActionSnapshot&) {
                ActionEvaluation value; value.state = ActionState::COMPLETED;
                value.relation_effects = {{RelationEffectKind::CLOSE, {1}, {}}};
                return value;
            }, {"golden-close", 1, 8271}) == ErrorCode::SUCCESS, "独立恢复实例安装真实关闭规则");
            ActionRequest request; request.address = reference::address; request.actor = {1}; request.target = {2};
            request.rule_id = 71; request.request_id = 171; request.at_time = 6;
            const auto closed = golden_output->SubmitAction(request);
            Check(closed.Succeeded() && golden_output->ExportCheckpoint().relations.Get()->facts.at({1}).closed.has_value(),
                "独立样本恢复后正式结束原保管关系");
        }
        for (const auto& sample : worldloom::tests::checkpoint_schema2_compatibility::samples) {
            WorldCheckpoint decoded;
            Require(WorldCheckpointCodec::Decode(sample.bytes, &decoded) == ErrorCode::SUCCESS,
                "四份原schema2字节完整解码");
            const auto actual = Installation(decoded);
            auto output = Populated(false);
            const auto legacy_path = kFiles / (std::string(sample.name) + ".wlc"); Write(legacy_path, sample.bytes);
            for (unsigned mode = 0; mode != 3; ++mode) {
                std::istringstream stream(Text(sample.bytes), std::ios::in | std::ios::binary);
                const auto code = mode == 0 ? Store::CreateFromBytes(sample.bytes, actual, &output)
                    : mode == 1 ? Store::CreateFromStream(stream, actual, &output)
                    : Store::CreateFromFile(legacy_path.string(), actual, &output);
                Check(code == ErrorCode::SUCCESS && output && output->ExportCheckpoint() == decoded,
                    "四份原schema2经实际标量安装由各新工厂恢复");
                if (code != ErrorCode::SUCCESS || !output) continue;
                std::ostringstream saved;
                Check(Store::SaveToStream(*output, saved).Succeeded() && saved.str() == Text(sample.bytes),
                    "原schema2恢复再保存逐字节保持");
            }
            Check(Read(legacy_path) == std::vector<u8>(sample.bytes.begin(), sample.bytes.end()),
                "旧样本真实文件不被恢复操作改写");
        }
    } else {
        Check(false, "新增实际安装字节工厂尚未提供");
        Check(false, "新增实际安装流工厂尚未提供");
        Check(false, "新增实际安装文件工厂尚未提供");
    }
}
void LiveHistory() {
    auto target = Populated(false); const auto before = target->ExportCheckpoint();
    const auto boundary = target->CaptureAdoptionBoundary();
    Check(WorldPersistenceStore::Restore(*target, Encoded(before)) == ErrorCode::SUCCESS &&
        target->ExportCheckpoint() == before, "已知同边界合法恢复");
    const auto restored_boundary = target->CaptureAdoptionBoundary();
    for (unsigned bad = 0; bad != 5; ++bad) {
        auto candidate = before;
        switch (bad) {
            case 0: candidate.relations.Get()->facts.at({1}).spec.attributes.at(31) = PropertyValue(std::string(257, 'z')); break;
            case 1: ++candidate.relations.Get()->next_relation_id; break;
            case 2: ++candidate.next_action_id; break;
            case 3: ++candidate.next_identity; break;
            case 4: ++candidate.definition_version; break;
        }
        Require(WorldRuntime::CheckCheckpoint(candidate) == ErrorCode::SUCCESS,
            "独立候选合法但不能改写存活所有者已知历史");
        const auto bytes = Encoded(candidate); const auto path = kFiles / "history.wlc"; Write(path, bytes);
        std::istringstream stream(Text(bytes));
        const auto code = bad % 3 == 0 ? WorldPersistenceStore::Restore(*target, bytes)
            : bad % 3 == 1 ? WorldPersistenceStore::RestoreFromStream(*target, stream)
            : WorldPersistenceStore::RestoreFromFile(*target, path.string());
        Check(code != ErrorCode::SUCCESS && target->ExportCheckpoint() == before &&
            target->MatchesAdoptionBoundary(restored_boundary), "存活所有者拒绝过去事实和发行游标改写");
    }
    auto future = Populated(false);
    Require(future->AdvanceLongAction(before.active_actions.begin()->first, ActionState::RUNNING, 6, 132).Succeeded(),
        "正式形成新的活动阶段边界");
    const auto newer = future->ExportCheckpoint();
    Check(WorldPersistenceStore::Restore(*target, Encoded(newer)) == ErrorCode::SUCCESS &&
        target->ExportCheckpoint() == newer, "存活所有者允许保留全部历史的新边界恢复");
    const auto latest = target->CaptureAdoptionBoundary();
    Check(WorldPersistenceStore::Restore(*target, Encoded(before)) != ErrorCode::SUCCESS &&
        target->ExportCheckpoint() == newer && target->MatchesAdoptionBoundary(latest),
        "存活所有者拒绝删除已采用的未来阶段和发布历史");
    Check(!target->MatchesAdoptionBoundary(boundary), "合法恢复更新采用边界令牌");
}
void LegacyExisting() {
    for (const auto& sample : worldloom::tests::checkpoint_schema2_compatibility::samples) {
        WorldCheckpoint checkpoint;
        Require(WorldCheckpointCodec::Decode(sample.bytes, &checkpoint) == ErrorCode::SUCCESS,
            "旧字节作为独立来源解码");
        WorldRuntime target(checkpoint.address, checkpoint.time_domain, checkpoint.time,
            checkpoint.definition_version, checkpoint.time_domain_version);
        const auto path = kFiles / (std::string(sample.name) + "-old.wlc"); Write(path, sample.bytes);
        std::istringstream stream(Text(sample.bytes));
        Check(WorldPersistenceStore::Restore(target, sample.bytes) == ErrorCode::SUCCESS &&
            target.ExportCheckpoint() == checkpoint, "原schema2旧字节恢复保持");
        Check(WorldPersistenceStore::RestoreFromStream(target, stream) == ErrorCode::SUCCESS &&
            target.ExportCheckpoint() == checkpoint, "原schema2旧流恢复保持");
        Check(WorldPersistenceStore::RestoreFromFile(target, path.string()) == ErrorCode::SUCCESS &&
            target.ExportCheckpoint() == checkpoint, "原schema2旧文件恢复保持");
        std::ostringstream output;
        Check(WorldPersistenceStore::SaveToStream(target, output).Succeeded() && output.str() == Text(sample.bytes),
            "原schema2旧保存入口保留四份原字节");
        const auto entity = target.CreateEntity({}, {{1, PropertyValue(i64{17})}});
        Check(entity.Succeeded() && target.GetRevision() == checkpoint.revision + 1,
            "旧标量恢复后正式创建继续运行");
    }
}
class ShortWriteBuffer final : public std::streambuf {
public:
    explicit ShortWriteBuffer(bool throws) : throws_(throws) {}
    std::string written;
private:
    std::streamsize xsputn(const char* input, std::streamsize count) override {
        const auto accepted = count < 17 ? count : std::streamsize{17};
        written.append(input, static_cast<std::size_t>(accepted));
        if (throws_) throw std::runtime_error("检查点输出中断");
        return accepted;
    }
    bool throws_;
};
void FailedWriters() {
    auto world = Populated(); const auto before = world->ExportCheckpoint(); const auto expected = Encoded(before);
    for (unsigned mode = 0; mode != 3; ++mode) {
        std::vector<u8> output{8, 6, 4}, received;
        unsigned calls = 0;
        WorldPersistenceStore::WriteCallback callback;
        if (mode != 0) callback = [&](std::span<const u8> bytes) {
            ++calls;
            if (mode == 1) received.assign(bytes.begin(), bytes.end());
            else received.assign(bytes.begin(), bytes.begin() + 17);
            if (mode == 2) throw std::runtime_error("检查点写入确认中断");
            return ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
        };
        const auto receipt = WorldPersistenceStore::Save(*world, callback, &output);
        Check(receipt.error_code == (mode == 1 ? ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED
            : ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED) && receipt.encoded && !receipt.persisted &&
            receipt.bytes == expected.size() && receipt.revision == before.revision && output == expected,
            "写入器缺失、拒绝或异常保留已编码边界但不确认保存");
        Check(calls == (mode == 0 ? 0u : 1u) &&
            (mode == 0 ? received.empty() : mode == 1 ? received == expected
            : received == std::vector<u8>(expected.begin(), expected.begin() + 17)),
            "写入器实际接收量与单次调用次数准确");
        Check(world->ExportCheckpoint() == before, "写入器失败保护完整正式世界");
    }
    for (unsigned mode = 0; mode != 3; ++mode) {
        ShortWriteBuffer buffer(mode == 2);
        std::ostream stream(&buffer);
        if (mode != 0) stream.exceptions(std::ios::badbit | std::ios::failbit);
        std::vector<u8> output{4, 6, 8};
        const auto receipt = WorldPersistenceStore::SaveToStream(*world, stream, &output);
        Check(receipt.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED && receipt.encoded &&
            !receipt.persisted && output == expected && buffer.written == Text(expected).substr(0, 17) &&
            stream.rdbuf() == &buffer, "真实短写和输出流异常拒绝并保留已编码字节与调用者流");
        Check(world->ExportCheckpoint() == before, "短写和输出异常保护完整正式世界");
    }
    std::ostringstream retry;
    Check(WorldPersistenceStore::SaveToStream(*world, retry).Succeeded() && retry.str() == Text(expected),
        "写入失败后同一正式世界立即完整重试");
}
void FileStages() {
    auto world = Populated(); const auto before = world->ExportCheckpoint(); const auto expected = Encoded(before);
    const auto old_world = worldloom::tests::relations_checkpoint_schema3_golden::RebuildRuntime();
    const auto old_bytes = Encoded(old_world->ExportCheckpoint());
    const auto path = (kFiles / "stages.wlc").string();
    for (unsigned failure = 0; failure != 11; ++failure) {
        Write(path, old_bytes);
        std::vector<u8> output{8, 4, 2}; const auto old_output = output;
        std::string order;
        unsigned flushes = 0, replacements = 0, directories = 0, acquisitions = 0, releases = 0;
        const auto receipt = WorldPersistenceStore::SaveToFile(*world, path, &output,
            [&](const std::string& temporary, const std::string& destination) {
                ++replacements; order += 'X';
                Check(temporary == path + ".tmp" && destination == path && Read(temporary) == expected,
                    "替换阶段接收真实完整临时文件与原目标");
                if (failure == 2) return false;
                if (failure == 3) throw std::runtime_error("文件替换中断");
                return worldloom::core::AtomicReplaceFile(temporary, destination);
            },
            [&](std::string* diagnostic) {
                ++flushes; order += 'F';
                Check(Read(path + ".tmp") == expected && Read(path) == old_bytes,
                    "文件同步前旧目标保持且临时文件包含完整候选");
                if (failure == 0) return false;
                if (failure == 1) throw std::runtime_error("文件同步中断");
                return worldloom::core::SyncFileSync(path + ".tmp", diagnostic);
            },
            [&](const std::string& directory, std::string*) {
                ++directories; order += 'D';
                Check(directory == kFiles.string() && Read(path) == expected,
                    "目录同步发生在真实替换完成之后");
                if (failure == 4) return false;
                if (failure == 5) throw std::runtime_error("目录同步中断");
                return worldloom::core::SyncDirectory(directory);
            },
            [&](const std::string& lock, std::string*) {
                ++acquisitions; order += 'A';
                Check(lock == path + ".lock", "获取实际目标文件锁");
                if (failure == 6) return false;
                if (failure == 7) throw std::runtime_error("文件锁获取中断");
                return worldloom::core::AcquireExclusiveLock(lock);
            },
            [&](const std::string& lock, std::string*) {
                ++releases; order += 'L';
                Check(worldloom::core::ReleaseExclusiveLock(lock), "所有释放回调先关闭真实文件锁");
                if (failure == 8) return false;
                if (failure == 9) throw std::runtime_error("文件锁释放确认中断");
                return true;
            });
        const bool acquired = failure != 6 && failure != 7;
        const bool replaced = (failure >= 4 && failure <= 5) || failure >= 8;
        const auto code = failure == 10 ? ErrorCode::SUCCESS
            : failure == 6 || failure == 7 ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED
            : failure == 8 || failure == 9 ? ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED
            : failure == 2 || failure == 3 ? ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED
            : ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
        Check(receipt.error_code == code && receipt.lock_acquired == acquired &&
            receipt.lock_released == (acquired && failure != 8 && failure != 9),
            "各阶段拒绝或异常保留准确锁和错误回执");
        Check(receipt.encoded == acquired && receipt.persisted == (acquired && failure != 2 && failure != 3) &&
            receipt.synced_file == (acquired && failure >= 2) && receipt.synced_dir == (failure >= 8),
            "编码、写入确认、文件同步与目录同步分别记录实际阶段");
        Check(output == (acquired ? expected : old_output) && Read(path) == (replaced ? expected : old_bytes) &&
            !std::filesystem::exists(path + ".tmp"), "替换前保护旧目标，替换后保留新字节并清理临时文件");
        Check(acquisitions == 1 && releases == (acquired ? 1u : 0u) && flushes == (acquired ? 1u : 0u) &&
            replacements == (acquired && failure >= 2 ? 1u : 0u) && directories == (replaced ? 1u : 0u) &&
            order == (!acquired ? "A" : failure < 2 ? "AFL" : failure < 4 ? "AFXL" : "AFXDL"),
            "失败截断后续文件阶段且释放仅执行一次");
        Check(world->ExportCheckpoint() == before, "文件阶段失败保护源完整正式边界");
        const bool free = worldloom::core::AcquireExclusiveLock(path + ".lock");
        Check(free, "失败或成功后真实文件锁可立即重新取得");
        if (free) Check(worldloom::core::ReleaseExclusiveLock(path + ".lock"), "核验后释放真实文件锁");
    }
    for (unsigned failure = 0; failure != 3; ++failure) {
        for (bool throws : {false, true}) {
            Write(path, old_bytes); unsigned releases = 0;
            const auto receipt = WorldPersistenceStore::SaveToFile(*world, path, nullptr,
                [&](const std::string& temporary, const std::string& destination) {
                    return failure == 1 ? false : worldloom::core::AtomicReplaceFile(temporary, destination);
                },
                [&](std::string* diagnostic) {
                    return failure == 0 ? false : worldloom::core::SyncFileSync(path + ".tmp", diagnostic);
                },
                [&](const std::string& directory, std::string*) {
                    return failure == 2 ? false : worldloom::core::SyncDirectory(directory);
                }, {},
                [&](const std::string& lock, std::string*) -> bool {
                    ++releases;
                    Check(worldloom::core::ReleaseExclusiveLock(lock), "主体失败后关闭实际文件锁");
                    if (throws) throw std::runtime_error("文件锁释放确认中断");
                    return false;
                });
            Check(receipt.error_code == (failure == 1 ? ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED
                : ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED) && releases == 1 &&
                receipt.lock_acquired && !receipt.lock_released && Read(path) == (failure == 2 ? expected : old_bytes) &&
                !std::filesystem::exists(path + ".tmp"), "主体阶段错误优先于释放拒绝或异常并保持实际磁盘结果");
        }
    }
    Write(path, old_bytes);
    CheckpointPersistReceipt held_receipt; WorldPersistenceStore::LockScope held;
    held.lock_path = path + ".lock";
    Require(held.Acquire(&held_receipt), "独立所有者持有真实文件锁");
    std::vector<u8> output{8, 2, 6}; const auto old_output = output;
    const auto busy = WorldPersistenceStore::SaveToFile(*world, path, &output);
    Check(busy.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED &&
        !busy.lock_acquired && !busy.lock_released && !busy.encoded && output == old_output && Read(path) == old_bytes,
        "实际竞争锁拒绝保护旧文件和旧输出且不释放其他所有者");
    held.Release(&held_receipt);
    Require(held_receipt.lock_released, "竞争核验后原所有者释放真实锁");
    std::filesystem::create_directory(path + ".tmp");
    const auto blocker = path + ".tmp/held";
    Write(blocker, std::array<u8, 1>{7});
    const auto blocked = WorldPersistenceStore::SaveToFile(*world, path, &output);
    Check(blocked.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED && !blocked.encoded &&
        !blocked.persisted && blocked.lock_acquired && blocked.lock_released && output == old_output &&
        Read(path) == old_bytes && Read(blocker) == std::vector<u8>{7},
        "真实非空临时目录阻止准备，保留旧文件与输出并释放锁");
    std::filesystem::remove(blocker); std::filesystem::remove(path + ".tmp");
    const auto retry = WorldPersistenceStore::SaveToFile(*world, path, &output);
    Check(retry.Succeeded() && retry.synced_file && retry.synced_dir && retry.lock_acquired && retry.lock_released &&
        output == expected && Read(path) == expected && !std::filesystem::exists(path + ".tmp") &&
        world->ExportCheckpoint() == before, "文件失败清理后同一边界立即真实完整重试");
}

template<class Store>
void FilePathInputs() {
    if constexpr (requires(const std::string& path, const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output) { Store::CreateFromFile(path, installation, output); }) {
        const auto source = Populated();
        const auto checkpoint = source->ExportCheckpoint();
        const auto bytes = Encoded(checkpoint);
        const auto installation = Installation(checkpoint);
        const auto path = (kFiles / "path-input.wlc").string();
        Write(path, bytes);
        std::array<std::string, 4> paths{path + std::string(1, '\0') + "another-file",
            path + std::string(1, '\0'), std::string(1, '\0') + path, ""};
        for (const auto& invalid_path : paths) {
            auto owner = Populated(false);
            Require(owner->AdvanceTime(17) == ErrorCode::SUCCESS, "路径拒绝控制具有非空旧实例和独立未来");
            const auto* old_owner = owner.get();
            const auto old_boundary = owner->ExportCheckpoint();
            auto target = Empty(checkpoint);
            const auto target_before = target->ExportCheckpoint();
            std::string diagnostic;
            Check(Store::CreateFromFile(invalid_path, installation, &owner, &diagnostic) ==
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID && owner.get() == old_owner &&
                owner->ExportCheckpoint() == old_boundary,
                "文件工厂拒绝空路径及NUL截断并保持非空旧实例");
            Check(Store::RestoreFromFile(*target, invalid_path, &diagnostic) ==
                ErrorCode::ERR_WORLD_CHECKPOINT_INVALID && target->ExportCheckpoint() == target_before,
                "文件恢复拒绝非法路径，不能采用合法前缀文件");
            Check(Read(path) == bytes, "非法路径恢复不改变实际前缀文件字节");
            Check(Store::CreateFromFile(path, installation, &owner, &diagnostic) == ErrorCode::SUCCESS &&
                owner.get() != old_owner && owner->ExportCheckpoint() == checkpoint,
                "非法路径拒绝后立即以合法路径交付完整实例");
            Check(Store::RestoreFromFile(*target, path, &diagnostic) == ErrorCode::SUCCESS &&
                target->ExportCheckpoint() == checkpoint, "合法路径立即重试恢复完整关系边界");
        }
    } else {
        Check(false, "实际安装文件工厂必须提供");
    }
}
}
int main() {
    std::filesystem::create_directory(kFiles);
    Saving(); ExistingRestore(); NewFactories<WorldPersistenceStore>(); LiveHistory(); LegacyExisting();
    FailedWriters(); FileStages(); FilePathInputs<WorldPersistenceStore>();
    std::printf("world relations file checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
