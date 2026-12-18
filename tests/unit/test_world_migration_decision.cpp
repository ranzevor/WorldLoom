#include <worldloom/kernel/world_migration_decision.hpp>
#include "../support/independent_sha256.hpp"
#include "../support/world_migration_fixtures.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::migration;
unsigned checks = 0, failures = 0;
void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL check=%u reason=%s\n", checks, reason); }
}
void Require(bool ok, const char* reason) { Check(ok, reason); if (!ok) std::exit(2); }
std::vector<u8> Hex(const char* text) {
    const auto digit = [](char value) -> u8 { return static_cast<u8>(value <= '9' ? value - '0' : value - 'a' + 10); };
    std::vector<u8> bytes;
    for (std::size_t i = 0; text[i] != 0; i += 2) bytes.push_back(static_cast<u8>(digit(text[i]) * 16 + digit(text[i + 1])));
    return bytes;
}
void Set(std::vector<u8>& bytes, std::size_t offset, u64 value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) bytes.at(offset + i) = static_cast<u8>(value >> (8 * i));
}
void Checksum(std::vector<u8>& bytes) {
    u64 checksum = 14695981039346656037ull;
    for (std::size_t i = 24; i < bytes.size(); ++i) { checksum ^= bytes[i]; checksum *= 1099511628211ull; }
    Set(bytes, 16, checksum, 8);
}
WorldMigrationDecisionDocument GoldenDocument() {
    WorldMigrationDecisionDocument document;
    document.key = fixture::Key("decision-golden"); document.version = 1;
    document.plan_key = fixture::Key("plan-golden"); document.plan_version = 2;
    for (u8 i = 0; i < 32; ++i) document.plan_scope_sha256.bytes[i] = i;
    document.source_context = {3, WorldRuntimeProfile::RELATIONS, {995, 1}, 7, 2, 3, 5, -17};
    document.target_context = {3, WorldRuntimeProfile::RELATIONS, {995, 1}, 7, 3, 3, 5, -17};
    document.item.key = fixture::Key("meaning-item");
    document.item.subject = WorldMigrationFieldSelector{{{995, 1}, 1}, 0};
    document.item.reason_kind = WorldMigrationManualReason::MEANING_UNRESOLVED;
    document.item.reason = "字段含义"; document.item.responsible_role = fixture::Key("author-role");
    document.outcome = WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN;
    document.conditions = {WorldMigrationDecisionSourceField{{{{995, 1}, 1}, 0}, PropertyValue(true)},
        WorldMigrationDecisionSourceField{{{{995, 1}, 1}, 1}, PropertyValue(i64{1000})},
        WorldMigrationDecisionPreservedBoundary{}};
    return document;
}
void Wire() {
    // 独立整数打包、UTF-8及hashlib样本；未使用受测Codec生成预期字节。
    const auto raw = Hex(
        "574d443101000000ef010000000000003449871f61c1a2ea01000000010000001100000000000000"
        "6d6967726174696f6e2d666978747572650f000000000000006465636973696f6e2d676f6c64656e01"
        "000000000000000100000011000000000000006d6967726174696f6e2d666978747572650b00000000"
        "000000706c616e2d676f6c64656e0200000000000000000102030405060708090a0b0c0d0e0f101112"
        "131415161718191a1b1c1d1e1f0300000002e303000000000000010000000000000007000000020000"
        "000000000003000000000000000500000000000000efffffffffffffff0300000002e30300000000"
        "0000010000000000000007000000030000000000000003000000000000000500000000000000efff"
        "ffffffffffff0100000011000000000000006d6967726174696f6e2d666978747572650c0000000000"
        "00006d65616e696e672d6974656d02e303000000000000010000000000000001000000000000000000"
        "0000010c00000000000000e5ad97e6aeb5e590abe4b9890100000011000000000000006d6967726174"
        "696f6e2d666978747572650b00000000000000617574686f722d726f6c650001030000000000000001"
        "e303000000000000010000000000000001000000000000000000000001010101e30300000000000001"
        "000000000000000100000000000000010000000102e80300000000000002");
    Require(raw.size() == 519, "独立决定样本完整519字节");
    const auto actual_digest = SHA256::Hash(raw);
    Check(actual_digest == worldloom::tests::IndependentSHA256(raw), "决定样本摘要与独立运行时实现一致");
    const auto expected = GoldenDocument();
    WorldMigrationDecision decoded;
    Require(WorldMigrationDecisionCodec::Decode(raw, &decoded) == ErrorCode::SUCCESS, "独立决定原字节解码");
    Check(*decoded.Describe() == expected, "决定全部字段与独立事实相等");
    std::vector<u8> encoded{1, 2, 3};
    Require(WorldMigrationDecisionCodec::Encode(expected, &encoded) == ErrorCode::SUCCESS, "决定规范编码");
    Check(encoded == raw, "决定规范原字节精确相等");
    for (std::size_t i = 0; i < raw.size(); ++i) {
        Check(WorldMigrationDecisionCodec::Decode(std::span<const u8>(raw).first(i), &decoded) != ErrorCode::SUCCESS,
            "每个决定截断位置拒绝");
        Check(decoded.HasValue() && *decoded.Describe() == expected, "截断保护完整非空旧决定");
    }
    const auto invalid = [&](std::size_t offset, u64 value, unsigned width, ErrorCode error = ErrorCode::ERR_WORLD_MIGRATION_INVALID) {
        auto bad = raw; Set(bad, offset, value, width); Checksum(bad);
        Check(WorldMigrationDecisionCodec::Decode(bad, &decoded) == error, "独立重算FNV的决定损坏拒绝");
        Check(*decoded.Describe() == expected, "损坏保护完整旧决定");
    };
    invalid(0, 0, 4); invalid(4, 2, 4, ErrorCode::ERR_WORLD_MIGRATION_VERSION);
    invalid(24, 2, 4, ErrorCode::ERR_WORLD_MIGRATION_VERSION);
    invalid(339, 5, 1); invalid(368, 5, 1); invalid(437, 2, 1);
    invalid(438, 3, 1); invalid(447, 3, 1); invalid(476, 2, 1); invalid(478, 2, 1);
    invalid(439, std::numeric_limits<u64>::max(), 8, ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED);
    auto tail = raw; tail.push_back(0);
    Check(WorldMigrationDecisionCodec::Decode(tail, &decoded) == ErrorCode::ERR_WORLD_MIGRATION_INVALID &&
        *decoded.Describe() == expected, "多余决定尾部拒绝且保护旧值");
    auto options = WorldMigrationCodecOptions{};
    options.max_payload_bytes = raw.size() - 24;
    options.max_total_entries = 4;
    Check(WorldMigrationDecisionCodec::Encode(expected, &encoded, nullptr, options) == ErrorCode::SUCCESS && encoded == raw,
        "决定精确字节与条目额度成功");
    Check(WorldMigrationDecisionCodec::Decode(raw, &decoded, nullptr, options) == ErrorCode::SUCCESS,
        "决定解码精确额度成功");
    --options.max_payload_bytes;
    Check(WorldMigrationDecisionCodec::Encode(expected, &encoded, nullptr, options) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED &&
        encoded == raw, "决定少一字节额度保护旧字节");
    Check(WorldMigrationDecisionCodec::Decode(raw, &decoded, nullptr, options) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED &&
        *decoded.Describe() == expected, "决定解码少一字节保护旧值");
    options = {}; options.max_total_entries = 3;
    Check(WorldMigrationDecisionCodec::Encode(expected, &encoded, nullptr, options) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "完整item计入决定聚合额度");
    Check(WorldMigrationDecisionCodec::Decode(raw, &decoded, nullptr, options) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "条件reserve前扣除item额度");
    options = {}; options.max_description_bytes = expected.item.reason.size() - 1;
    Check(WorldMigrationDecisionCodec::Encode(expected, &encoded, nullptr, options) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "决定说明精确计字节");
    Check(WorldMigrationDecisionCodec::Decode(raw, &decoded, nullptr, options) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "决定说明读取先核额度");
    options = {}; options.max_payload_bytes = 0;
    Check(WorldMigrationDecisionCodec::Decode(raw, &decoded, nullptr, options) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "零决定额度拒绝");
    Require(WorldMigrationDecisionCodec::Decode(raw, &decoded) == ErrorCode::SUCCESS, "拒绝后相同原字节可重试");
}
void Shape() {
    const auto original = GoldenDocument();
    const auto invalid = [&](const std::function<void(WorldMigrationDecisionDocument&)>& change,
        ErrorCode error = ErrorCode::ERR_WORLD_MIGRATION_INVALID) {
        WorldMigrationDecisionDocument bad(original); change(bad);
        std::vector<u8> bytes{4, 3, 2, 1}; const auto saved = bytes;
        Check(WorldMigrationDecisionCodec::CheckDocument(bad) == error, "决定结构拒绝无效输入");
        Check(WorldMigrationDecisionCodec::Encode(bad, &bytes) == error && bytes == saved, "决定结构拒绝保护完整旧字节");
        Check(original == GoldenDocument(), "决定结构拒绝保护输入");
    };
    invalid([](auto& d) { d.schema_version = 2; }, ErrorCode::ERR_WORLD_MIGRATION_VERSION);
    invalid([](auto& d) { d.version = 0; }); invalid([](auto& d) { d.plan_version = 0; });
    invalid([](auto& d) { d.key.name = ".."; }); invalid([](auto& d) { d.item.responsible_role.name = "角色"; });
    invalid([](auto& d) { d.item.reason.clear(); }); invalid([](auto& d) { d.item.reason = std::string("a\0b", 3); });
    invalid([](auto& d) { d.item.reason = std::string(1, static_cast<char>(0xff)); });
    invalid([](auto& d) { d.item.decision = fixture::Ref("cycle"); });
    invalid([](auto& d) { std::get<WorldMigrationFieldSelector>(d.item.subject).entity.value = 0; });
    invalid([](auto& d) { d.target_context.revision += 1; });
    invalid([](auto& d) { d.target_context.definition_version = 1; });
    invalid([](auto& d) { d.conditions.push_back(WorldMigrationDecisionPreservedBoundary{}); });
    invalid([](auto& d) { std::swap(d.conditions[0], d.conditions[1]); });
    invalid([](auto& d) { std::get<0>(d.conditions[0]).expected = PropertyValue(); });
    invalid([](auto& d) { std::get<0>(d.conditions[0]).expected = PropertyValue(std::numeric_limits<f64>::infinity()); });
    auto text = original;
    std::get<0>(text.conditions[0]).expected = PropertyValue(std::string("\0\xff", 2));
    Check(WorldMigrationDecisionCodec::CheckDocument(text) == ErrorCode::SUCCESS, "条件TEXT不套说明UTF-8或NUL限制");
    auto rejected = original; rejected.outcome = WorldMigrationDecisionOutcome::REJECT_FIXED_PLAN;
    Check(WorldMigrationDecisionCodec::CheckDocument(rejected) == ErrorCode::SUCCESS, "明确拒绝仍是有效决定文档");
    for (unsigned kind = 0; kind < 4; ++kind) {
        auto document = original;
        switch (kind) {
            case 0: document.item.subject = IssuedEntityIdentity{{995, 1}, 1}; break;
            case 1: document.item.subject = WorldMigrationFieldSelector{{{995, 1}, 1}, 0}; break;
            case 2: document.item.subject = IssuedActionIdentity{{995, 1}, 7}; break;
            case 3: document.item.subject = WorldMigrationRuleSelector{11, fixture::RuleSource(1)}; break;
        }
        document.source_context.revision = document.target_context.revision = 0;
        std::vector<u8> bytes; WorldMigrationDecision decoded;
        Require(WorldMigrationDecisionCodec::Encode(document, &bytes) == ErrorCode::SUCCESS &&
            WorldMigrationDecisionCodec::Decode(bytes, &decoded) == ErrorCode::SUCCESS,
            "四类决定subject独立编码解码");
        Check(*decoded.Describe() == document, "完整subject及修订0负时刻逐字段保持");
    }
    auto one_entry = rejected; one_entry.conditions.clear();
    auto one_options = WorldMigrationCodecOptions{}; one_options.max_total_entries = 1;
    std::vector<u8> one_bytes; WorldMigrationDecision one_decoded;
    Check(WorldMigrationDecisionCodec::Encode(one_entry, &one_bytes, nullptr, one_options) == ErrorCode::SUCCESS &&
        WorldMigrationDecisionCodec::Decode(one_bytes, &one_decoded, nullptr, one_options) == ErrorCode::SUCCESS &&
        *one_decoded.Describe() == one_entry, "固定完整item在单条额度内正确处理空条件");
    Check(WorldMigrationDecisionCodec::Encode(original, nullptr) == ErrorCode::ERR_WORLD_MIGRATION_INVALID &&
        WorldMigrationDecisionCodec::Decode(one_bytes, nullptr) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "决定空输出提前拒绝");
}
WorldMigrationDecisionDocument Decision(const WorldMigrationPlanDocument& plan, const WorldMigrationManualItem& item,
    const char* name, const WorldMigrationDecisionSourceField& condition) {
    WorldMigrationDecisionDocument document;
    document.key = fixture::Key(name); document.version = 1;
    document.plan_key = plan.key; document.plan_version = plan.version;
    Require(WorldMigrationDecisionCodec::ComputePlanScope(plan, &document.plan_scope_sha256) == ErrorCode::SUCCESS,
        "真实计划决定范围计算成功");
    document.source_context = plan.source_context; document.target_context = plan.target_context;
    document.item = item; document.item.decision.reset(); document.outcome = WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN;
    document.conditions = {condition, WorldMigrationDecisionPreservedBoundary{}};
    return document;
}
void SetDecision(WorldMigrationPlanDocument& plan, std::size_t index, const WorldMigrationDecisionDocument& document,
    std::vector<u8>& bytes) {
    Require(WorldMigrationDecisionCodec::Encode(document, &bytes) == ErrorCode::SUCCESS, "真实决定编码成功");
    plan.manual_items[index].decision = WorldMigrationReference{document.key, document.version, SHA256::Hash(bytes)};
}
void Binding(bool active, bool branch) {
    auto runtime = fixture::Source(active, branch);
    const auto source = runtime->ExportCheckpoint();
    WorldCheckpoint target; fixture::ChangedTarget(source, &target);
    WorldMigrationSource captured; fixture::Capture(source, &captured, true, 2, true);
    WorldMigrationPlanDocument plan; fixture::Plan(captured, target, &plan);
    const IssuedEntityIdentity entity{source.entities.at({1}).born.address, 1};
    for (u32 field = 0; field < 2; ++field) {
        WorldMigrationManualItem item; item.key = fixture::Key(field == 0 ? "a-field" : "b-field");
        item.subject = WorldMigrationFieldSelector{entity, field}; item.reason = "字段含义确认";
        item.responsible_role = fixture::Key("author-role"); plan.manual_items.push_back(item);
    }
    Require(WorldMigrationPlanCodec::CheckDocument(plan) == ErrorCode::SUCCESS, "真实非空多决定计划合法");
    const auto unresolved = plan;
    SHA256::Digest before;
    Require(WorldMigrationDecisionCodec::ComputePlanScope(plan, &before) == ErrorCode::SUCCESS, "待决计划范围成功");
    const auto a = Decision(plan, plan.manual_items[0], "decision-a", {{entity, 0}, PropertyValue(true)});
    const auto b = Decision(plan, plan.manual_items[1], "decision-b", {{entity, 1}, PropertyValue(i64{1000})});
    std::vector<u8> a_bytes, b_bytes;
    SetDecision(plan, 0, a, a_bytes); SetDecision(plan, 1, b, b_bytes);
    SHA256::Digest after;
    Require(WorldMigrationDecisionCodec::ComputePlanScope(plan, &after) == ErrorCode::SUCCESS, "最终多决定范围成功");
    Check(before == after && a.plan_scope_sha256 == b.plan_scope_sha256, "全部决定引用排除后同scope且无相互摘要依赖");
    std::vector<u8> unresolved_bytes, resolved_bytes;
    Require(WorldMigrationPlanCodec::Encode(unresolved, &unresolved_bytes) == ErrorCode::SUCCESS &&
        WorldMigrationPlanCodec::Encode(plan, &resolved_bytes) == ErrorCode::SUCCESS, "两种真实计划规范编码");
    Check(SHA256::Hash(unresolved_bytes) != SHA256::Hash(resolved_bytes) && before == SHA256::Hash(unresolved_bytes),
        "最终完整计划SHA变化而待决scope绑定真实规范字节");
    for (std::size_t index = 0; index < 2; ++index) {
        const auto& bytes = index == 0 ? a_bytes : b_bytes;
        Check(WorldMigrationDecisionCodec::CheckBinding(bytes, plan, plan.manual_items[index], source, target) == ErrorCode::SUCCESS,
            "精确决定原字节及实际边界绑定成功");
    }
    auto reverse = unresolved;
    SetDecision(reverse, 1, b, b_bytes); SetDecision(reverse, 0, a, a_bytes);
    Check(reverse == plan, "多决定构造顺序不影响最终计划");
    const auto saved_source = source, saved_target = target;
    const auto saved_plan = plan;
    Check(WorldMigrationDecisionCodec::CheckBinding(b_bytes, plan, plan.manual_items[0], source, target) ==
        ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "同scope不能移用另一item决定");
    auto wrong_ref = plan; wrong_ref.manual_items[0].decision->spec_sha256.bytes[0] ^= 1;
    Check(WorldMigrationDecisionCodec::CheckBinding(a_bytes, wrong_ref, wrong_ref.manual_items[0], source, target) ==
        ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "实际决定SHA必须精确相同");
    const auto scope_change = [&](const std::function<void(WorldMigrationPlanDocument&)>& mutate) {
        auto changed = plan; mutate(changed);
        Require(WorldMigrationPlanCodec::CheckDocument(changed) == ErrorCode::SUCCESS, "变更计划本身结构合法");
        SHA256::Digest scope;
        Require(WorldMigrationDecisionCodec::ComputePlanScope(changed, &scope) == ErrorCode::SUCCESS, "变更计划范围计算");
        Check(scope != before, "任何决定范围内语义变化均改变scope");
        Check(WorldMigrationDecisionCodec::CheckBinding(a_bytes, changed, changed.manual_items[0], source, target) != ErrorCode::SUCCESS,
            "旧决定不能放行另一合法计划");
    };
    scope_change([](auto& p) { ++p.version; });
    scope_change([](auto& p) { p.manual_items[0].responsible_role.name = "other-role"; });
    scope_change([](auto& p) { p.manual_items[0].reason = "另一含义"; });
    scope_change([](auto& p) { ++p.target_context.time_domain_version; });
    scope_change([](auto& p) { p.source_bytes.actual_sha256.bytes[0] ^= 1; });
    scope_change([](auto& p) { p.fields.front().meaning_before = "合法新说明"; p.fields.front().meaning_after = "合法新说明"; });
    const auto condition_failure = [&](const WorldMigrationDecisionSourceField& condition) {
        auto bad = a; bad.conditions[0] = condition;
        auto current_plan = plan; std::vector<u8> bytes;
        SetDecision(current_plan, 0, bad, bytes);
        Check(WorldMigrationDecisionCodec::CheckBinding(bytes, current_plan, current_plan.manual_items[0], source, target) ==
            ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "正确摘要下实际字段条件不满足仍拒绝");
    };
    condition_failure({{entity, 0}, PropertyValue(false)});
    condition_failure({{{{995, 9}, 1}, 0}, PropertyValue(true)});
    condition_failure({{{{995, 1}, 999}, 0}, std::nullopt});
    condition_failure({{entity, 3}, PropertyValue(0.0)});
    auto optional_absence = a; optional_absence.conditions[0] = WorldMigrationDecisionSourceField{{entity, 999}, std::nullopt};
    auto absence_plan = plan; std::vector<u8> absence_bytes; SetDecision(absence_plan, 0, optional_absence, absence_bytes);
    Check(WorldMigrationDecisionCodec::CheckBinding(absence_bytes, absence_plan, absence_plan.manual_items[0], source, target) ==
        ErrorCode::SUCCESS, "真实已存在实体缺字段满足ABSENT");
    auto binary = a; binary.conditions[0] = WorldMigrationDecisionSourceField{{entity, 4}, source.entities.at({1}).fields.at(4)};
    auto binary_plan = plan; std::vector<u8> binary_bytes; SetDecision(binary_plan, 0, binary, binary_bytes);
    Check(WorldMigrationDecisionCodec::CheckBinding(binary_bytes, binary_plan, binary_plan.manual_items[0], source, target) ==
        ErrorCode::SUCCESS, "真实TEXT条件保留NUL和非UTF-8原字节");
    auto refusal = a; refusal.outcome = WorldMigrationDecisionOutcome::REJECT_FIXED_PLAN;
    auto refusal_plan = plan; std::vector<u8> refusal_bytes; SetDecision(refusal_plan, 0, refusal, refusal_bytes);
    Check(WorldMigrationDecisionCodec::CheckBinding(refusal_bytes, refusal_plan, refusal_plan.manual_items[0], source, target) ==
        ErrorCode::ERR_WORLD_MIGRATION_INVALID, "真实明确拒绝不能采用");
    auto unconditional = a; unconditional.conditions.clear();
    auto unconditional_plan = plan; std::vector<u8> unconditional_bytes;
    SetDecision(unconditional_plan, 0, unconditional, unconditional_bytes);
    Check(WorldMigrationDecisionCodec::CheckBinding(unconditional_bytes, unconditional_plan,
        unconditional_plan.manual_items[0], source, target) == ErrorCode::SUCCESS,
        "空条件仅免额外谓词，完整明确批准仍实际绑定固定计划");
    auto different_plan = unconditional_plan; ++different_plan.version;
    Check(WorldMigrationDecisionCodec::CheckBinding(unconditional_bytes, different_plan,
        different_plan.manual_items[0], source, target) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
        "空条件决定也不能放行另一计划");
    auto absent_reference = unconditional_plan; absent_reference.manual_items[0].decision.reset();
    Check(WorldMigrationDecisionCodec::CheckBinding(unconditional_bytes, absent_reference,
        absent_reference.manual_items[0], source, target) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
        "空条件文档存在不能代替计划中的精确决定引用");
    auto wrong_target = target; wrong_target.entities.at({1}).fields.at(0) = PropertyValue(false);
    Check(WorldMigrationDecisionCodec::CheckBinding(a_bytes, plan, plan.manual_items[0], source, wrong_target) != ErrorCode::SUCCESS,
        "实际target未声明字段变化拒绝");
    auto other_item = plan.manual_items[0]; other_item.reason = "另一项目";
    Check(WorldMigrationDecisionCodec::CheckBinding(a_bytes, plan, other_item, source, target) != ErrorCode::SUCCESS,
        "外部项目必须等于计划完整item");
    auto no_decision = unresolved;
    Check(WorldMigrationDecisionCodec::CheckApplicability(a, no_decision, no_decision.manual_items[0], source, target) != ErrorCode::SUCCESS,
        "无决定引用不得因已解析文档而放行");
    Check(source == saved_source && target == saved_target && plan == saved_plan &&
        runtime->ExportCheckpoint() == saved_source, "全部决定检查保护输入与正式世界");
    SHA256::Digest old_digest = before;
    auto bad_plan = plan; bad_plan.fields.clear();
    Check(WorldMigrationDecisionCodec::ComputePlanScope(bad_plan, &old_digest) != ErrorCode::SUCCESS && old_digest == before,
        "范围计算失败保护旧摘要");
    auto limited = WorldMigrationCodecOptions{}; limited.max_payload_bytes = 1;
    Check(WorldMigrationDecisionCodec::ComputePlanScope(plan, &old_digest, nullptr, limited) ==
        ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED && old_digest == before, "范围预算失败保护旧摘要");
    if (active) {
        auto active_plan = unresolved;
        WorldMigrationManualItem item; item.key = fixture::Key("c-action");
        item.subject = active_plan.pending.front().action;
        item.reason_kind = WorldMigrationManualReason::ACTIVE_POLICY_UNRESOLVED;
        item.reason = "完整保留活动行动"; item.responsible_role = fixture::Key("author-role");
        active_plan.manual_items.push_back(item);
        const auto active_document = Decision(active_plan, item, "decision-active",
            {{entity, 0}, PropertyValue(true)});
        std::vector<u8> bytes;
        SetDecision(active_plan, 2, active_document, bytes);
        Check(WorldMigrationDecisionCodec::CheckBinding(bytes, active_plan, active_plan.manual_items[2], source, target) ==
            ErrorCode::SUCCESS, "继承祖先活动发行键的决定绑定真实保留边界");
    }
}
void AliasedSpecifications() {
    auto runtime = fixture::Source(false);
    const auto source = runtime->ExportCheckpoint();
    WorldCheckpoint target; fixture::ChangedTarget(source, &target);
    WorldMigrationSource captured; fixture::Capture(source, &captured);
    WorldMigrationPlanDocument plan; fixture::Plan(captured, target, &plan);
    const IssuedEntityIdentity entity{source.entities.at({1}).born.address, 1};
    WorldMigrationManualItem item; item.key = fixture::Key("a-shared");
    item.subject = WorldMigrationFieldSelector{entity, 0}; item.reason = "共享规范的具体决定";
    item.responsible_role = fixture::Key("author-role");
    item.decision = WorldMigrationReference{fixture::Key("shared-decision"), 1, {}};
    plan.manual_items.push_back(item);
    const auto placeholder = *item.decision;
    plan.converter = plan.recovery = placeholder;
    for (auto& field : plan.fields) if (field.operation == WorldMigrationFieldOperation::CONVERT) {
        field.converter = placeholder; field.inverse_converter = placeholder;
        field.conversion_policy = WorldMigrationConversionPolicy::REVERSIBLE;
    }
    std::erase_if(plan.losses, [](const auto& loss) { return loss.kind == WorldMigrationLossKind::CURRENT_FIELD_MEANING_CHANGED; });
    plan.queries.front().reference = placeholder;
    std::sort(plan.queries.begin(), plan.queries.end(), [](const auto& a, const auto& b) {
        return migration_detail::KeyLess(a.reference.key, b.reference.key);
    });
    Require(WorldMigrationPlanCodec::CheckDocument(plan) == ErrorCode::SUCCESS, "跨用途同引用零摘要构造计划合法");
    SHA256::Digest before;
    Require(WorldMigrationDecisionCodec::ComputePlanScope(plan, &before) == ErrorCode::SUCCESS, "跨用途占位计划scope成功");
    auto document = Decision(plan, item, "shared-decision", {{entity, 0}, PropertyValue(true)});
    std::vector<u8> bytes;
    Require(WorldMigrationDecisionCodec::Encode(document, &bytes) == ErrorCode::SUCCESS, "跨用途共享决定实际编码");
    const auto digest = SHA256::Hash(bytes);
    const auto bind = [&](auto& p, const SHA256::Digest& sha) {
        p.manual_items[0].decision->spec_sha256 = sha;
        p.converter.spec_sha256 = p.recovery.spec_sha256 = sha;
        for (auto& field : p.fields) {
            if (field.converter) field.converter->spec_sha256 = sha;
            if (field.inverse_converter) field.inverse_converter->spec_sha256 = sha;
        }
        for (auto& query : p.queries) if (query.reference.key == placeholder.key)
            query.reference.spec_sha256 = sha;
    };
    bind(plan, digest);
    Require(WorldMigrationPlanCodec::CheckDocument(plan) == ErrorCode::SUCCESS, "最终共享决定与五类规范引用闭包合法");
    SHA256::Digest after;
    Require(WorldMigrationDecisionCodec::ComputePlanScope(plan, &after) == ErrorCode::SUCCESS, "最终跨用途计划scope成功");
    Check(before == after, "共有决定逻辑引用的规范摘要归零后scope不自依赖");
    Check(WorldMigrationDecisionCodec::CheckBinding(bytes, plan, plan.manual_items[0], source, target) == ErrorCode::SUCCESS,
        "人工决定与执行规范同ref保持实际字节绑定");
    auto non_alias = plan;
    for (auto& query : non_alias.queries) if (query.reference.key != placeholder.key) {
        query.reference.spec_sha256.bytes[0] ^= 1; break;
    }
    SHA256::Digest changed;
    Require(WorldMigrationDecisionCodec::ComputePlanScope(non_alias, &changed) == ErrorCode::SUCCESS, "非别名规范变化仍是合法计划");
    Check(changed != before, "非别名规范摘要保留且使scope变化");
    for (bool version : {false, true}) {
        auto other = plan;
        if (version) ++other.converter.version; else other.converter.key.name = "other-converter";
        Require(WorldMigrationDecisionCodec::ComputePlanScope(other, &changed) == ErrorCode::SUCCESS, "别名键或版本变化保持结构合法");
        Check(changed != before, "别名键与版本保留在scope中");
        Check(WorldMigrationDecisionCodec::CheckBinding(bytes, other, other.manual_items[0], source, target) != ErrorCode::SUCCESS,
            "改别名键或版本不能复用旧决定");
    }
    auto other_decision = plan; other_decision.manual_items[0].decision->key.name = "another-decision";
    Require(WorldMigrationDecisionCodec::ComputePlanScope(other_decision, &changed) == ErrorCode::SUCCESS, "改变决定逻辑键的计划结构合法");
    Check(changed != before, "解除真实规范别名后其摘要重新进入scope");
    auto false_bytes = plan; auto bogus = digest; bogus.bytes[0] ^= 1; bind(false_bytes, bogus);
    Require(WorldMigrationDecisionCodec::ComputePlanScope(false_bytes, &changed) == ErrorCode::SUCCESS, "一致错误摘要的计划结构合法");
    Check(changed == before, "别名scope归零不依赖声明摘要");
    Check(WorldMigrationDecisionCodec::CheckBinding(bytes, false_bytes, false_bytes.manual_items[0], source, target) ==
        ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "归零scope不能替代实际决定SHA");
}
}

int main() {
    Wire(); Shape(); Binding(false, false); Binding(true, true); AliasedSpecifications();
    std::printf("migration decision checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
