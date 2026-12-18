#include <worldloom/kernel/world_migration_decision.hpp>
#include "../support/independent_sha256.hpp"
#include "../support/world_migration_decision_schema2_golden.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

namespace {
using namespace worldloom::kernel;
using Code = ErrorCode;
namespace fixed = worldloom::tests::world_migration_decision_schema2_golden;
unsigned checks = 0, failures = 0;
std::string_view stage = "schema1";
std::vector<u8> schema1_raw;

void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL stage=%.*s check=%u reason=%s\n",
            static_cast<int>(stage.size()), stage.data(), checks, reason);
    }
}
void Result(Code actual, Code expected, const char* reason) {
    if (actual != expected) std::fprintf(stderr, "stage=%.*s expected=%u actual=%u\n",
        static_cast<int>(stage.size()), stage.data(), static_cast<unsigned>(expected),
        static_cast<unsigned>(actual));
    Check(actual == expected, reason);
}
bool Equal(std::span<const u8> first, std::span<const u8> second) {
    return first.size() == second.size() && std::equal(first.begin(), first.end(), second.begin());
}
u8 Digit(char value) {
    return static_cast<u8>(value <= '9' ? value - '0' : value - 'a' + 10);
}
std::vector<u8> Hex(std::string_view text) {
    std::vector<u8> bytes;
    bytes.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2)
        bytes.push_back(static_cast<u8>(Digit(text[i]) * 16 + Digit(text[i + 1])));
    return bytes;
}
void Schema1Bytes() {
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
    Check(raw.size() == 519, "旧决定固定519字节");
    Check(SHA256::Hash(raw) == worldloom::tests::IndependentSHA256(raw), "旧决定摘要与独立运行时实现一致");
    WorldMigrationDecision decoded;
    Result(WorldMigrationDecisionCodec::Decode(raw, &decoded), Code::SUCCESS, "旧决定原件解码");
    Check(decoded.HasValue() && decoded.Describe()->schema_version == 1, "旧决定保持第一版");
    Check(decoded.HasValue() && WorldMigrationDecisionCodec::CheckDocument(*decoded.Describe()) == Code::SUCCESS,
        "旧决定文档合法");
    std::vector<u8> encoded{9, 8, 7};
    Code encoded_code = Code::ERR_WORLD_MIGRATION_INVALID;
    if (decoded.HasValue()) encoded_code = WorldMigrationDecisionCodec::Encode(*decoded.Describe(), &encoded);
    Result(encoded_code, Code::SUCCESS, "旧决定规范编码");
    Check(Equal(encoded, raw), "旧决定完整原字节保持");
    schema1_raw = raw;
}

void Scope2() {
    for (const auto& sample : fixed::samples) {
        stage = sample.name;
        const auto expected = worldloom::tests::IndependentSHA256(sample.scope);
        Check(SHA256::Hash(sample.scope) == expected, "独立完整范围投影SHA");
        WorldMigrationPlan plan;
        Result(WorldMigrationPlanCodec::Decode(sample.plan, &plan), Code::SUCCESS, "合法Plan2解码");
        Check(plan.HasValue() && plan.Describe()->schema_version == 2 &&
            plan.Describe()->strategy == WorldMigrationStrategy::REL_DECLARATION_EVOLUTION,
            "完整Plan2声明演化策略");
        std::vector<u8> canonical{1, 3, 5};
        Code encoded_code = Code::ERR_WORLD_MIGRATION_INVALID;
        if (plan.HasValue()) encoded_code = WorldMigrationPlanCodec::Encode(*plan.Describe(), &canonical);
        Result(encoded_code, Code::SUCCESS, "完整Plan2规范编码");
        Check(Equal(canonical, sample.plan), "完整Plan2原字节一致");
        auto digest = SHA256::Hash("nonempty previous scope");
        Code scoped_code = Code::ERR_WORLD_MIGRATION_INVALID;
        if (plan.HasValue()) scoped_code = WorldMigrationDecisionCodec::ComputePlanScope(*plan.Describe(), &digest);
        Result(scoped_code, Code::SUCCESS, "合法Plan2范围政策2计算成功");
        Check(digest == expected, "范围政策2等于完整独立投影SHA");
        std::vector<u8> after{2, 4, 6};
        Check(plan.HasValue() && WorldMigrationPlanCodec::Encode(*plan.Describe(), &after) == Code::SUCCESS &&
            Equal(after, sample.plan), "范围计算保持完整输入计划");
    }
}

