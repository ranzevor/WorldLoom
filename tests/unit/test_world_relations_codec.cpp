// 完整关系字节：独立布局、真实多代来源与非空输出保护。
#include <worldloom/kernel/world_persistence.hpp>
#include "../support/checkpoint_schema2_compatibility.hpp"
#include "../support/relations_checkpoint_schema3_golden.hpp"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <tuple>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kRoot{811, 1};
unsigned checks = 0, failures = 0;
void Check(bool value, const char* reason) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL check=%u reason=%s\n", checks, reason); }
}
void Require(bool value, const char* reason) {
    Check(value, reason);
    if (!value) std::exit(1);
}
RelationOptions Options(bool with_type = true) {
    RelationOptions result;
    result.limits.source = {"codec-constraints", 1, 8191};
    if (with_type) {
        RelationTypeDefinition type;
        type.key = {100, 1}; type.meaning = "物件归属";
        type.source = {"codec-ownership", 1, 8192};
        type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}};
        type.attributes = {{31, {31, PropertyValueKind::TEXT, true, "移交说明", "字节"}}};
        result.types.emplace(type.key, type);
    }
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
    result.source = {"codec-rule", id, 8200 + id};
    result.evaluator = [id](const ActionSnapshot& view) {
        ActionEvaluation value;
        value.state = view.request.action_id == 0 && id != 31 ? ActionState::COMPLETED : view.request.requested_state;
        if (id == 11) value.relation_effects = {{RelationEffectKind::CREATE, {}, Spec(1, 2, view.time)}};
        if (id == 12) value.relation_effects = {{RelationEffectKind::CLOSE, {1}, {}},
            {RelationEffectKind::CREATE, {}, Spec(1, 3, view.time)}};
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
std::unique_ptr<WorldRuntime> Populated() {
    auto root = std::make_unique<WorldRuntime>(kRoot, 4, 0, 2, 3, Options());
    for (u64 id = 1; id <= 4; ++id) {
        Require(root->CreateEntity({id}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(std::string(240, 'e'))},
            {3, PropertyValue(-0.0)}, {4, PropertyValue(u64{18446744073709551615ull})},
            {5, PropertyValue(true)}}).Succeeded(), "正式创建字段实体");
    }
    for (auto id : {11ull, 12ull, 31ull})
        Require(root->RegisterRuleSet(id, Rule(id)) == ErrorCode::SUCCESS, "安装实际关系规则");
    Require(root->SubmitAction(Request(*root, 11, 111)).Succeeded(), "正式创建初始所有权");
    Require(root->AdvanceTime(5) == ErrorCode::SUCCESS, "推进正式移交时刻");
    Require(root->SubmitAction(Request(*root, 12, 112)).Succeeded(), "正式关闭旧关系并移交");
    const auto started = root->StartLongAction(Request(*root, 31, 131));
    Require(started.Succeeded(), "长行动正式预约和关系发布");
    std::unique_ptr<WorldRuntime> child;
    Require(root->CloneForBranch({811, 2}, &child) == ErrorCode::SUCCESS, "真实非空子分支");
    Require(child->AdvanceLongAction(started.action_id, ActionState::RUNNING, 6, 132).Succeeded(),
        "祖先行动在子分支推进");
    std::unique_ptr<WorldRuntime> grand;
    Require(child->CloneForBranch({811, 3}, &grand) == ErrorCode::SUCCESS, "真实孙分支");
    const auto checkpoint = grand->ExportCheckpoint();
    auto upgraded = std::make_unique<WorldRuntime>(checkpoint.address, 4, checkpoint.time, 3, 3, Options());
    for (auto id : {11ull, 12ull, 31ull})
        Require(upgraded->RegisterRuleSet(id, Rule(id)) == ErrorCode::SUCCESS, "目标安装保留旧活动规则");
    Require(upgraded->RestoreCheckpointWithMigration(checkpoint, [](const auto& source, auto* target, auto*) {
        WorldCheckpoint migrated(source); migrated.definition_version = 3;
        migrated.entities.at({2}).fields.at(2) = PropertyValue(std::string("升级字段"));
        target->Swap(migrated); return ErrorCode::SUCCESS;
    }) == ErrorCode::SUCCESS, "正式字段和安装版本迁移保留过去");
    Require(WorldRuntime::CheckCheckpoint(upgraded->ExportCheckpoint()) == ErrorCode::SUCCESS,
        "多代来源和活动边界本身有效");
    return upgraded;
}
void U(std::vector<u8>& output, u64 value, unsigned width = 8) {
    for (unsigned i = 0; i < width; ++i) output.push_back(static_cast<u8>(value >> (8 * i)));
}
void Text(std::vector<u8>& output, const std::string& value) {
    U(output, value.size()); output.insert(output.end(), value.begin(), value.end());
}
u64 Hash(std::span<const u8> bytes) {
    u64 result = 14695981039346656037ull;
    for (auto byte : bytes) { result ^= byte; result *= 1099511628211ull; }
    return result;
}
std::vector<u8> EmptyGolden() {
    std::vector<u8> payload;
    U(payload, 2, 1);
    U(payload, 811); U(payload, 1); U(payload, 4, 4);
    U(payload, 2); U(payload, 3); U(payload, 0); U(payload, static_cast<u64>(-7));
    U(payload, 1); U(payload, 1); U(payload, 1);
    for (unsigned i = 0; i < 10; ++i) U(payload, 0);
    U(payload, 1, 1); U(payload, 1, 4);
    Text(payload, "codec-constraints"); U(payload, 1); U(payload, 8191);
    for (auto limit : {64u, 16u, 256u, 16u, 64u, 64u}) U(payload, limit, 4);
    U(payload, 0); U(payload, 1); U(payload, 0);
    U(payload, 1, 1); U(payload, 1, 4); U(payload, 811); U(payload, 1); U(payload, 0);
    std::vector<u8> result;
    U(result, kWorldCheckpointMagic, 4); U(result, 3, 4); U(result, payload.size()); U(result, Hash(payload));
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}
void Golden() {
    WorldRuntime root(kRoot, 4, -7, 2, 3, Options(false));
    const auto before = root.ExportCheckpoint();
    const auto golden = EmptyGolden();
    std::vector<u8> encoded{5, 7, 9};
    const auto code = WorldCheckpointCodec::Encode(before, &encoded);
    Check(code == ErrorCode::SUCCESS, "schema3空根编码成功控制");
    if (code != ErrorCode::SUCCESS) return;
    Check(encoded == golden, "空根固定布局与独立字节参考逐字节一致");
    WorldCheckpoint decoded;
    Check(WorldCheckpointCodec::Decode(golden, &decoded) == ErrorCode::SUCCESS && decoded == before,
        "独立固定布局恢复全部默认和负时刻");
    Check(root.ExportCheckpoint() == before, "codec不采用世界");
}
void NonemptyGolden() {
    namespace reference = worldloom::tests::relations_checkpoint_schema3_golden;
    auto runtime = reference::RebuildRuntime();
    const auto source = runtime->ExportCheckpoint();
    const auto expected = reference::ExpectedCheckpoint();
    Require(source == expected, "独立手工完整值等于正式保管关系边界");
    const std::vector<u8> golden(reference::ownership_created.begin(), reference::ownership_created.end());
    std::vector<u8> encoded{2, 4, 6};
    Require(WorldCheckpointCodec::Encode(source, &encoded) == ErrorCode::SUCCESS,
        "非空独立样本真实编码成功");
    Check(encoded == golden, "正式编码与独立2700字节逐字节相等");
    auto decoded = WorldRuntime(kRoot, 4, -2, 2, 3).ExportCheckpoint();
    Require(WorldCheckpointCodec::Decode(golden, &decoded) == ErrorCode::SUCCESS,
        "独立非空字节真实解码成功");
    Check(decoded == expected && runtime->ExportCheckpoint() == source,
        "解码完整值与手工预期相等且源世界保持");
    std::vector<u8> again;
    Check(WorldCheckpointCodec::Encode(decoded, &again) == ErrorCode::SUCCESS && again == golden,
        "独立非空样本重编码保持原字节");
}
void FullRoundtrip() {
    auto world = Populated();
    const auto before = world->ExportCheckpoint();
    Require(before.branch.Get()->forks.size() == 2 && !before.active_actions.empty() &&
        before.relations.Get()->facts.size() == 3 && before.relations.Get()->facts.at({1}).closed.has_value(),
        "输入包含真实祖先、预约和关闭历史");
    Require(before.events.at(4).relation_effect_count != 0 &&
        before.definition_version > before.events.back().origin.definition_version,
        "非零事件关系效果与真实历史版本不能由当前版本替代");
    std::vector<u8> bytes{1, 3, 5};
    const auto code = WorldCheckpointCodec::Encode(before, &bytes);
    Check(code == ErrorCode::SUCCESS, "完整schema3非空编码成功控制");
    if (code != ErrorCode::SUCCESS) return;
    WorldCheckpoint decoded = WorldRuntime(kRoot, 4, 0, 2, 3).ExportCheckpoint();
    Check(WorldCheckpointCodec::Decode(bytes, &decoded) == ErrorCode::SUCCESS && decoded == before,
        "所有关系、事件、阶段、缓存、活动及来源完整往返");
    std::vector<u8> again;
    Check(WorldCheckpointCodec::Encode(decoded, &again) == ErrorCode::SUCCESS && again == bytes,
        "完整字节重编码确定一致");
    WorldRuntimeInstallation installation;
    installation.address = before.address; installation.profile = before.profile;
    installation.time_domain = before.time_domain; installation.definition_version = before.definition_version;
    installation.time_domain_version = before.time_domain_version; installation.relations = Options();
    for (auto id : {11ull, 12ull, 31ull}) installation.rules.emplace(id, Rule(id));
    std::unique_ptr<WorldRuntime> recovered;
    Check(WorldRuntime::CreateFromCheckpoint(decoded, installation, &recovered) == ErrorCode::SUCCESS &&
        recovered && recovered->ExportCheckpoint() == before, "实际规则安装工厂恢复完整解码边界");
    Require(recovered != nullptr, "实际恢复成功后保留非空旧所有者");
    const auto old_owner = recovered.get(); const auto old_boundary = recovered->ExportCheckpoint();
    auto missing_rule = installation; missing_rule.rules.erase(31);
    Check(WorldRuntime::CreateFromCheckpoint(decoded, missing_rule, &recovered) != ErrorCode::SUCCESS &&
        recovered.get() == old_owner && recovered->ExportCheckpoint() == old_boundary,
        "解码不替代实际活动规则安装，缺失规则拒绝并保持旧所有者");
    auto different_rule = installation; different_rule.rules.at(31).source.content_fingerprint += 1;
    Check(WorldRuntime::CreateFromCheckpoint(decoded, different_rule, &recovered) != ErrorCode::SUCCESS &&
        recovered.get() == old_owner && recovered->ExportCheckpoint() == old_boundary,
        "活动实现来源不同拒绝并保持旧所有者");
    Check(WorldRuntime::CreateFromCheckpoint(decoded, installation, &recovered) == ErrorCode::SUCCESS &&
        recovered && recovered->ExportCheckpoint() == before, "实际安装纠正后完整解码边界立即恢复");
    Check(world->ExportCheckpoint() == before, "往返与新实例恢复不改变源世界");
}
void ZeroFieldAndRawText() {
    WorldRuntime world(kRoot, 4, 0, 2, 3, Options(false));
    Require(world.CreateEntity({1}, {{0, PropertyValue(i64{17})},
        {std::numeric_limits<u32>::max(), PropertyValue(std::string("\xFF\0", 2))}}).Succeeded(),
        "正式入口允许零字段及按原字节保存文本");
    const auto before = world.ExportCheckpoint();
    Require(WorldRuntime::CheckCheckpoint(before) == ErrorCode::SUCCESS,
        "零字段源满足完整世界契约");
    std::vector<u8> bytes;
    Require(WorldCheckpointCodec::Encode(before, &bytes) == ErrorCode::SUCCESS,
        "合法零字段源可以编码");
    WorldCheckpoint output = WorldRuntime(kRoot, 4, -2, 2, 3).ExportCheckpoint();
    const auto old_output = output;
    const auto code = WorldCheckpointCodec::Decode(bytes, &output);
    Check(code == ErrorCode::SUCCESS && output == before,
        "零字段和最大字段原始文本完整往返，首键零不能当排序哨兵");
    Check(code == ErrorCode::SUCCESS || output == old_output, "任何解码失败仍保护非空旧输出");
    Check(world.ExportCheckpoint() == before, "零字段和文本回归保护源世界");
}
WorldCheckpoint OldOutput() {
    WorldRuntime world(kRoot, 4, -2, 2, 3);
    Require(world.CreateEntity({41}, {{0, PropertyValue(i64{999})},
        {1, PropertyValue(std::string(211, 's'))}}).Succeeded(), "旧输出包含真实实体、字段与历史");
    return world.ExportCheckpoint();
}
void LegacyBytes() {
    for (const auto& sample : worldloom::tests::checkpoint_schema2_compatibility::samples) {
        WorldCheckpoint decoded = OldOutput();
        Require(WorldCheckpointCodec::Decode(sample.bytes, &decoded) == ErrorCode::SUCCESS,
            "四份原schema2真实字节各自解码");
        Check(WorldRuntime::CheckCheckpoint(decoded) == ErrorCode::SUCCESS,
            "原schema2完整历史仍有效");
        std::vector<u8> encoded{9, 7, 5};
        Check(WorldCheckpointCodec::Encode(decoded, &encoded) == ErrorCode::SUCCESS &&
            encoded == std::vector<u8>(sample.bytes.begin(), sample.bytes.end()), "旧字节重新编码完全一致");
        WorldRuntime restored(decoded.address, decoded.time_domain, decoded.time,
            decoded.definition_version, decoded.time_domain_version);
        Check(restored.RestoreCheckpoint(decoded) == ErrorCode::SUCCESS && restored.ExportCheckpoint() == decoded,
            "旧标量实例恢复保留完整边界");
    }
}
void Patch(std::vector<u8>& bytes, std::size_t offset, u64 value, unsigned width = 8) {
    Require(offset <= bytes.size() && width <= bytes.size() - offset, "损坏点在真实固定布局内");
    for (unsigned i = 0; i < width; ++i) bytes[offset + i] = static_cast<u8>(value >> (8 * i));
}
void RepairHeader(std::vector<u8>& bytes) {
    Patch(bytes, 8, bytes.size() - kWorldCheckpointHeaderBytes);
    Patch(bytes, 16, Hash(std::span<const u8>(bytes).subspan(kWorldCheckpointHeaderBytes)));
}
void CheckBadBytes(const std::vector<u8>& bytes) {
    auto output = OldOutput(); const auto old_output = output; const auto input = bytes;
    Check(WorldCheckpointCodec::Decode(bytes, &output) != ErrorCode::SUCCESS,
        "非法完整字节不能交付检查点");
    Check(output == old_output && bytes == input, "失败保护非空旧输出与原输入字节");
}
void BadEmptyBytes() {
    const auto golden = EmptyGolden();
    for (const auto& [offset, value, width] : std::initializer_list<std::tuple<std::size_t, u64, unsigned>>{
        {24, 1, 1}, {24, 255, 1}, {101, 1'000'000, 8}, {141, 1, 8},
        {149, 1, 8}, {157, 1, 8}, {165, 1, 8}, {173, 1, 8}, {181, 0, 1},
        {181, 2, 1}, {275, 0, 1}, {275, 2, 1}, {276, 255, 4}, {296, 65, 8}}) {
        auto invalid = golden; Patch(invalid, offset, value, width); RepairHeader(invalid);
        CheckBadBytes(invalid);
    }
    auto trailing = golden; trailing.push_back(0); RepairHeader(trailing); CheckBadBytes(trailing);
    auto bad_schema = golden; Patch(bad_schema, 4, 4, 4); CheckBadBytes(bad_schema);
    auto bad_checksum = golden; bad_checksum[16] ^= 1; CheckBadBytes(bad_checksum);
    for (std::size_t length = 0; length < golden.size(); ++length) {
        auto truncated = std::vector<u8>(golden.begin(), golden.begin() + static_cast<std::ptrdiff_t>(length));
        CheckBadBytes(truncated);
    }
}
void BadNonemptyBytes() {
    namespace reference = worldloom::tests::relations_checkpoint_schema3_golden;
    const std::vector<u8> golden(reference::ownership_created.begin(), reference::ownership_created.end());
    // 偏移来自独立固定样本布局；重算FNV后检查结构和完整语义。
    for (const auto& [offset, value, width] : std::initializer_list<std::tuple<std::size_t, u64, unsigned>>{
        {1021, 1, 8}, {1021, 3, 8}, {1029, 2, 8}, {1122, 1, 8}, {1122, 99, 8},
        {1215, 0, 8}, {1215, 2, 8}, {1223, 2, 8}, {1405, 0, 8}, {1405, 2, 8}, {1413, 2, 8},
        {1595, 1, 8}, {1603, 0, 8}, {1603, 2, 8}, {1611, 102, 8},
        {1793, 2, 8}, {1793, 4, 8}, {1801, 2, 8}, {1906, 1, 8}, {2011, 4, 8},
        {1077, 255, 1}, {1106, 0, 8}, {1258, 0, 8}, {1286, 255, 1}, {1303, 255, 1},
        {1316, 2, 4}, {1476, 255, 1}, {1493, 255, 1}, {1674, 255, 1}, {1691, 255, 1},
        {2027, 0, 4}, {2116, 0, 1}, {2116, 2, 1}, {2117, 0, 4}, {2158, 0, 4},
        {2258, 2, 1}, {2297, 2, 1}, {2331, 2, 1}, {2344, 255, 1}, {2466, 255, 1},
        {2621, 2, 1}, {2670, 2, 1}, {2672, 2, 4}, {2692, 65, 8},
        {117, 1'000'000, 8}, {449, 1'000'000, 8}, {1278, 1'000'000, 8},
        {1295, 1'000'000, 8}, {2259, 1'000'000, 8}, {2414, 1'000'000, 8}, {2454, 1'000'000, 8}}) {
        auto invalid = golden; Patch(invalid, offset, value, width); RepairHeader(invalid);
        CheckBadBytes(invalid);
    }
    auto reordered = golden;
    std::swap_ranges(reordered.begin() + 1029, reordered.begin() + 1122, reordered.begin() + 1122);
    RepairHeader(reordered); CheckBadBytes(reordered);
    auto missing = golden;
    missing.erase(missing.begin() + 1029, missing.begin() + 1122);
    Patch(missing, 1021, 1); RepairHeader(missing); CheckBadBytes(missing);
    auto duplicate = golden;
    duplicate.insert(duplicate.begin() + 1029, golden.begin() + 1029, golden.begin() + 1122);
    Patch(duplicate, 1021, 3); RepairHeader(duplicate); CheckBadBytes(duplicate);
    auto coordinated_request = golden;
    Patch(coordinated_request, 402, 255, 1); Patch(coordinated_request, 747, 255, 1);
    RepairHeader(coordinated_request); CheckBadBytes(coordinated_request);
    auto proposed_publication = golden;
    Patch(proposed_publication, 403, 1, 1); Patch(proposed_publication, 457, 1, 1);
    Patch(proposed_publication, 776, 1, 1);
    RepairHeader(proposed_publication); CheckBadBytes(proposed_publication);
    for (std::size_t length = 24; length < golden.size(); ++length) {
        std::vector<u8> truncated(golden.begin(), golden.begin() + static_cast<std::ptrdiff_t>(length));
        RepairHeader(truncated); CheckBadBytes(truncated);
    }
}
template<class Mutator>
void CheckBadSource(const WorldCheckpoint& valid, Mutator mutate) {
    WorldCheckpoint candidate(valid); mutate(candidate); const auto before = candidate;
    std::vector<u8> output{2, 4, 6, 8}; const auto old_output = output;
    Check(WorldRuntime::CheckCheckpoint(candidate) != ErrorCode::SUCCESS,
        "非法源不能通过公共完整检查");
    Check(WorldCheckpointCodec::Encode(candidate, &output) != ErrorCode::SUCCESS,
        "非法源不能被编码规范化成合法检查点");
    Check(candidate == before && output == old_output, "拒绝编码保护原声明与非空旧输出");
}
void BadSources() {
    const auto valid = worldloom::tests::relations_checkpoint_schema3_golden::ExpectedCheckpoint();
    CheckBadSource(valid, [](auto& c) { c.entities.at({1}).identity = {2}; });
    CheckBadSource(valid, [](auto& c) { c.entities.at({1}).born.entity = {2}; });
    CheckBadSource(valid, [](auto& c) { c.entities.at({1}).born.definition_version = 0; });
    CheckBadSource(valid, [](auto& c) { c.entities.at({1}).fields.at(1) = PropertyValue(std::numeric_limits<f64>::infinity()); });
    CheckBadSource(valid, [](auto& c) { c.actions.at(1).action_id = 2; });
    CheckBadSource(valid, [](auto& c) { c.actions.at(1).rule_source.content_fingerprint = 0; });
    CheckBadSource(valid, [](auto& c) { c.actions.at(1).phases.at(0).origin.revision = 2; });
    CheckBadSource(valid, [](auto& c) {
        c.actions.at(1).request.requested_state = static_cast<ActionState>(255);
        c.receipts.at(101).request.requested_state = static_cast<ActionState>(255);
    });
    CheckBadSource(valid, [](auto& c) {
        c.actions.at(1).state = ActionState::PROPOSED;
        c.actions.at(1).phases.at(0).state = ActionState::PROPOSED;
        c.receipts.at(101).receipt.state = ActionState::PROPOSED;
    });
    CheckBadSource(valid, [](auto& c) { c.relations.Get()->options.types.at({100, 1}).key = {101, 1}; });
    CheckBadSource(valid, [](auto& c) { c.relations.Get()->options.types.at({100, 1}).attributes.at(31).attribute_id = 32; });
    CheckBadSource(valid, [](auto& c) { c.relations.Get()->options.limits.max_facts = 0; });
    CheckBadSource(valid, [](auto& c) { c.relations.Get()->facts.at({1}).spec.endpoints.at(0).entity = {99}; });
    CheckBadSource(valid, [](auto& c) { c.relations.Get()->facts.at({1}).created.rule_id = 99; });
    CheckBadSource(valid, [](auto& c) { c.branch.Get()->root_address = {999, 1}; });
}
void CapacityBoundaries() {
    auto source = worldloom::tests::relations_checkpoint_schema3_golden::ExpectedCheckpoint();
    const auto size = static_cast<std::size_t>(kWorldCheckpointMaxStringBytes);
    source.entities.at({1}).fields.emplace(2, PropertyValue(std::string(size + 1, 's')));
    Require(WorldRuntime::CheckCheckpoint(source) == ErrorCode::SUCCESS,
        "超过文件文本额度的完整内存源仍合法");
    std::vector<u8> output{2, 4, 6}; const auto old_output = output;
    std::string error;
    Check(WorldCheckpointCodec::Encode(source, &output, &error) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        error == "检查点字段或集合无法编码" && output == old_output,
        "真实16MiB加一文本在写入前拒绝且旧字节保持");
    Check(std::get<std::string>(source.entities.at({1}).fields.at(2).StorageValue()) == std::string(size + 1, 's'),
        "文本额度拒绝保留全部源字节");
    source.entities.at({1}).fields.erase(2);
    // 每项均满足字符串额度，合计文本正好256MiB；字段和完整来源使载荷超过总额度。
    for (u32 field = 2; field != 18; ++field)
        source.entities.at({1}).fields.emplace(field, PropertyValue(std::string(size, 'b')));
    Require(WorldRuntime::CheckCheckpoint(source) == ErrorCode::SUCCESS,
        "总额度样本所有字段均合法且每文本恰为16MiB");
    error.clear();
    Check(WorldCheckpointCodec::Encode(source, &output, &error) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        error == "检查点字段或集合无法编码" && output == old_output,
        "真实256MiB文本加结构在载荷准备过程中拒绝而非交付超额字节");
    for (u32 field = 2; field != 18; ++field)
        Check(std::get<std::string>(source.entities.at({1}).fields.at(field).StorageValue()) == std::string(size, 'b'),
            "总额度拒绝保留各源文本完整值");
    source.entities.at({1}).fields.clear();
    source.entities.at({1}).fields.emplace(1, PropertyValue(i64{9}));
    Check(WorldCheckpointCodec::Encode(source, &output) == ErrorCode::SUCCESS,
        "容量拒绝后合法非空源立即编码成功");
}
void EmptyAncestors() {
    auto world = std::make_unique<WorldRuntime>(kRoot, 4, -7, 2, 3, Options(false));
    for (u64 i = 1; i <= kMaxBranchAncestorForks; ++i) {
        std::unique_ptr<WorldRuntime> child;
        Require(world->CloneForBranch({811, i + 1}, &child) == ErrorCode::SUCCESS,
            "零事件分支通过封闭真实边界增加祖先");
        world.swap(child);
        const auto before = world->ExportCheckpoint(); std::vector<u8> bytes;
        Require(before.events.empty() && before.branch.Get()->forks.size() == i &&
            before.branch.Get()->forks.back().anchor.IsAbsent(), "空祖先锚为合法完整absent");
        Check(WorldCheckpointCodec::Encode(before, &bytes) == ErrorCode::SUCCESS,
            "1到64条空祖先链均可编码");
        auto decoded = OldOutput();
        Check(WorldCheckpointCodec::Decode(bytes, &decoded) == ErrorCode::SUCCESS && decoded == before,
            "所有空前缀与负初始时刻完整往返");
    }
    auto output = OldOutput(); const auto old_output = output; const auto before = world->ExportCheckpoint();
    Check(world->ExportCheckpointForBranch({811, 66}, &output) != ErrorCode::SUCCESS &&
        output == old_output && world->ExportCheckpoint() == before, "真实第65条祖先边拒绝并保护源与旧输出");
}
void CancelledHistory() {
    auto world = Populated();
    const auto action = world->ExportCheckpoint().active_actions.begin()->first;
    Require(world->AdvanceLongAction(action, ActionState::CANCELLED, 7, 133).Succeeded(),
        "正式取消关闭尚未开始的关系并退款");
    const auto before = world->ExportCheckpoint();
    Require(before.active_actions.empty() && before.relations.Get()->facts.at({3}).IsCancelled() &&
        before.entities.at({2}).fields.at(1) == PropertyValue(i64{10}), "取消事实保留且预约只释放一次");
    std::vector<u8> bytes;
    Require(WorldCheckpointCodec::Encode(before, &bytes) == ErrorCode::SUCCESS, "完整取消历史可以编码");
    auto decoded = OldOutput();
    Check(WorldCheckpointCodec::Decode(bytes, &decoded) == ErrorCode::SUCCESS && decoded == before,
        "取消、历史阶段与多版本来源完整往返");
}
}
int main() {
    Golden(); NonemptyGolden(); FullRoundtrip(); ZeroFieldAndRawText();
    LegacyBytes(); BadEmptyBytes(); BadNonemptyBytes(); BadSources(); CapacityBoundaries();
    EmptyAncestors(); CancelledHistory();
    std::printf("world relations codec checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