struct DecisionCase {
    std::string_view name;
    std::span<const u8> bytes;
    std::size_t source_sample;
    std::size_t conditions;
    WorldMigrationDecisionOutcome outcome;
};
const DecisionCase decision_cases[] = {
    {"options-evolution/approve", fixed::kSample0_approve_wmd, 0,
     2, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-evolution/kind2", fixed::kSample0_kind2_wmd, 0,
     1, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-evolution/kind3", fixed::kSample0_kind3_wmd, 0,
     1, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-evolution/none", fixed::kSample0_none_wmd, 0,
     0, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-evolution/reject", fixed::kSample0_reject_wmd, 0,
     2, WorldMigrationDecisionOutcome::REJECT_FIXED_PLAN},
    {"options-evolution/source-mismatch", fixed::kSample0_source_mismatch_wmd, 0,
     2, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-equal/approve", fixed::kSample1_approve_wmd, 1,
     3, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-equal/kind2", fixed::kSample1_kind2_wmd, 1,
     1, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-equal/kind3", fixed::kSample1_kind3_wmd, 1,
     1, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-equal/none", fixed::kSample1_none_wmd, 1,
     0, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
    {"options-equal/reject", fixed::kSample1_reject_wmd, 1,
     2, WorldMigrationDecisionOutcome::REJECT_FIXED_PLAN},
    {"options-equal/source-mismatch", fixed::kSample1_source_mismatch_wmd, 1,
     2, WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN},
};

void Schema2Bytes() {
    for (const auto& sample : decision_cases) {
        stage = sample.name;
        Check(SHA256::Hash(sample.bytes) == worldloom::tests::IndependentSHA256(sample.bytes), "决定第二版摘要与独立运行时实现一致");
        WorldMigrationDecision decoded;
        Result(WorldMigrationDecisionCodec::Decode(sample.bytes, &decoded), Code::SUCCESS,
            "合法决定第二版解码成功");
        Check(decoded.HasValue() && decoded.Describe()->schema_version == 2 &&
            decoded.Describe()->outcome == sample.outcome && decoded.Describe()->conditions.size() == sample.conditions &&
            decoded.Describe()->plan_scope_sha256 == worldloom::tests::IndependentSHA256(fixed::samples[sample.source_sample].scope),
            "决定第二版版本结果条件和固定范围保持");
        Check(decoded.HasValue() && WorldMigrationDecisionCodec::CheckDocument(*decoded.Describe()) == Code::SUCCESS,
            "决定第二版完整文档合法");
        std::vector<u8> encoded{7, 5, 3, 1};
        Code encoded_code = Code::ERR_WORLD_MIGRATION_INVALID;
        if (decoded.HasValue()) encoded_code = WorldMigrationDecisionCodec::Encode(*decoded.Describe(), &encoded);
        Result(encoded_code, Code::SUCCESS, "决定第二版规范编码成功");
        Check(Equal(encoded, sample.bytes), "决定第二版完整独立原字节一致");
    }
}

struct BindingCase {
    std::string_view name;
    std::span<const u8> decision, plan;
    std::size_t index;
    Code expected;
};
const BindingCase binding_cases[] = {
    {"evolution/approve", fixed::kSample0_approve_wmd, fixed::kSample0_approve_plan, 0, Code::SUCCESS},
    {"evolution/kind2", fixed::kSample0_kind2_wmd, fixed::kSample0_kind2_plan, 0, Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH},
    {"evolution/kind3", fixed::kSample0_kind3_wmd, fixed::kSample0_kind3_plan, 0, Code::SUCCESS},
    {"evolution/none", fixed::kSample0_none_wmd, fixed::kSample0_none_plan, 0, Code::SUCCESS},
    {"evolution/reject", fixed::kSample0_reject_wmd, fixed::kSample0_reject_plan, 0, Code::ERR_WORLD_MIGRATION_INVALID},
    {"evolution/source-mismatch", fixed::kSample0_source_mismatch_wmd, fixed::kSample0_source_mismatch_plan, 0,
        Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH},
    {"equal/approve", fixed::kSample1_approve_wmd, fixed::kSample1_approve_plan, 1, Code::SUCCESS},
    {"equal/kind2", fixed::kSample1_kind2_wmd, fixed::kSample1_kind2_plan, 1, Code::SUCCESS},
    {"equal/kind3", fixed::kSample1_kind3_wmd, fixed::kSample1_kind3_plan, 1, Code::SUCCESS},
    {"equal/none", fixed::kSample1_none_wmd, fixed::kSample1_none_plan, 1, Code::SUCCESS},
    {"equal/reject", fixed::kSample1_reject_wmd, fixed::kSample1_reject_plan, 1, Code::ERR_WORLD_MIGRATION_INVALID},
    {"equal/source-mismatch", fixed::kSample1_source_mismatch_wmd, fixed::kSample1_source_mismatch_plan, 1,
        Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH}
};

struct Fixture {
    const fixed::Sample& bytes;
    WorldMigrationSource source, target;
    WorldMigrationPlan plan;
    WorldMigrationDecision decision;
    bool ready = false;
    explicit Fixture(std::size_t index) : bytes(fixed::samples[index]) {
        const auto first = WorldMigrationSourceCapture::CaptureCheckpoint(bytes.source, &source);
        const auto second = WorldMigrationSourceCapture::CaptureCheckpoint(bytes.target, &target);
        const auto third = WorldMigrationPlanCodec::Decode(bytes.plan, &plan);
        const auto fourth = WorldMigrationDecisionCodec::Decode(bytes.decision, &decision);
        Result(first, Code::SUCCESS, "真实来源完整WLC捕获");
        Result(second, Code::SUCCESS, "真实目标首完整WLC捕获");
        Result(third, Code::SUCCESS, "完整独立Plan2加载");
        Result(fourth, Code::SUCCESS, "完整独立WMD2加载");
        ready = first == Code::SUCCESS && second == Code::SUCCESS && third == Code::SUCCESS && fourth == Code::SUCCESS;
        if (!ready) return;
        const auto& old = *source.Checkpoint();
        const auto& next = *target.Checkpoint();
        Check(!old.entities.empty() && !old.actions.empty() && !old.active_actions.empty() && !old.receipts.empty() &&
            !old.events.empty() && old.relations.IsPresent() && !old.relations.Get()->options.types.empty(),
            "来源包含非空实体行动活动预约缓存事件及声明");
        Check(old.entities.begin()->second.fields.at(1) == PropertyValue(i64{5}) &&
            next.entities.begin()->second.fields.at(1) == PropertyValue(i64{50}) &&
            old.entities.begin()->second.fields.contains(3) && !next.entities.begin()->second.fields.contains(3) &&
            !old.entities.begin()->second.fields.contains(2) && next.entities.begin()->second.fields.contains(2),
            "两端确有CONVERT REMOVE ADD而非完整检查点相等");
        Check(plan.Describe()->manual_items.size() == 1 && plan.Describe()->manual_items.front().decision.has_value(),
            "独立计划精确绑定一个人工项目");
    }
};

void InputPreserved(const WorldMigrationPlanDocument& plan, const WorldMigrationPlanDocument& saved_plan,
    const WorldMigrationDecisionDocument& decision, const WorldMigrationDecisionDocument& saved_decision,
    const WorldCheckpoint& source, const WorldCheckpoint& saved_source,
    const WorldCheckpoint& target, const WorldCheckpoint& saved_target) {
    Check(plan == saved_plan && decision == saved_decision && source == saved_source && target == saved_target,
        "计划决定及两端完整输入保持");
}

void ActualBinding() {
    for (const auto& test : binding_cases) {
        stage = test.name;
        Fixture input(test.index);
        if (!input.ready) continue;
        WorldMigrationPlan plan;
        WorldMigrationDecision decision;
        const auto loaded_plan = WorldMigrationPlanCodec::Decode(test.plan, &plan);
        const auto loaded_decision = WorldMigrationDecisionCodec::Decode(test.decision, &decision);
        Result(loaded_plan, Code::SUCCESS, "变体使用自己对应的完整计划");
        Result(loaded_decision, Code::SUCCESS, "变体原决定加载");
        if (loaded_plan != Code::SUCCESS || loaded_decision != Code::SUCCESS) continue;
        const auto saved_plan = *plan.Describe();
        const auto saved_decision = *decision.Describe();
        const auto saved_source = *input.source.Checkpoint(), saved_target = *input.target.Checkpoint();
        const auto* plan_pointer = plan.Describe();
        const auto* decision_pointer = decision.Describe();
        const auto* source_pointer = input.source.Checkpoint();
        const auto* target_pointer = input.target.Checkpoint();
        const auto decision_sha = SHA256::Hash(test.decision), plan_sha = SHA256::Hash(test.plan);
        auto scope = SHA256::Hash("nonempty previous scope");
        Result(WorldMigrationDecisionCodec::ComputePlanScope(*plan.Describe(), &scope), Code::SUCCESS,
            "变体完整范围计算");
        Check(scope == SHA256::Hash(input.bytes.scope), "变体仅被排除决定SHA不同而完整范围相同");
        const auto& item = plan.Describe()->manual_items.front();
        Result(WorldMigrationDecisionCodec::CheckApplicability(*decision.Describe(), *plan.Describe(), item,
            *input.source.Checkpoint(), *input.target.Checkpoint()), test.expected, "真实两端条件适用结果");
        Result(WorldMigrationDecisionCodec::CheckBinding(test.decision, *plan.Describe(), item,
            *input.source.Checkpoint(), *input.target.Checkpoint()), test.expected, "真实原字节及条件绑定结果");
        InputPreserved(*plan.Describe(), saved_plan, *decision.Describe(), saved_decision,
            *input.source.Checkpoint(), saved_source, *input.target.Checkpoint(), saved_target);
        Check(plan.Describe() == plan_pointer && decision.Describe() == decision_pointer &&
            input.source.Checkpoint() == source_pointer && input.target.Checkpoint() == target_pointer &&
            SHA256::Hash(test.decision) == decision_sha && SHA256::Hash(test.plan) == plan_sha,
            "真实绑定保持拥有对象借用及独立原件");
        std::vector<u8> plan_after, decision_after;
        Check(WorldMigrationPlanCodec::Encode(*plan.Describe(), &plan_after) == Code::SUCCESS && Equal(plan_after, test.plan) &&
            WorldMigrationDecisionCodec::Encode(*decision.Describe(), &decision_after) == Code::SUCCESS &&
            Equal(decision_after, test.decision), "绑定后完整规范字节不变");
        Result(WorldMigrationDecisionCodec::CheckBinding(input.bytes.decision, *input.plan.Describe(),
            input.plan.Describe()->manual_items.front(), *input.source.Checkpoint(), *input.target.Checkpoint()),
            Code::SUCCESS, "变体拒绝后立即用合法原件及其计划重试");
    }
}

template<class Visitor>
void ExecutionReferences(WorldMigrationPlanDocument& plan, Visitor visit) {
    visit(plan.converter); visit(plan.recovery);
    for (auto& field : plan.fields) {
        if (field.converter) visit(*field.converter);
        if (field.inverse_converter) visit(*field.inverse_converter);
    }
    for (auto& query : plan.queries) visit(query.reference);
}
bool LogicalEqual(const WorldMigrationReference& first, const WorldMigrationReference& second) {
    return first.key == second.key && first.version == second.version;
}
void ReplaceDecisionReference(WorldMigrationPlanDocument& plan, const WorldMigrationReference& replacement) {
    const auto original = *plan.manual_items.front().decision;
    ExecutionReferences(plan, [&](auto& reference) { if (LogicalEqual(reference, original)) reference = replacement; });
    plan.manual_items.front().decision = replacement;
}
void SyncOptionsQueries(WorldMigrationPlanDocument& plan) {
    const auto& evolution = *plan.declaration_evolution;
    for (auto& query : plan.queries) {
        if (auto* expected = std::get_if<WorldMigrationDeclarationExpectation>(&query.subject)) {
            const auto& options = expected->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
                evolution.source_options : evolution.target_options;
            const auto found = options.types.find(expected->type);
            if (found == options.types.end()) expected->expected.reset();
            else expected->expected = found->second;
        } else if (auto* expected = std::get_if<WorldMigrationLimitsExpectation>(&query.subject)) {
            expected->expected = expected->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
                evolution.source_options.limits : evolution.target_options.limits;
        }
    }
}
// 同稳定类型及继承角色的含义跨版本不变；候选族内所有副本与typed查询一并调整。
void ChangeFamilyMeaning(WorldMigrationPlanDocument& plan, u64 type_id, const std::string& meaning) {
    auto& evolution = *plan.declaration_evolution;
    for (auto* options : {&evolution.source_options, &evolution.target_options})
        for (auto& entry : options->types)
            if (entry.first.type_id == type_id) entry.second.meaning = meaning;
    SyncOptionsQueries(plan);
}
void ChangeFamilyRoleMeaning(WorldMigrationPlanDocument& plan, u64 type_id, u64 role_id, const std::string& meaning) {
    auto& evolution = *plan.declaration_evolution;
    for (auto* options : {&evolution.source_options, &evolution.target_options})
        for (auto& entry : options->types)
            if (entry.first.type_id == type_id)
                for (auto& role : entry.second.roles)
                    if (role.role_id == role_id) role.meaning = meaning;
    SyncOptionsQueries(plan);
}
WorldMigrationActiveProbeResult* FirstProbe(WorldMigrationPlanDocument& plan) {
    for (auto& query : plan.queries)
        if (auto* active = std::get_if<WorldMigrationActiveExpectation>(&query.subject)) return &active->expected;
    return nullptr;
}
void ReplaceExactSource(WorldMigrationPlanDocument& plan, unsigned component = 2, u64 version_increment = 1) {
    auto& evolution = *plan.declaration_evolution;
    const auto original = evolution.exact_active_policies.front().source;
    auto changed = original;
    if (component == 0) changed.id += "-other";
    else if (component == 1) changed.version += version_increment;
    else ++changed.content_fingerprint;
    for (auto& exact : evolution.exact_active_policies) if (exact.source == original) exact.source = changed;
    for (auto& rule : plan.old_rules) if (rule.source == original) rule.source = changed;
    for (auto& pending : plan.pending) if (pending.rule_source == original) pending.rule_source = changed;
    for (auto& item : plan.manual_items)
        if (auto* rule = std::get_if<WorldMigrationRuleSelector>(&item.subject))
            if (rule->source == original) rule->source = changed;
    for (auto& query : plan.queries)
        if (auto* active = std::get_if<WorldMigrationActiveExpectation>(&query.subject)) {
            if (active->expected.rule_source == original) active->expected.rule_source = changed;
            for (auto& step : active->expected.steps)
                if (step.receipt.rule_source == original) step.receipt.rule_source = changed;
        }
}

template<class Mutator>
void ScopeMutation(const Fixture& input, std::string_view name, Mutator mutate, bool same = false) {
    stage = name;
    auto plan = *input.plan.Describe();
    mutate(plan);
    const auto before = plan;
    const auto old_decision = *input.decision.Describe();
    Check(plan.declaration_evolution &&
        RelationModel::ValidateOptions(plan.declaration_evolution->source_options) == Code::SUCCESS &&
        RelationModel::ValidateOptions(plan.declaration_evolution->target_options) == Code::SUCCESS,
        "合法范围扰动的两份完整Options及声明版本族分别通过");
    Result(WorldMigrationPlanCodec::CheckDocument(plan), Code::SUCCESS, "范围扰动后的完整Plan2仍结构合法");
    auto digest = SHA256::Hash("nonempty scope sentinel");
    const auto code = WorldMigrationDecisionCodec::ComputePlanScope(plan, &digest);
    Result(code, Code::SUCCESS, "合法扰动完整范围成功");
    if (code == Code::SUCCESS) Check((digest == SHA256::Hash(input.bytes.scope)) == same,
        same ? "仅被排除的决定字段及执行别名SHA变化不改变范围" : "非排除的完整计划内容变化进入范围");
    Check(plan == before, "完整范围扰动输入保持");
    Result(WorldMigrationDecisionCodec::CheckBinding(input.bytes.decision, plan, plan.manual_items.front(),
        *input.source.Checkpoint(), *input.target.Checkpoint()), Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
        "改变后的计划不能采用原批准字节");
    Check(plan == before && *input.decision.Describe() == old_decision, "范围或绑定拒绝保持完整输入");
    digest = SHA256::Hash("old scope retry sentinel");
    Result(WorldMigrationDecisionCodec::ComputePlanScope(*input.plan.Describe(), &digest), Code::SUCCESS,
        "扰动检查后立即重试完整原计划");
    Check(digest == SHA256::Hash(input.bytes.scope), "原完整范围立即恢复");
}
template<class Mutator>
void InvalidScopeMutation(const Fixture& input, std::string_view name, Mutator mutate) {
    stage = name;
    auto plan = *input.plan.Describe();
    mutate(plan);
    const auto before = plan;
    auto digest = SHA256::Hash("nonempty invalid scope sentinel");
    const auto sentinel = digest;
    Result(WorldMigrationDecisionCodec::ComputePlanScope(plan, &digest), Code::ERR_WORLD_MIGRATION_INVALID,
        "依赖不一致或非法内容先拒绝完整计划");
    Check(plan == before && digest == sentinel, "非法完整计划保持原输入与非空旧范围");
    Result(WorldMigrationDecisionCodec::ComputePlanScope(*input.plan.Describe(), &digest), Code::SUCCESS,
        "非法计划后同摘要对象立即合法重试");
    Check(digest == SHA256::Hash(input.bytes.scope), "范围重试交付完整独立投影");
}

void ProbeComponentSensitivity() {
    Fixture input(0);
    if (!input.ready) return;
    constexpr std::string_view key_names[]{"scope/action-world", "scope/action-branch", "scope/action-value"};
    for (unsigned component = 0; component < 3; ++component) {
        ScopeMutation(input, key_names[component], [component](auto& plan) {
            const auto original = plan.pending.front().action;
            auto changed = original;
            if (component == 0) ++changed.address.world_id;
            else if (component == 1) ++changed.address.branch_id;
            else ++changed.value;
            for (auto& pending : plan.pending) if (pending.action == original) pending.action = changed;
            for (auto& exact : plan.declaration_evolution->exact_active_policies)
                if (exact.action == original) exact.action = changed;
            for (auto& item : plan.manual_items)
                if (auto* action = std::get_if<IssuedActionIdentity>(&item.subject); action && *action == original) *action = changed;
            for (auto& query : plan.queries)
                if (auto* active = std::get_if<WorldMigrationActiveExpectation>(&query.subject); active && active->expected.action == original) {
                    active->expected.action = changed;
                    for (auto& step : active->expected.steps) {
                        step.receipt.action_id = changed.value;
                        step.receipt.origin.action_id = changed.value;
                    }
                }
        });
    }
    ScopeMutation(input, "scope/selector-rule-id", [](auto& plan) {
        const auto original = plan.declaration_evolution->exact_active_policies.front().rule_id;
        const auto changed = original + 1000;
        for (auto& rule : plan.old_rules) if (rule.rule_id == original) rule.rule_id = changed;
        for (auto& exact : plan.declaration_evolution->exact_active_policies) if (exact.rule_id == original) exact.rule_id = changed;
        for (auto& rule : plan.declaration_evolution->target_defaults) if (rule.rule_id == original) rule.rule_id = changed;
        for (auto& item : plan.manual_items)
            if (auto* rule = std::get_if<WorldMigrationRuleSelector>(&item.subject); rule && rule->rule_id == original) rule->rule_id = changed;
        for (auto& query : plan.queries)
            if (auto* active = std::get_if<WorldMigrationActiveExpectation>(&query.subject); active && active->expected.rule_id == original) {
                active->expected.rule_id = changed;
                for (auto& step : active->expected.steps) step.receipt.origin.rule_id = changed;
            }
        std::sort(plan.old_rules.begin(), plan.old_rules.end(), migration_detail::RuleLess);
        auto& defaults = plan.declaration_evolution->target_defaults;
        std::sort(defaults.begin(), defaults.end(), [](const auto& a, const auto& b) { return a.rule_id < b.rule_id; });
    });
    constexpr std::string_view selector_names[]{"scope/selector-source-id", "scope/selector-source-version", "scope/selector-source-fingerprint"};
    for (unsigned component = 0; component < 3; ++component)
        ScopeMutation(input, selector_names[component], [component](auto& plan) { ReplaceExactSource(plan, component, 2); });
    InvalidScopeMutation(input, "scope/selector-version-publication-conflict", [](auto& plan) {
        ReplaceExactSource(plan, 1);
    });
    ScopeMutation(input, "scope/requested-time-optional", [](auto& plan) {
        auto& step = FirstProbe(plan)->steps.front();
        Check(!step.requested_time, "原探针无显式请求时刻");
        step.requested_time = plan.target_context.time;
    });
    ScopeMutation(input, "scope/requested-time-value", [](auto& plan) {
        auto& step = FirstProbe(plan)->steps.front();
        step.requested_time = step.after_context.time;
    });
    ScopeMutation(input, "scope/receipt-origin-event-id", [](auto& plan) {
        for (auto& step : FirstProbe(plan)->steps) ++step.receipt.origin.event_id;
    });
    ScopeMutation(input, "scope/receipt-relation-change-kind", [](auto& plan) {
        auto& changes = FirstProbe(plan)->steps.front().receipt.relation_changes;
        Check(!changes.empty(), "固定回执包含关系变更");
        if (!changes.empty()) changes.front().kind = RelationEffectKind::CLOSE;
    });
    // 这些标量由成功阶段与after边界固定；孤立扰动必须先拒绝，不能进入批准范围。
    constexpr std::string_view receipt_names[]{"scope/receipt-error", "scope/receipt-action", "scope/receipt-revision",
        "scope/receipt-time", "scope/receipt-state", "scope/receipt-effects", "scope/receipt-source-id",
        "scope/receipt-source-version", "scope/receipt-source-fingerprint", "scope/receipt-effect-count",
        "scope/origin-world", "scope/origin-branch", "scope/origin-revision", "scope/origin-time", "scope/origin-kind",
        "scope/origin-entity", "scope/origin-action", "scope/origin-rule", "scope/origin-domain",
        "scope/origin-definition", "scope/origin-domain-version"};
    for (unsigned component = 0; component < std::size(receipt_names); ++component) {
        InvalidScopeMutation(input, receipt_names[component], [component](auto& plan) {
            auto& receipt = FirstProbe(plan)->steps.front().receipt;
            auto& origin = receipt.origin;
            switch (component) {
                case 0: receipt.error_code = Code::ERR_WORLD_MUTATION_CONFLICT; break;
                case 1: ++receipt.action_id; break;
                case 2: ++receipt.revision; break;
                case 3: ++receipt.time; break;
                case 4: receipt.state = ActionState::FAILED; break;
                case 5: receipt.effects_applied = false; break;
                case 6: receipt.rule_source.id += "-other"; break;
                case 7: ++receipt.rule_source.version; break;
                case 8: ++receipt.rule_source.content_fingerprint; break;
                case 9: ++receipt.relation_effect_count; break;
                case 10: ++origin.address.world_id; break;
                case 11: ++origin.address.branch_id; break;
                case 12: ++origin.revision; break;
                case 13: ++origin.time; break;
                case 14: origin.kind = WorldEventKind::TIME_ADVANCED; break;
                case 15: origin.entity = {1}; break;
                case 16: ++origin.action_id; break;
                case 17: ++origin.rule_id; break;
                case 18: ++origin.time_domain; break;
                case 19: ++origin.definition_version; break;
                case 20: ++origin.time_domain_version; break;
            }
        });
    }
    for (const auto& sample : fixed::samples) {
        WorldMigrationPlan original, projection;
        Result(WorldMigrationPlanCodec::Decode(sample.plan, &original), Code::SUCCESS, "完整批准计划解码");
        Result(WorldMigrationPlanCodec::Decode(sample.scope, &projection), Code::SUCCESS, "独立完整范围投影解码");
        if (!original.HasValue() || !projection.HasValue()) continue;
        const auto& document = *original.Describe();
        const auto& scoped = *projection.Describe();
        Check(document.declaration_evolution == scoped.declaration_evolution && document.old_rules == scoped.old_rules &&
            document.pending == scoped.pending && document.source_bytes == scoped.source_bytes,
            "决定与执行别名排除保持全部内容来源及源WLC绑定");
        Check(document.queries.size() == scoped.queries.size(), "完整范围保留全部typed查询");
        for (std::size_t i = 0; i < document.queries.size() && i < scoped.queries.size(); ++i)
            Check(document.queries[i].subject == scoped.queries[i].subject,
                "每个typed payload的selector、完整回执及内WLC绑定均原样保留");
    }
}

void ScopeSensitivity() {
    stage = "scope-sensitivity";
    Fixture input(0);
    if (!input.ready) return;
    ScopeMutation(input, "scope/manual-reason", [](auto& plan) { plan.manual_items.front().reason += "补充原因"; });
    ScopeMutation(input, "scope/manual-role", [](auto& plan) { plan.manual_items.front().responsible_role.name += "-changed"; });
    ScopeMutation(input, "scope/source-target-family-meaning", [](auto& plan) {
        const auto& declaration = plan.declaration_evolution->source_options.types.begin()->second;
        const auto meaning = declaration.meaning + "-source";
        ChangeFamilyMeaning(plan, declaration.key.type_id, meaning);
    });
    ScopeMutation(input, "scope/source-options-only", [](auto& plan) {
        ++plan.declaration_evolution->source_options.limits.source.content_fingerprint;
        SyncOptionsQueries(plan);
    });
    static constexpr std::string_view declaration_stages[] = {
        "scope/type-family-meaning", "scope/target-only-fingerprint", "scope/type-family-role", "scope/target-only-unit"
    };
    for (unsigned part = 0; part < 4; ++part) {
        ScopeMutation(input, declaration_stages[part], [part](auto& plan) {
            auto& declaration = plan.declaration_evolution->target_options.types.rbegin()->second;
            if (part == 0) {
                const auto meaning = declaration.meaning + "-target";
                ChangeFamilyMeaning(plan, declaration.key.type_id, meaning);
            } else if (part == 1) ++declaration.source.content_fingerprint;
            else if (part == 2) {
                const auto& role = declaration.roles.front();
                const auto meaning = role.meaning + "-role";
                ChangeFamilyRoleMeaning(plan, declaration.key.type_id, role.role_id, meaning);
            } else declaration.attributes.begin()->second.unit += "-unit";
            SyncOptionsQueries(plan);
        });
    }
    ScopeMutation(input, "scope/target-limits", [](auto& plan) {
        auto& limits = plan.declaration_evolution->target_options.limits;
        ++limits.source.version; ++limits.max_facts;
        SyncOptionsQueries(plan);
    });
    ScopeMutation(input, "scope/source-dispatch", [](auto& plan) {
        plan.declaration_evolution->source_dispatch.value = WorldActionDispatchPolicy::EXACT_ACTION;
    });
    ScopeMutation(input, "scope/target-default", [](auto& plan) {
        ++plan.declaration_evolution->target_defaults.front().source.content_fingerprint;
    });
    ScopeMutation(input, "scope/exact-active-source", [](auto& plan) { ReplaceExactSource(plan); });
    ScopeMutation(input, "scope/nonalias-query-sha", [](auto& plan) {
        const auto& decision = *plan.manual_items.front().decision;
        for (auto& query : plan.queries) if (!LogicalEqual(query.reference, decision)) {
            query.reference.spec_sha256.bytes.front() ^= 1; return;
        }
    });
    ScopeMutation(input, "scope/typed-field-query", [](auto& plan) {
        for (auto& field : plan.fields) if (field.target && field.target->field_id == 1) {
            field.target_value = PropertyValue(i64{51});
            for (auto& query : plan.queries)
                if (auto* expected = std::get_if<WorldMigrationFieldExpectation>(&query.subject))
                    if (expected->boundary == WorldMigrationQueryBoundary::TARGET_FIRST && expected->field == *field.target)
                        expected->expected = *field.target_value;
        }
    });
    ScopeMutation(input, "scope/all-probe-base-sha", [](auto& plan) {
        for (auto& query : plan.queries)
            if (auto* active = std::get_if<WorldMigrationActiveExpectation>(&query.subject))
                active->expected.base_checkpoint_sha256.bytes.front() ^= 1;
    });
    ScopeMutation(input, "scope/probe-after-bytes", [](auto& plan) { ++FirstProbe(plan)->steps.back().after_checkpoint_bytes; });
    ScopeMutation(input, "scope/probe-after-sha", [](auto& plan) {
        FirstProbe(plan)->steps.back().after_checkpoint_sha256.bytes.front() ^= 1;
    });
    ScopeMutation(input, "scope/complete-receipt-reason", [](auto& plan) { FirstProbe(plan)->steps.back().receipt.reason += "补充回执"; });
    ScopeMutation(input, "scope/complete-receipt-derived-events", [](auto& plan) {
        ++FirstProbe(plan)->steps.back().receipt.derived_event_count;
    });
    ScopeMutation(input, "scope/complete-receipt-relation-identity", [](auto& plan) {
        auto& changes = FirstProbe(plan)->steps.back().receipt.relation_changes;
        Check(!changes.empty(), "探针回执含真实非空关系效果");
        if (!changes.empty()) ++changes.front().identity.value;
    });
    ScopeMutation(input, "scope/complete-receipt-contribution", [](auto& plan) {
        auto& contributions = FirstProbe(plan)->steps.back().receipt.relation_contributions;
        Check(!contributions.empty(), "探针回执含真实非空贡献目录");
        if (!contributions.empty()) {
            contributions.front().role = RelationEvaluatorRole::COMPANION;
            contributions.front().evaluator_index = 1;
        }
    });
    ScopeMutation(input, "scope/complete-receipt-reaction", [](auto& plan) {
        auto& receipt = FirstProbe(plan)->steps.back().receipt;
        Check(!receipt.relation_contributions.empty(), "反应扰动有真实贡献条目");
        receipt.reaction_rounds = 1;
        if (!receipt.relation_contributions.empty()) {
            receipt.relation_contributions.front().role = RelationEvaluatorRole::REACTION;
            receipt.relation_contributions.front().round = 1;
        }
    });
    ScopeMutation(input, "scope/probe-after-time", [](auto& plan) {
        auto& step = FirstProbe(plan)->steps.back();
        ++step.after_context.time;
        step.receipt.time = step.after_context.time;
        step.receipt.origin.time = step.after_context.time;
    });
    ScopeMutation(input, "scope/all-five-alias-sha", [](auto& plan) {
        const auto original = *plan.manual_items.front().decision;
        std::size_t aliases = 0;
        ExecutionReferences(plan, [&](auto& reference) { if (LogicalEqual(reference, original)) ++aliases; });
        Check(aliases == 5, "夹具确有converter recovery双转换及query五个执行别名");
        auto changed = original; changed.spec_sha256.bytes.front() ^= 1;
        ReplaceDecisionReference(plan, changed);
    }, true);
    ScopeMutation(input, "scope/alias-key", [](auto& plan) {
        auto changed = *plan.manual_items.front().decision; changed.key.name += "-renamed";
        ReplaceDecisionReference(plan, changed);
        std::sort(plan.queries.begin(), plan.queries.end(), [](const auto& first, const auto& second) {
            return std::tie(first.reference.key.scope, first.reference.key.name) <
                std::tie(second.reference.key.scope, second.reference.key.name);
        });
    });
    ScopeMutation(input, "scope/alias-version", [](auto& plan) {
        auto changed = *plan.manual_items.front().decision; ++changed.version; ReplaceDecisionReference(plan, changed);
    });
    InvalidScopeMutation(input, "scope/target-dispatch-invalid", [](auto& plan) {
        plan.declaration_evolution->target_dispatch.value = WorldActionDispatchPolicy::DEFAULT_MATCH;
    });
    InvalidScopeMutation(input, "scope/isolated-exact-source", [](auto& plan) {
        ++plan.declaration_evolution->exact_active_policies.front().source.content_fingerprint;
    });
    InvalidScopeMutation(input, "scope/isolated-query-declaration", [](auto& plan) {
        for (auto& query : plan.queries)
            if (auto* declaration = std::get_if<WorldMigrationDeclarationExpectation>(&query.subject))
                if (declaration->expected) { declaration->expected->meaning += "-inconsistent"; return; }
    });
    InvalidScopeMutation(input, "scope/isolated-probe-base", [](auto& plan) {
        FirstProbe(plan)->base_checkpoint_sha256.bytes.front() ^= 1;
    });
    InvalidScopeMutation(input, "scope/isolated-receipt-origin", [](auto& plan) {
        ++FirstProbe(plan)->steps.back().receipt.origin.time;
    });
    InvalidScopeMutation(input, "scope/isolated-contribution-range", [](auto& plan) {
        ++FirstProbe(plan)->steps.back().receipt.relation_contributions.front().effect_begin;
    });
    InvalidScopeMutation(input, "scope/missing-declaration-preserved", [](auto& plan) {
        plan.queries.erase(std::remove_if(plan.queries.begin(), plan.queries.end(), [](const auto& query) {
            return std::holds_alternative<WorldMigrationDeclarationPreservedState>(query.subject);
        }), plan.queries.end());
    });
    auto multiple = *input.plan.Describe();
    auto second_item = multiple.manual_items.front();
    second_item.key.name += "-second";
    second_item.decision->key.name += "-independent";
    multiple.manual_items.push_back(second_item);
    std::sort(multiple.manual_items.begin(), multiple.manual_items.end(), [](const auto& first, const auto& second) {
        return std::tie(first.key.scope, first.key.name) < std::tie(second.key.scope, second.key.name);
    });
    SHA256::Digest first, second;
    stage = "scope/all-manual-decisions";
    Result(WorldMigrationDecisionCodec::ComputePlanScope(multiple, &first), Code::SUCCESS, "两项目完整范围控制");
    for (auto& item : multiple.manual_items) if (item.decision->key == second_item.decision->key) {
        item.decision->key.name += "-other"; ++item.decision->version;
        item.decision->spec_sha256.bytes.front() ^= 1;
    }
    const auto before = multiple;
    Result(WorldMigrationDecisionCodec::ComputePlanScope(multiple, &second), Code::SUCCESS, "第二个非别名决定全字段扰动");
    Check(first == second && multiple == before, "全部人工决定完整引用排除且输入保持");
}

u64 IndependentFNV(std::span<const u8> bytes) {
    u64 hash = 14695981039346656037ull;
    for (const auto byte : bytes) { hash ^= byte; hash *= 1099511628211ull; }
    return hash;
}
void Put(std::vector<u8>& bytes, std::size_t offset, u64 value, unsigned width) {
    for (unsigned index = 0; index < width; ++index) bytes.at(offset + index) = static_cast<u8>(value >> (index * 8));
}
void Reframe(std::vector<u8>& bytes) {
    Put(bytes, 8, bytes.size() - 24, 8);
    Put(bytes, 16, IndependentFNV(std::span<const u8>(bytes).subspan(24)), 8);
}
void DecodeRejected(std::span<const u8> invalid, Code expected, const Fixture& input,
    const WorldMigrationCodecOptions& options = {}) {
    WorldMigrationDecision output;
    Result(WorldMigrationDecisionCodec::Decode(input.bytes.decision, &output), Code::SUCCESS, "失败检查前旧输出为完整非空WMD2");
    if (!output.HasValue()) return;
    const auto saved = *output.Describe();
    const auto* pointer = output.Describe();
    const auto* conditions_pointer = output.Describe()->conditions.data();
    const auto* reason_pointer = output.Describe()->item.reason.data();
    const auto invalid_sha = SHA256::Hash(invalid);
    Result(WorldMigrationDecisionCodec::Decode(invalid, &output, nullptr, options), expected, "非法或超限原件具体拒绝原因");
    Check(output.HasValue() && *output.Describe() == saved && output.Describe() == pointer &&
        output.Describe()->conditions.data() == conditions_pointer && output.Describe()->item.reason.data() == reason_pointer &&
        SHA256::Hash(invalid) == invalid_sha, "拒绝保持完整非空旧决定及借用和完整输入");
    Result(WorldMigrationDecisionCodec::Decode(input.bytes.decision, &output), Code::SUCCESS, "拒绝后同旧输出对象立即合法重试");
    Check(output.HasValue() && *output.Describe() == *input.decision.Describe(), "重试交付完整合法决定");
}

template<class Document>
void TailVersions(const Document& original, const Fixture& input) {
    if constexpr (requires(Document value) { value.plan_schema_version; value.scope_policy_version; }) {
        stage = "public-version-contract";
        Document defaults;
        Check(defaults.schema_version == 1 && defaults.plan_schema_version == 1 && defaults.scope_policy_version == 1 &&
            kWorldMigrationDecisionSchemaVersion == 1, "默认schema1及尾版本兼容保持");
        Check(original.schema_version == 2 && original.plan_schema_version == 2 && original.scope_policy_version == 2,
            "WMD2明确持有plan2与scope2");
        for (const bool plan_version : {false, true}) for (const u32 version : {1u, 3u}) {
            auto invalid = original;
            if (plan_version) invalid.plan_schema_version = version; else invalid.scope_policy_version = version;
            const auto before = invalid;
            std::vector<u8> output{9, 7, 5, 3};
            const auto saved = output; const auto* pointer = output.data();
            Result(WorldMigrationDecisionCodec::CheckDocument(invalid), Code::ERR_WORLD_MIGRATION_VERSION,
                "文档尾版本错配或未知拒绝");
            Result(WorldMigrationDecisionCodec::Encode(invalid, &output), Code::ERR_WORLD_MIGRATION_VERSION,
                "编码尾版本错配或未知拒绝");
            Check(invalid == before && output == saved && output.data() == pointer, "版本拒绝保护完整输入和旧字节");
            Result(WorldMigrationDecisionCodec::Encode(original, &output), Code::SUCCESS, "版本拒绝后同字节对象立即合法重试");
            Check(Equal(output, input.bytes.decision), "版本重试交付完整原件");
        }
        WorldMigrationDecision old;
        Result(WorldMigrationDecisionCodec::Decode(schema1_raw, &old), Code::SUCCESS, "旧固定原件加载用于配对拒绝");
        if (!old.HasValue()) return;
        Document invalid = *old.Describe();
        invalid.plan_schema_version = 2;
        Result(WorldMigrationDecisionCodec::CheckDocument(invalid), Code::ERR_WORLD_MIGRATION_VERSION,
            "schema1非默认plan尾版本拒绝");
        invalid = *old.Describe(); invalid.scope_policy_version = 2;
        Result(WorldMigrationDecisionCodec::CheckDocument(invalid), Code::ERR_WORLD_MIGRATION_VERSION,
            "schema1非默认scope尾版本拒绝");
        invalid = *old.Describe(); invalid.conditions = {original.conditions.back()};
        Check(invalid.conditions.front().index() == 2, "新kind3保持追加的第三variant序号");
        Result(WorldMigrationDecisionCodec::CheckDocument(invalid), Code::ERR_WORLD_MIGRATION_INVALID,
            "schema1新kind3沿旧未知条件拒绝政策");
        Result(WorldMigrationDecisionCodec::CheckApplicability(*old.Describe(), *input.plan.Describe(),
            input.plan.Describe()->manual_items.front(), *input.source.Checkpoint(), *input.target.Checkpoint()),
            Code::ERR_WORLD_MIGRATION_VERSION, "schema1决定和合法Plan2先按配对版本拒绝");
        auto old_plan = *input.plan.Describe();
        old_plan.schema_version = 1;
        old_plan.strategy = WorldMigrationStrategy::REL_VERSION_CHANGE;
        old_plan.declaration_evolution.reset();
        old_plan.queries.erase(std::remove_if(old_plan.queries.begin(), old_plan.queries.end(), [](const auto& query) {
            return !std::holds_alternative<WorldMigrationFieldExpectation>(query.subject) &&
                !std::holds_alternative<WorldMigrationPreservedState>(query.subject);
        }), old_plan.queries.end());
        Result(WorldMigrationPlanCodec::CheckDocument(old_plan), Code::SUCCESS, "相同Options完整Plan1配对拒绝控制");
        Result(WorldMigrationDecisionCodec::CheckApplicability(original, old_plan, old_plan.manual_items.front(),
            *input.source.Checkpoint(), *input.target.Checkpoint()), Code::ERR_WORLD_MIGRATION_VERSION,
            "WMD2及合法Plan1先按配对版本拒绝");
        Result(WorldMigrationDecisionCodec::CheckBinding(input.bytes.decision, old_plan, old_plan.manual_items.front(),
            *input.source.Checkpoint(), *input.target.Checkpoint()), Code::ERR_WORLD_MIGRATION_VERSION,
            "WMD2原字节及合法Plan1配对拒绝");
    } else Check(false, "公开文档应追加两个尾版本成员");
}

void WireAndVersions() {
    stage = "wire-and-versions";
    Fixture input(1);
    if (!input.ready) return;
    TailVersions(*input.decision.Describe(), input);
    for (std::size_t index = 0; index < 2; ++index) {
        Fixture truncated(index);
        if (!truncated.ready) continue;
        stage = "wire/every-truncation";
        for (std::size_t size = 0; size < truncated.bytes.decision.size(); ++size) {
            DecodeRejected(truncated.bytes.decision.first(size), Code::ERR_WORLD_MIGRATION_INVALID, truncated);
            if (size >= 24) {
                std::vector<u8> reframed(truncated.bytes.decision.begin(), truncated.bytes.decision.begin() + size);
                Reframe(reframed);
                DecodeRejected(reframed, Code::ERR_WORLD_MIGRATION_INVALID, truncated);
            }
        }
    }
    stage = "wire/trailing-byte";
    std::vector<u8> extra(input.bytes.decision.begin(), input.bytes.decision.end());
    extra.push_back(0); DecodeRejected(extra, Code::ERR_WORLD_MIGRATION_INVALID, input);
    Reframe(extra); DecodeRejected(extra, Code::ERR_WORLD_MIGRATION_INVALID, input);
    stage = "wire/version-pairs";
    for (const std::size_t offset : {std::size_t{4}, std::size_t{24}, std::size_t{28}, std::size_t{32}})
        for (const u32 version : {1u, 3u}) {
            std::vector<u8> invalid(input.bytes.decision.begin(), input.bytes.decision.end());
            Put(invalid, offset, version, 4); Reframe(invalid);
            DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_VERSION, input);
        }
    // 固定偏移来自独立样本offsets；改载荷后重算FNV，使检查抵达内部结构。
    for (const auto offset : {std::size_t{393}, std::size_t{402}, std::size_t{431}, std::size_t{432}, std::size_t{442}}) {
        stage = "wire/invalid-enum-presence-kind";
        std::vector<u8> invalid(input.bytes.decision.begin(), input.bytes.decision.end());
        invalid.at(offset) = 255; Reframe(invalid);
        DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_INVALID, input);
    }
    stage = "wire/duplicate-condition";
    std::vector<u8> invalid(input.bytes.decision.begin(), input.bytes.decision.end());
    invalid.at(442) = 2; Reframe(invalid); DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_INVALID, input);
    stage = "wire/out-of-order-condition";
    invalid.assign(input.bytes.decision.begin(), input.bytes.decision.end());
    std::swap(invalid.at(441), invalid.at(442)); Reframe(invalid);
    DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_INVALID, input);
    stage = "wire/count-capacity";
    invalid.assign(input.bytes.decision.begin(), input.bytes.decision.end());
    Put(invalid, 394, std::numeric_limits<u64>::max(), 8); Reframe(invalid);
    DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, input);
    stage = "wire/count-minimum-width";
    invalid.assign(input.bytes.decision.begin(), input.bytes.decision.end());
    Put(invalid, 394, 42, 8); Reframe(invalid);
    DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_INVALID, input);
    stage = "wire/reason-utf8-nul";
    for (const u8 byte : {u8{0}, u8{0xff}}) {
        invalid.assign(input.bytes.decision.begin(), input.bytes.decision.end());
        invalid.at(330) = byte; Reframe(invalid);
        DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_INVALID, input);
    }
    stage = "wire/checksum-length-magic";
    for (const std::size_t offset : {std::size_t{0}, std::size_t{8}, std::size_t{16}}) {
        invalid.assign(input.bytes.decision.begin(), input.bytes.decision.end());
        invalid.at(offset) ^= 1;
        DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_INVALID, input);
    }
    stage = "wire/schema1-kind3";
    invalid = schema1_raw; invalid.back() = 3; Reframe(invalid);
    DecodeRejected(invalid, Code::ERR_WORLD_MIGRATION_INVALID, input);
}

void Capacities() {
    for (std::size_t index = 0; index < 2; ++index) {
        stage = "capacity";
        Fixture input(index);
        if (!input.ready) continue;
        for (unsigned budget = 0; budget < 3; ++budget) {
            WorldMigrationCodecOptions exact;
            if (budget == 0) exact.max_payload_bytes = input.bytes.decision.size() - 24;
            else if (budget == 1) exact.max_total_entries = input.bytes.decision_entries;
            else exact.max_description_bytes = input.decision.Describe()->item.reason.size();
            Result(WorldMigrationDecisionCodec::CheckDocument(*input.decision.Describe(), nullptr, exact), Code::SUCCESS,
                "决定载荷共享条目或说明恰限校验");
            std::vector<u8> output{2, 4, 6};
            Result(WorldMigrationDecisionCodec::Encode(*input.decision.Describe(), &output, nullptr, exact), Code::SUCCESS,
                "决定额度恰限规范编码");
            Check(Equal(output, input.bytes.decision), "决定额度恰限交付完整原件");
            WorldMigrationDecision decoded;
            Result(WorldMigrationDecisionCodec::Decode(input.bytes.decision, &decoded, nullptr, exact), Code::SUCCESS,
                "决定额度恰限完整解码");
            Check(decoded.HasValue() && *decoded.Describe() == *input.decision.Describe(), "决定恰限完整内容一致");
            auto short_budget = exact;
            if (budget == 0) --short_budget.max_payload_bytes;
            else if (budget == 1) --short_budget.max_total_entries;
            else --short_budget.max_description_bytes;
            const auto saved = output; const auto* pointer = output.data();
            Result(WorldMigrationDecisionCodec::CheckDocument(*input.decision.Describe(), nullptr, short_budget),
                Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "决定额度少一文档拒绝");
            Result(WorldMigrationDecisionCodec::Encode(*input.decision.Describe(), &output, nullptr, short_budget),
                Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "决定额度少一编码拒绝");
            Check(output == saved && output.data() == pointer, "编码超限完整旧字节及借用保持");
            DecodeRejected(input.bytes.decision, Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, input, short_budget);
            Result(WorldMigrationDecisionCodec::Encode(*input.decision.Describe(), &output, nullptr, exact), Code::SUCCESS,
                "超限后同字节对象及合法恰限立即重试");
            Check(Equal(output, input.bytes.decision), "恰限重试完整原件保持");
        }
        for (unsigned budget = 0; budget < 2; ++budget) {
            WorldMigrationCodecOptions exact;
            if (budget == 0) exact.max_payload_bytes = input.bytes.plan.size();
            else exact.max_total_entries = input.bytes.plan_entries;
            Result(WorldMigrationPlanCodec::CheckDocument(*input.plan.Describe(), nullptr, exact), Code::SUCCESS,
                "完整无外头Plan2在原字节及共同条目恰限合法");
            auto digest = SHA256::Hash("scope capacity sentinel");
            Result(WorldMigrationDecisionCodec::ComputePlanScope(*input.plan.Describe(), &digest, nullptr, exact), Code::SUCCESS,
                "完整原计划独立共享计量恰限scope");
            Check(digest == SHA256::Hash(input.bytes.scope), "scope恰限仍是完整投影");
            const auto saved = digest;
            auto short_budget = exact;
            if (budget == 0) --short_budget.max_payload_bytes; else --short_budget.max_total_entries;
            Result(WorldMigrationPlanCodec::CheckDocument(*input.plan.Describe(), nullptr, short_budget),
                Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "完整原计划字节或共同条目少一拒绝");
            Result(WorldMigrationDecisionCodec::ComputePlanScope(*input.plan.Describe(), &digest, nullptr, short_budget),
                Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "完整原计划少一先拒绝scope");
            Check(digest == saved, "scope超限保护非空旧摘要");
            Result(WorldMigrationDecisionCodec::ComputePlanScope(*input.plan.Describe(), &digest, nullptr, exact), Code::SUCCESS,
                "scope超限后同对象立即恰限重试");
            Check(digest == SHA256::Hash(input.bytes.scope), "scope重试交付完整投影");
        }
    }
}

void ActualFailures() {
    for (std::size_t index = 0; index < 2; ++index) {
        stage = "actual-failures";
        Fixture input(index);
        if (!input.ready) continue;
        const auto& plan = *input.plan.Describe();
        const auto& decision = *input.decision.Describe();
        const auto& item = plan.manual_items.front();
        auto source = *input.source.Checkpoint(), target = *input.target.Checkpoint();
        source.schema_version = std::numeric_limits<u32>::max();
        Result(WorldMigrationDecisionCodec::CheckApplicability(decision, plan, item, source, target),
            Code::ERR_WORLD_CHECKPOINT_VERSION, "实际来源检查点具体VERSION错误保留");
        Result(WorldMigrationDecisionCodec::CheckBinding(input.bytes.decision, plan, item, source, target),
            Code::ERR_WORLD_CHECKPOINT_VERSION, "原字节绑定传播实际来源具体错误");
        source = *input.source.Checkpoint(); target.schema_version = std::numeric_limits<u32>::max();
        Result(WorldMigrationDecisionCodec::CheckApplicability(decision, plan, item, source, target),
            Code::ERR_WORLD_CHECKPOINT_VERSION, "实际目标检查点具体VERSION错误保留");
        Result(WorldMigrationDecisionCodec::CheckBinding(input.bytes.decision, plan, item, source, target),
            Code::ERR_WORLD_CHECKPOINT_VERSION, "原字节绑定传播实际目标具体错误");
        target = *input.target.Checkpoint();
        auto absent = item; absent.responsible_role.name += "-different";
        Result(WorldMigrationDecisionCodec::CheckApplicability(decision, plan, absent, source, target),
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "项目必须完整存在于计划不能只按key匹配");
        auto changed_plan = plan;
        changed_plan.manual_items.front().reason += "改变";
        Result(WorldMigrationDecisionCodec::CheckBinding(input.bytes.decision, changed_plan, changed_plan.manual_items.front(), source, target),
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "人工项目原因变化拒绝旧原件");
        auto changed_decision = decision;
        std::get<WorldMigrationDecisionSourceField>(changed_decision.conditions.front()).expected = PropertyValue(i64{6});
        std::vector<u8> changed_bytes;
        Result(WorldMigrationDecisionCodec::Encode(changed_decision, &changed_bytes), Code::SUCCESS, "真实条件失败仍为合法WMD2");
        changed_plan = plan;
        auto reference = *changed_plan.manual_items.front().decision;
        reference.spec_sha256 = SHA256::Hash(changed_bytes); ReplaceDecisionReference(changed_plan, reference);
        Result(WorldMigrationDecisionCodec::CheckApplicability(changed_decision, changed_plan, changed_plan.manual_items.front(), source, target),
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "规范SHA和范围匹配后真实来源字段条件失败");
        Result(WorldMigrationDecisionCodec::CheckBinding(changed_bytes, changed_plan, changed_plan.manual_items.front(), source, target),
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "实际改后原件SHA匹配仍须核真实字段条件");
        auto& action = target.actions.begin()->second;
        action.reason += "历史改变";
        action.phases.back().reason = action.reason;
        for (auto& entry : target.receipts)
            if (entry.second.receipt.action_id == action.action_id &&
                entry.second.receipt.revision == action.phases.back().revision)
                entry.second.receipt.reason = action.reason;
        Result(WorldRuntime::CheckCheckpoint(target), Code::SUCCESS, "改变后的历史仍是完整合法检查点");
        Result(WorldMigrationDecisionCodec::CheckBinding(input.bytes.decision, plan, item, source, target),
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "声明保留不得遗漏完整非空行动历史");
        target = *input.target.Checkpoint();
        Result(WorldMigrationDecisionCodec::CheckBinding(input.bytes.decision, plan, item, source, target),
            Code::SUCCESS, "真实条件及检查点拒绝后立即合法重试");
        Check(plan == *input.plan.Describe() && decision == *input.decision.Describe() &&
            source == *input.source.Checkpoint() && target == *input.target.Checkpoint(), "真实拒绝路径保护原完整输入");
    }
}

void ValueAndBoundaryCompatibility() {
    stage = "value-and-boundary-compatibility";
    Fixture input(1);
    if (!input.ready) return;
    Check(input.decision.Describe()->source_context.time < 0 && input.decision.Describe()->target_context.time < 0,
        "完整独立样本保持合法负时刻");
    auto document = *input.decision.Describe();
    document.source_context.revision = 0;
    document.target_context.revision = 0;
    auto& condition = std::get<WorldMigrationDecisionSourceField>(document.conditions.front());
    condition.field.field_id = 0;
    const PropertyValue values[] = {PropertyValue(std::string("\0\xff", 2)),
        PropertyValue(f64{0.0}), PropertyValue(f64{-0.0})};
    for (const auto& value : values) {
        condition.expected = value;
        const auto before = document;
        Result(WorldMigrationDecisionCodec::CheckDocument(document), Code::SUCCESS, "字段0修订0及合法TEXT REAL保持");
        std::vector<u8> bytes{2, 7, 1};
        Result(WorldMigrationDecisionCodec::Encode(document, &bytes), Code::SUCCESS, "边界及值规范编码成功");
        WorldMigrationDecision decoded;
        Result(WorldMigrationDecisionCodec::Decode(bytes, &decoded), Code::SUCCESS, "边界及值完整解码成功");
        Check(decoded.HasValue() && *decoded.Describe() == before && document == before,
            "合法边界及完整值往返且输入保持");
        if (!decoded.HasValue()) continue;
        const auto& after = *std::get<WorldMigrationDecisionSourceField>(decoded.Describe()->conditions.front()).expected;
        if (value.Kind() == PropertyValueKind::REAL)
            Check(std::bit_cast<u64>(std::get<f64>(after.StorageValue())) ==
                std::bit_cast<u64>(std::get<f64>(value.StorageValue())), "REAL正负零完整位表示保持");
        else Check(std::get<std::string>(after.StorageValue()) == std::string("\0\xff", 2), "TEXT任意原字节保持");
        std::vector<u8> canonical;
        Check(WorldMigrationDecisionCodec::Encode(*decoded.Describe(), &canonical) == Code::SUCCESS && Equal(canonical, bytes),
            "边界及值规范字节往返一致");
    }
    for (const f64 value : {std::numeric_limits<f64>::infinity(), std::numeric_limits<f64>::quiet_NaN()}) {
        condition.expected = PropertyValue(value);
        std::vector<u8> output{8, 6, 4, 2};
        const auto saved = output; const auto* pointer = output.data();
        Result(WorldMigrationDecisionCodec::CheckDocument(document), Code::ERR_WORLD_MIGRATION_INVALID,
            "决定条件非有限REAL拒绝");
        Result(WorldMigrationDecisionCodec::Encode(document, &output), Code::ERR_WORLD_MIGRATION_INVALID,
            "非有限REAL不能编码成合法决定");
        Check(output == saved && output.data() == pointer, "非有限值拒绝保护完整旧字节及借用");
    }
}

} // namespace

int main() {
    Schema1Bytes();
    Scope2();
    Schema2Bytes();
    ActualBinding();
    ScopeSensitivity();
    ProbeComponentSensitivity();
    WireAndVersions();
    Capacities();
    ActualFailures();
    ValueAndBoundaryCompatibility();
    std::printf("status=%s checks=%u failures=%u\n", failures == 0 ? "passed" : "failed", checks, failures);
    return failures == 0 ? 0 : 1;
}
