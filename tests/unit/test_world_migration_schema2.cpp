#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/independent_sha256.hpp"
#include "../support/world_migration_execution_fixtures.hpp"
#include "../support/world_migration_execution_schema2_fixtures.hpp"
#include "../support/world_migration_schema2_invalid.hpp"
#include "../support/world_migration_schema1_golden.hpp"
#include "../support/world_migration_schema2_golden.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace golden = worldloom::tests::world_migration_schema2_golden;
namespace legacy = worldloom::tests::world_migration_schema1_golden;
unsigned checks = 0, failures = 0;
void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", reason); }
}
bool Equal(std::span<const u8> a, std::span<const u8> b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

using Code = ErrorCode;
namespace invalid = worldloom::tests::world_migration_schema2_invalid;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
const char* stage = "initial";
void Result(Code actual, Code expected, const char* reason) {
    if (actual != expected) std::fprintf(stderr, "stage=%s expected=%u actual=%u\n", stage,
        static_cast<unsigned>(expected), static_cast<unsigned>(actual));
    Check(actual == expected, reason);
}
WorldMigrationReference Reference(const char* name) {
    WorldMigrationReference result;
    result.key = {1, "s", name}; result.version = 1;
    result.spec_sha256 = SHA256::Hash("schema2-codec:" + std::string(name) + "@1");
    return result;
}
RelationOptions FullOptions(bool evolved) {
    RelationOptions options;
    options.limits = {1, {"L", evolved ? 2u : 1u, evolved ? 1011u : 1010u}, 2, 2,
        evolved ? 8u : 4u, 2, evolved ? 2u : 1u, 4};
    RelationTypeDefinition definition;
    definition.key = {100, 1}; definition.meaning = "x"; definition.source = {"x", 1, 101};
    definition.roles = {{2, "b", 1, 1, false}, {1, "a", 0, 1, false}};
    definition.attributes.emplace(8, RelationAttributeDefinition{8, PropertyValueKind::SIGNED_INTEGER, true,
        "m", std::string("\0\xff", 2)});
    options.types.emplace(definition.key, definition);
    if (evolved) {
        definition.key.version = 2; definition.source = {"x", 2, 102};
        definition.attributes.emplace(9, RelationAttributeDefinition{9, PropertyValueKind::BOOLEAN, false, "n", ""});
        options.types.emplace(definition.key, definition);
    }
    return options;
}
// 期望来自独立字段事实和完整检查点原文；每个场景都从同一个目标首边界开始。
WorldMigrationActiveProbeResult FullProbe(bool evolved, WorldMigrationProbeScenario scenario) {
    const auto& oracle = golden::samples[evolved ? 0 : 1];
    WorldMigrationActiveProbeResult probe;
    probe.scenario = scenario; probe.action = {{1201, 4}, 1}; probe.rule_id = 11;
    probe.rule_source = {"r", 1, 201};
    const auto base_checkpoint = evolved ? std::span<const u8>(golden::kSample0_target)
        : std::span<const u8>(golden::kSample1_target);
    probe.base_checkpoint_bytes = base_checkpoint.size();
    probe.base_checkpoint_sha256 = worldloom::tests::IndependentSHA256(base_checkpoint);
    const unsigned first = scenario == WorldMigrationProbeScenario::CONTINUE ? 0 :
        scenario == WorldMigrationProbeScenario::COMPLETE ? 1 : 3;
    const unsigned count = scenario == WorldMigrationProbeScenario::COMPLETE ? 2 : 1;
    for (unsigned i = 0; i < count; ++i) {
        WorldMigrationActiveProbeStep step;
        step.requested_state = scenario == WorldMigrationProbeScenario::CANCEL ? ActionState::CANCELLED :
            i == 1 ? ActionState::COMPLETED : ActionState::RUNNING;
        if (scenario != WorldMigrationProbeScenario::CONTINUE) step.requested_time = -16 + static_cast<WorldTime>(i);
        const auto time = step.requested_time.value_or(-17);
        step.after_context = {3, WorldRuntimeProfile::RELATIONS, {1201, 4}, 9, 3, 3, 3u + i, time};
        const auto after_checkpoint = oracle.probe_checkpoints[first + i];
        step.after_checkpoint_bytes = after_checkpoint.size();
        step.after_checkpoint_sha256 = worldloom::tests::IndependentSHA256(after_checkpoint);
        auto& receipt = step.receipt;
        receipt.action_id = 1; receipt.revision = 3 + i; receipt.time = time;
        receipt.state = step.requested_state; receipt.effects_applied = true;
        receipt.reason = std::string("r\0\xff", 3); receipt.rule_source = {"r", 1, 201};
        receipt.relation_effect_count = 1;
        receipt.relation_changes = {{RelationEffectKind::CREATE, {1u + i}}};
        receipt.relation_contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 1}};
        auto& origin = receipt.origin;
        origin.address = {1201, 4}; origin.event_id = 3 + i; origin.revision = 3 + i; origin.time = time;
        origin.kind = WorldEventKind::ACTION_COMMITTED; origin.action_id = 1; origin.rule_id = 11;
        origin.time_domain = 9; origin.definition_version = 3; origin.time_domain_version = 3;
        probe.steps.push_back(step);
    }
    return probe;
}
WorldMigrationPlanDocument FullPlan(bool evolved) {
    WorldMigrationPlanDocument plan;
    plan.schema_version = 2; plan.key = {1, "s", "p"}; plan.version = 1;
    plan.strategy = WorldMigrationStrategy::REL_DECLARATION_EVOLUTION;
    plan.source_key = {1, "s", "a"}; plan.target_key = {1, "s", "z"};
    plan.source_context = {3, WorldRuntimeProfile::RELATIONS, {1201, 4}, 9, 2, 3, 2, -17};
    plan.target_context = {3, WorldRuntimeProfile::RELATIONS, {1201, 4}, 9, 3, 3, 2, -17};
    const auto source_bytes = evolved ? std::span<const u8>(golden::kSample0_source)
        : std::span<const u8>(golden::kSample1_source);
    const auto source_sha = worldloom::tests::IndependentSHA256(source_bytes);
    plan.source_bytes = WorldMigrationByteBindings{
        source_bytes.size(), source_bytes.size(), source_bytes.size(), source_sha, source_sha, source_sha};
    plan.converter = Reference("c"); plan.recovery = Reference("r");
    plan.entities = {{{{1201, 4}, 41}, {{1201, 4}, 41}}};
    for (u32 id = 0; id < 2; ++id) {
        WorldMigrationFieldMapping field;
        field.source = field.target = WorldMigrationFieldSelector{{{1201, 4}, 41}, id};
        field.source_value = field.target_value = PropertyValue(i64{id == 0 ? 14 : 5});
        field.meaning_before = field.meaning_after = "m";
        plan.fields.push_back(field);
    }
    plan.old_rules = {{11, {"r", 1, 201}}};
    plan.pending = {{{{1201, 4}, 1}, ActionState::PREPARED, 2, -17, {"r", 1, 201}}};
    WorldMigrationDeclarationEvolution evolution;
    evolution.source_options = FullOptions(false); evolution.target_options = FullOptions(evolved);
    evolution.source_dispatch = {1, evolved ? WorldActionDispatchPolicy::DEFAULT_MATCH : WorldActionDispatchPolicy::EXACT_ACTION};
    evolution.target_dispatch = {1, WorldActionDispatchPolicy::EXACT_ACTION};
    evolution.target_defaults = {{11, {"r", 2, 202}}};
    evolution.exact_active_policies = {{{{1201, 4}, 1}, 11, {"r", 1, 201}, WorldMigrationActivePolicy::KEEP}};
    plan.declaration_evolution = evolution;
    plan.queries.push_back({Reference("q01"), WorldMigrationFieldExpectation{WorldMigrationQueryBoundary::TARGET_FIRST,
        {{{1201, 4}, 41}, 0}, PropertyValue(i64{14})}});
    plan.queries.push_back({Reference("q02"), WorldMigrationDeclarationExpectation{WorldMigrationQueryBoundary::SOURCE_CAPTURE,
        {100, 2}, std::nullopt}});
    WorldMigrationDeclarationExpectation declaration{WorldMigrationQueryBoundary::TARGET_FIRST, {100, 2}, std::nullopt};
    if (evolved) declaration.expected = evolution.target_options.types.at({100, 2});
    plan.queries.push_back({Reference("q03"), declaration});
    plan.queries.push_back({Reference("q04"), WorldMigrationLimitsExpectation{WorldMigrationQueryBoundary::TARGET_FIRST,
        evolution.target_options.limits}});
    plan.queries.push_back({Reference("q05"), WorldMigrationDeclarationPreservedState{}});
    plan.queries.push_back({Reference("q06"), WorldMigrationActiveExpectation{FullProbe(evolved, WorldMigrationProbeScenario::CONTINUE)}});
    plan.queries.push_back({Reference("q07"), WorldMigrationActiveExpectation{FullProbe(evolved, WorldMigrationProbeScenario::COMPLETE)}});
    plan.queries.push_back({Reference("q08"), WorldMigrationActiveExpectation{FullProbe(evolved, WorldMigrationProbeScenario::CANCEL)}});
    if (!evolved) plan.queries.push_back({Reference("q09"), WorldMigrationPreservedState{}});
    return WorldMigrationPlanDocument(plan);
}
void IndependentFields(const golden::Sample& sample, const WorldMigrationPlanDocument& plan) {
    if (&sample == &golden::samples[0] || &sample == &golden::samples[1]) {
        const bool evolved = &sample == &golden::samples[0];
        const auto exact = FullPlan(evolved);
        Check(plan == exact, "完整计划与独立逐字段期望及活动探针摘要一致");
        auto corrupted = exact;
        auto* active = std::get_if<WorldMigrationActiveExpectation>(&corrupted.queries[5].subject);
        if (active != nullptr && !active->expected.steps.empty())
            active->expected.steps.front().after_checkpoint_sha256.bytes.front() ^= 1;
        Check(active != nullptr && corrupted != plan, "活动探针摘要单字节变化不能通过精确比较");
        Check(sample.entries == (evolved ? 49u : 40u) && sample.plan.size() == (evolved ? 3975u : 3710u),
            "两完整样本聚合条目与原文长度独立常量");
    } else {
        const auto index = static_cast<u64>(&sample - golden::samples - 2);
        Check(plan.source_context == WorldMigrationBoundaryContext{3, WorldRuntimeProfile::RELATIONS,
            {1301 + index, 1 + index}, 9, 2, 3, 0, -17} &&
            plan.target_context == WorldMigrationBoundaryContext{3, WorldRuntimeProfile::RELATIONS,
            {1301 + index, 1 + index}, 9, 3, 3, 0, -17}, "最小样本完整版本和发行上下文");
        Check(plan.entities.empty() && plan.fields.empty() && plan.losses.empty() && plan.old_rules.empty() &&
            plan.pending.empty() && plan.manual_items.empty(), "最小样本全部空状态段");
        const auto& e = *plan.declaration_evolution;
        Check(e.target_dispatch == WorldRuntimeDispatchPolicy{1, WorldActionDispatchPolicy::EXACT_ACTION} &&
            e.source_dispatch == WorldRuntimeDispatchPolicy{1, index == 1 || index == 3 ?
                WorldActionDispatchPolicy::EXACT_ACTION : WorldActionDispatchPolicy::DEFAULT_MATCH} &&
            e.target_defaults.empty() && e.exact_active_policies.empty(), "最小样本分派及默认活动政策");
    }
}


void ProtectPlan(const WorldMigrationPlan& plan, const WorldMigrationPlanDocument* address,
    const WorldMigrationPlanDocument& value) {
    Check(plan.Describe() == address && *plan.Describe() == value, "失败保持完整非空旧Plan与借用地址");
}
void ProtectLink(const WorldMigrationLink& link, const WorldMigrationLinkDocument* address,
    const WorldMigrationLinkDocument& value, const u8* bytes, std::span<const u8> original) {
    Check(link.Describe() == address && *link.Describe() == value && link.PlanBytes().data() == bytes &&
        Equal(link.PlanBytes(), original), "失败保持完整非空旧Link与借用计划地址");
}
void FiniteInputFailures(const golden::Sample& sample) {
    stage = "truncation-and-tail";
    WorldMigrationPlan plan;
    WorldMigrationLink link;
    if (WorldMigrationPlanCodec::Decode(sample.plan, &plan) != Code::SUCCESS ||
        WorldMigrationLinkCodec::Decode(sample.link, &link) != Code::SUCCESS) return;
    const auto* old_plan = plan.Describe(); const auto plan_value = *old_plan;
    const auto* old_link = link.Describe(); const auto link_value = *old_link;
    const auto* old_bytes = link.PlanBytes().data();
    const std::vector<u8> link_bytes(link.PlanBytes().begin(), link.PlanBytes().end());
    for (std::size_t n = 0; n < sample.plan.size(); ++n) {
        Check(WorldMigrationPlanCodec::Decode(sample.plan.first(n), &plan) != Code::SUCCESS,
            "计划每个严格前缀明确拒绝");
        ProtectPlan(plan, old_plan, plan_value);
    }
    for (std::size_t n = 0; n < sample.link.size(); ++n) {
        Check(WorldMigrationLinkCodec::Decode(sample.link.first(n), &link) != Code::SUCCESS,
            "关联每个严格前缀明确拒绝");
        ProtectLink(link, old_link, link_value, old_bytes, link_bytes);
    }
    for (unsigned n : {1u, 2u, 17u}) {
        std::vector<u8> extra(sample.plan.begin(), sample.plan.end()); extra.insert(extra.end(), n, 0);
        Result(WorldMigrationPlanCodec::Decode(extra, &plan), Code::ERR_WORLD_MIGRATION_INVALID, "计划多尾拒绝");
        ProtectPlan(plan, old_plan, plan_value);
        extra.assign(sample.link.begin(), sample.link.end()); extra.insert(extra.end(), n, 0xff);
        Result(WorldMigrationLinkCodec::Decode(extra, &link), Code::ERR_WORLD_MIGRATION_INVALID, "关联多尾拒绝");
        ProtectLink(link, old_link, link_value, old_bytes, link_bytes);
        const u64 length = extra.size() - kWorldMigrationLinkHeaderBytes;
        u64 checksum = 14695981039346656037ull;
        for (const auto byte : std::span<const u8>(extra).subspan(kWorldMigrationLinkHeaderBytes)) {
            checksum ^= byte; checksum *= 1099511628211ull;
        }
        for (unsigned i = 0; i < 8; ++i) {
            extra[8 + i] = static_cast<u8>(length >> (i * 8));
            extra[16 + i] = static_cast<u8>(checksum >> (i * 8));
        }
        Result(WorldMigrationLinkCodec::Decode(extra, &link), Code::ERR_WORLD_MIGRATION_INVALID,
            "外长度及校验有效时关联内载荷多尾仍拒绝");
        ProtectLink(link, old_link, link_value, old_bytes, link_bytes);
    }
    Result(WorldMigrationLinkCodec::Decode(link.PlanBytes(), &link), Code::ERR_WORLD_MIGRATION_INVALID,
        "失败输入借用同一旧Link原计划仍保护输出");
    ProtectLink(link, old_link, link_value, old_bytes, link_bytes);
    Result(WorldMigrationPlanCodec::Decode(link.PlanBytes(), &plan), Code::SUCCESS, "嵌入原计划可借用解码");
    Result(WorldMigrationLinkCodec::Decode(sample.link, &link), Code::SUCCESS, "截断拒绝后可重新使用输出");
}
void Corpus() {
    stage = "independent-invalid-corpus";
    WorldMigrationPlan plan; WorldMigrationLink link;
    if (WorldMigrationPlanCodec::Decode(legacy::samples[0].plan, &plan) != Code::SUCCESS ||
        WorldMigrationLinkCodec::Decode(legacy::samples[0].wlm1, &link) != Code::SUCCESS) return;
    const auto* old_plan = plan.Describe(); const auto plan_value = *old_plan;
    const auto* old_link = link.Describe(); const auto link_value = *old_link;
    const auto* old_bytes = link.PlanBytes().data();
    const std::vector<u8> link_bytes(link.PlanBytes().begin(), link.PlanBytes().end());
    unsigned rejected = 0;
    for (const auto& sample : invalid::cases) {
        std::printf("control=%.*s\n", static_cast<int>(sample.name.size()), sample.name.data());
        if (sample.expected == Code::SUCCESS) {
            WorldMigrationPlan positive; WorldMigrationLink association;
            Result(WorldMigrationPlanCodec::Decode(sample.plan, &positive), Code::SUCCESS, "独立旧格式控制计划合法");
            Result(WorldMigrationLinkCodec::Decode(sample.link, &association), Code::SUCCESS, "独立旧格式控制关联合法");
            std::vector<u8> bytes;
            if (positive.HasValue()) Check(WorldMigrationPlanCodec::Encode(*positive.Describe(), &bytes) == Code::SUCCESS &&
                Equal(bytes, sample.plan), "独立旧格式控制计划原文保持");
            if (association.HasValue()) Check(WorldMigrationLinkCodec::Encode(association, &bytes) == Code::SUCCESS &&
                Equal(bytes, sample.link), "独立旧格式控制关联原文保持");
            continue;
        }
        ++rejected;
        if (!sample.plan.empty()) {
            Result(WorldMigrationPlanCodec::Decode(sample.plan, &plan), sample.expected, "独立错误计划返回准确类别");
            ProtectPlan(plan, old_plan, plan_value);
        }
        Result(WorldMigrationLinkCodec::Decode(sample.link, &link), sample.expected, "独立错误关联返回准确类别");
        ProtectLink(link, old_link, link_value, old_bytes, link_bytes);
    }
    Check(rejected == 47, "全部47份独立拒绝控制实际执行");
}
void Capacities(const golden::Sample& sample, const WorldMigrationPlanDocument& document,
    const WorldMigrationSource& source, const WorldMigrationSource& target) {
    stage = "shared-entry-and-payload-limits";
    WorldMigrationCodecOptions options;
    options.max_total_entries = sample.entries;
    WorldMigrationPlan plan; WorldMigrationLink link;
    std::vector<u8> bytes{3, 1, 4};
    Result(WorldMigrationPlanCodec::CheckDocument(document, nullptr, options), Code::SUCCESS, "共享条目文档恰限");
    Result(WorldMigrationPlanCodec::Encode(document, &bytes, nullptr, options), Code::SUCCESS, "共享条目编码恰限");
    Result(WorldMigrationPlanCodec::Decode(sample.plan, &plan, nullptr, options), Code::SUCCESS, "共享条目解码恰限");
    Result(WorldMigrationLinkCodec::Decode(sample.link, &link, nullptr, options), Code::SUCCESS, "共享条目关联解码恰限");
    if (!plan.HasValue() || !link.HasValue()) return;
    Result(WorldMigrationLinkCodec::Encode(link, &bytes, nullptr, options), Code::SUCCESS, "共享条目关联编码恰限");
    Result(WorldMigrationLinkBuilder::Build(source, target, document, &link, nullptr, options), Code::SUCCESS, "共享条目真实构建恰限");
    const auto* old_plan = plan.Describe(); const auto plan_value = *old_plan;
    const auto* old_link = link.Describe(); const auto link_value = *old_link;
    const auto* old_bytes = link.PlanBytes().data();
    const std::vector<u8> link_bytes(link.PlanBytes().begin(), link.PlanBytes().end());
    const auto rejected = [&] {
        bytes = {9, 2, 6}; const auto* address = bytes.data();
        const auto previous = bytes;
        Result(WorldMigrationPlanCodec::CheckDocument(document, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
            "共同额度少一拒绝文档");
        Result(WorldMigrationPlanCodec::Encode(document, &bytes, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
            "共同额度少一拒绝计划编码");
        Check(bytes == previous && bytes.data() == address, "失败保护非空旧字节输出与地址");
        Result(WorldMigrationPlanCodec::Decode(sample.plan, &plan, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
            "共同额度少一拒绝计划解码");
        ProtectPlan(plan, old_plan, plan_value);
        Result(WorldMigrationLinkCodec::Decode(sample.link, &link, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
            "共同额度少一拒绝关联解码");
        ProtectLink(link, old_link, link_value, old_bytes, link_bytes);
        Result(WorldMigrationLinkCodec::Encode(link, &bytes, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
            "共同额度少一拒绝关联编码");
        Check(bytes == previous && bytes.data() == address, "关联失败保护旧字节输出");
        Result(WorldMigrationLinkBuilder::Build(source, target, document, &link, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
            "共同额度少一拒绝真实构建");
        ProtectLink(link, old_link, link_value, old_bytes, link_bytes);
    };
    --options.max_total_entries; rejected();
    options = {}; options.max_payload_bytes = sample.plan.size();
    Result(WorldMigrationPlanCodec::CheckDocument(document, nullptr, options), Code::SUCCESS, "计划载荷文档恰限");
    Result(WorldMigrationPlanCodec::Encode(document, &bytes, nullptr, options), Code::SUCCESS, "计划载荷编码恰限");
    Result(WorldMigrationPlanCodec::Decode(sample.plan, &plan, nullptr, options), Code::SUCCESS, "计划载荷解码恰限");
    --options.max_payload_bytes;
    bytes = {5, 8, 9}; const auto previous = bytes; const auto* address = bytes.data();
    const auto* payload_plan = plan.Describe(); const auto payload_value = *payload_plan;
    Result(WorldMigrationPlanCodec::CheckDocument(document, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "计划载荷少一拒绝文档");
    Result(WorldMigrationPlanCodec::Encode(document, &bytes, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "计划载荷少一拒绝编码");
    Check(bytes == previous && bytes.data() == address, "载荷失败保护旧字节输出");
    Result(WorldMigrationPlanCodec::Decode(sample.plan, &plan, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "计划载荷少一拒绝解码");
    ProtectPlan(plan, payload_plan, payload_value);
    options.max_payload_bytes = sample.link.size() - kWorldMigrationLinkHeaderBytes;
    Result(WorldMigrationLinkCodec::Decode(sample.link, &link, nullptr, options), Code::SUCCESS, "关联载荷解码恰限不含外头");
    Result(WorldMigrationLinkCodec::Encode(link, &bytes, nullptr, options), Code::SUCCESS, "关联载荷编码恰限不含外头");
    Result(WorldMigrationLinkBuilder::Build(source, target, document, &link, nullptr, options), Code::SUCCESS, "关联载荷真实构建恰限");
    const auto* payload_link = link.Describe(); const auto payload_link_value = *payload_link;
    const auto* payload_bytes = link.PlanBytes().data();
    --options.max_payload_bytes;
    bytes = {5, 8, 9}; const auto* final_address = bytes.data();
    Result(WorldMigrationLinkCodec::Decode(sample.link, &link, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "关联载荷少一拒绝解码");
    ProtectLink(link, payload_link, payload_link_value, payload_bytes, link_bytes);
    Result(WorldMigrationLinkCodec::Encode(link, &bytes, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "关联载荷少一拒绝编码");
    Check(bytes == previous && bytes.data() == final_address, "关联载荷失败保护字节");
    Result(WorldMigrationLinkBuilder::Build(source, target, document, &link, nullptr, options), Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED,
        "关联载荷少一拒绝构建");
    ProtectLink(link, payload_link, payload_link_value, payload_bytes, link_bytes);
}
void RejectDocument(const WorldMigrationPlanDocument& plan, Code expected = Code::ERR_WORLD_MIGRATION_INVALID,
    const WorldMigrationCodecOptions& options = {}) {
    Result(WorldMigrationPlanCodec::CheckDocument(plan, nullptr, options), expected, "非法声明闭包文档拒绝");
    std::vector<u8> bytes{2, 7, 1}; const auto* address = bytes.data(); const auto previous = bytes;
    Result(WorldMigrationPlanCodec::Encode(plan, &bytes, nullptr, options), expected, "非法声明闭包编码拒绝");
    Check(bytes == previous && bytes.data() == address, "非法文档保留完整旧字节输出");
}
void RoundtripDocument(const WorldMigrationPlanDocument& document, const WorldMigrationCodecOptions& options,
    const char* reason) {
    std::vector<u8> bytes{1}; WorldMigrationPlan actual;
    Result(WorldMigrationPlanCodec::CheckDocument(document, nullptr, options), Code::SUCCESS, reason);
    Result(WorldMigrationPlanCodec::Encode(document, &bytes, nullptr, options), Code::SUCCESS, reason);
    Result(WorldMigrationPlanCodec::Decode(bytes, &actual, nullptr, options), Code::SUCCESS, reason);
    Check(actual.HasValue() && *actual.Describe() == document, "非黄金正控制逐字段往返保持");
}
void ClosureAndText() {
    stage = "declaration-query-probe-closure";
    WorldMigrationPlan positive;
    if (WorldMigrationPlanCodec::Decode(golden::samples[0].plan, &positive) != Code::SUCCESS) return;
    const auto original = *positive.Describe();
    auto plan = original;
    plan.declaration_evolution.reset(); RejectDocument(plan);
    plan = original; plan.target_context.definition_version = plan.source_context.definition_version; RejectDocument(plan);
    plan = original; plan.target_context.time_domain_version = 2; RejectDocument(plan);
    plan = original; plan.declaration_evolution->exact_active_policies.clear(); RejectDocument(plan);
    plan = original; plan.declaration_evolution->target_defaults.push_back(plan.declaration_evolution->target_defaults[0]); RejectDocument(plan);
    plan = original; plan.declaration_evolution->exact_active_policies[0].policy = static_cast<WorldMigrationActivePolicy>(2); RejectDocument(plan);
    plan = original; plan.declaration_evolution->target_options.types.erase({100, 1}); RejectDocument(plan);
    plan = original; plan.queries.erase(plan.queries.begin() + 4); RejectDocument(plan);
    plan = original; plan.queries.erase(plan.queries.begin() + 1); RejectDocument(plan);
    plan = original; plan.queries.erase(plan.queries.begin() + 2); RejectDocument(plan);
    plan = original; plan.queries.erase(plan.queries.begin() + 3); RejectDocument(plan);
    plan = original; plan.queries.pop_back(); RejectDocument(plan);
    plan = original; plan.queries[2].subject = WorldMigrationDeclarationExpectation{
        WorldMigrationQueryBoundary::TARGET_FIRST, {100, 2}, std::nullopt}; RejectDocument(plan);
    plan = original; plan.queries[3].subject = WorldMigrationLimitsExpectation{
        WorldMigrationQueryBoundary::TARGET_FIRST, plan.declaration_evolution->source_options.limits}; RejectDocument(plan);
    plan = original; plan.queries[4].subject = WorldMigrationPreservedState{}; RejectDocument(plan);
    const auto change_probe = [&](auto mutation) {
        auto changed = original;
        mutation(std::get<WorldMigrationActiveExpectation>(changed.queries[5].subject).expected);
        RejectDocument(changed);
    };
    change_probe([](auto& p) { p.steps.clear(); });
    change_probe([](auto& p) { p.steps.push_back(p.steps[0]); p.steps.push_back(p.steps[0]); });
    change_probe([](auto& p) { p.rule_source.version = 2; });
    change_probe([](auto& p) { p.base_checkpoint_bytes = 24; });
    change_probe([](auto& p) { p.steps[0].requested_time = -18; });
    change_probe([](auto& p) { --p.steps[0].after_context.revision; });
    change_probe([](auto& p) { p.steps[0].receipt.origin.event_id = 0; });
    change_probe([](auto& p) { p.steps[0].receipt.origin.address.branch_id = 5; });
    change_probe([](auto& p) { p.steps[0].receipt.relation_contributions[0].effect_begin = 1; });
    change_probe([](auto& p) { p.steps[0].receipt.effects_applied = false; });
    change_probe([](auto& p) { p.steps[0].receipt.relation_effect_count = 0; });
    plan = original;
    auto& receipt = std::get<WorldMigrationActiveExpectation>(plan.queries[5].subject).expected.steps[0].receipt;
    receipt.relation_changes = {{RelationEffectKind::CLOSE, {1}}, {RelationEffectKind::CLOSE, {1}}};
    receipt.relation_effect_count = 2; receipt.relation_contributions[0].effect_count = 2;
    RoundtripDocument(plan, {}, "同结算重复CLOSE合法且完整保持");
    receipt.relation_changes[0].kind = receipt.relation_changes[1].kind = RelationEffectKind::CREATE;
    RejectDocument(plan);
    stage = "existing-text-contract";
    WorldMigrationCodecOptions small; small.max_description_bytes = 1;
    RoundtripDocument(original, small, "新说明额度不缩短既有单位和回执原字节");
    plan = original;
    const std::string text(65537, 'x');
    plan.declaration_evolution->source_options.types.at({100, 1}).meaning = text;
    plan.declaration_evolution->target_options.types.at({100, 1}).meaning = text;
    plan.declaration_evolution->target_options.types.at({100, 2}).meaning = text;
    std::get<WorldMigrationDeclarationExpectation>(plan.queries[2].subject).expected =
        plan.declaration_evolution->target_options.types.at({100, 2});
    plan.declaration_evolution->source_options.types.at({100, 1}).attributes.at(8).unit = text;
    plan.declaration_evolution->target_options.types.at({100, 1}).attributes.at(8).unit = text;
    plan.fields[0].source_value = plan.fields[0].target_value = PropertyValue(text);
    std::get<WorldMigrationFieldExpectation>(plan.queries[0].subject).expected = PropertyValue(text);
    std::get<WorldMigrationActiveExpectation>(plan.queries[5].subject).expected.steps[0].receipt.reason = text;
    RoundtripDocument(plan, small, "大于64KiB的既有关系和TEXT及回执文本保持");
    plan.fields[0].meaning_before = plan.fields[0].meaning_after = "xx";
    RejectDocument(plan, Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, small);
    for (unsigned kind = 0; kind < 3; ++kind) {
        auto invalid_options = WorldMigrationCodecOptions{};
        if (kind == 0) invalid_options.max_description_bytes = 0;
        if (kind == 1) invalid_options.max_payload_bytes = 0;
        if (kind == 2) invalid_options.max_total_entries = 0;
        RejectDocument(original, Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, invalid_options);
    }
}


void ActualBindingFailures() {
    stage = "actual-two-end-bindings";
    WorldMigrationPlan plan; WorldMigrationLink link; WorldMigrationSource source, target;
    if (WorldMigrationPlanCodec::Decode(golden::samples[0].plan, &plan) != Code::SUCCESS ||
        WorldMigrationLinkCodec::Decode(golden::samples[0].link, &link) != Code::SUCCESS) return;
    Result(WorldMigrationSourceCapture::CaptureCheckpoint(golden::samples[0].source, &source), Code::SUCCESS,
        "实际来源原文准备");
    Result(WorldMigrationSourceCapture::CaptureJournal(golden::samples[0].journal, &target), Code::SUCCESS,
        "实际目标首日志原文准备");
    const auto* old_link = link.Describe(); const auto old_value = *old_link;
    const auto* old_bytes = link.PlanBytes().data();
    const std::vector<u8> plan_bytes(link.PlanBytes().begin(), link.PlanBytes().end());
    const auto original_source = *source.Checkpoint(); const auto original_target = *target.Checkpoint();
    const auto rejected = [&](const WorldMigrationSource& actual_source, const WorldMigrationSource& actual_target) {
        Result(WorldMigrationLinkBuilder::CheckBinding(link, actual_source, actual_target),
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "真实两端与计划不符拒绝关联");
        Result(WorldMigrationLinkBuilder::Build(actual_source, actual_target, link.Describe()->plan, &link),
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "真实两端与计划不符拒绝重建");
        ProtectLink(link, old_link, old_value, old_bytes, plan_bytes);
        Check(*source.Checkpoint() == original_source && *target.Checkpoint() == original_target,
            "绑定拒绝保持借用原两端");
    };
    WorldMigrationSource altered;
    auto changed = original_target;
    ++changed.relations.Get()->options.limits.max_facts;
    fixture::Capture(changed, &altered, true); rejected(source, altered);
    changed = original_target;
    changed.entities.at({41}).fields.at(0) = PropertyValue(i64{15});
    fixture::Capture(changed, &altered, true); rejected(source, altered);
    changed = original_target; ++changed.next_action_id;
    fixture::Capture(changed, &altered, true); rejected(source, altered);
    changed = original_source; changed.entities.at({41}).fields.at(1) = PropertyValue(i64{6});
    fixture::Capture(changed, &altered); rejected(altered, target);
    fixture::Capture(original_target, &altered); rejected(source, altered);
    WorldMigrationSource empty; rejected(empty, target);
    Result(WorldMigrationLinkBuilder::CheckBinding(link, source, target), Code::SUCCESS,
        "失败后真实原两端仍可绑定");
}
void ActualRepeatedCloseProbe() {
    stage = "actual-repeated-close-probe";
    WorldCheckpoint original;
    Result(WorldCheckpointCodec::Decode(golden::samples[1].source, &original), Code::SUCCESS,
        "重复关闭夹具从完整独立旧检查点恢复");
    if (!original.relations.IsPresent() || original.active_actions.size() != 1) return;
    Check(original.relations.Get()->facts.empty() && original.active_actions.at(1).state == ActionState::PREPARED,
        "独立旧边界保留Prepared活动且关系确为空");
    Check(original.entities.at({41}).fields.at(0) == PropertyValue(i64{14}) &&
        original.active_actions.at(1).reservations == std::vector<StateMutation>{{{41}, 0, MutationOp::ADD, PropertyValue(i64{-3})}},
        "独立旧原文字段14与完整负3预约保持，取消退款而完成消费");
    unsigned old_calls = 0, default_calls = 0;
    RuleDefinition historical;
    historical.source = {"r", 1, 201};
    historical.evaluator = [&](const ActionSnapshot& view) {
        ++old_calls;
        ActionEvaluation evaluation; evaluation.state = view.request.requested_state;
        evaluation.reason = std::string("r\0\xff", 3);
        evaluation.mutations = {{view.request.target, 0, MutationOp::ADD, PropertyValue(i64{1})}};
        if (evaluation.state == ActionState::RUNNING)
            evaluation.relation_effects = {{RelationEffectKind::CLOSE, {1}, {}}, {RelationEffectKind::CLOSE, {1}, {}}};
        return evaluation;
    };
    RuleDefinition current;
    current.source = {"r", 2, 202};
    current.evaluator = [&](const ActionSnapshot& view) {
        ++default_calls;
        ActionEvaluation evaluation; evaluation.state = view.request.requested_state;
        evaluation.mutations = {{view.request.target, 0, MutationOp::ADD, PropertyValue(i64{2})}};
        return evaluation;
    };
    RuleDefinition create;
    create.source = {"probe-relation", 1, 203};
    create.evaluator = [](const ActionSnapshot& view) {
        ActionEvaluation evaluation; evaluation.state = ActionState::COMPLETED;
        RelationFactSpec spec;
        spec.type = {100, 1}; spec.endpoints = {{2, view.request.target}};
        spec.attributes = {{8, PropertyValue(i64{7})}}; spec.begin = view.time;
        evaluation.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        return evaluation;
    };
    const auto installation = [&](const WorldCheckpoint& checkpoint) {
        WorldRuntimeCatalogInstallation supplied;
        auto& installed = supplied.installation;
        installed.address = checkpoint.address; installed.time_domain = checkpoint.time_domain;
        installed.definition_version = checkpoint.definition_version;
        installed.time_domain_version = checkpoint.time_domain_version; installed.profile = checkpoint.profile;
        installed.relations = checkpoint.relations.Get()->options;
        installed.rules = {{11, current}, {12, create}};
        supplied.historical = {{11, historical}};
        supplied.dispatch.value = WorldActionDispatchPolicy::EXACT_ACTION;
        return supplied;
    };
    std::unique_ptr<WorldRuntime> source_owner;
    Result(WorldRuntime::CreateFromCheckpointWithCatalog(original, installation(original), &source_owner), Code::SUCCESS,
        "旧完整历史正式冷安装独立v1与v2默认");
    if (!source_owner) return;
    ActionRequest request;
    request.address = original.address; request.actor = request.target = {41}; request.rule_id = 12;
    const auto created = source_owner->SubmitAction(request);
    Result(created.error_code, Code::SUCCESS, "正式瞬时行动创建待关闭关系");
    if (!created.Succeeded()) return;
    const auto source_checkpoint = source_owner->ExportCheckpoint();
    Check(created.action_id == 2 && source_checkpoint.relations.Get()->facts.size() == 1 &&
        source_checkpoint.relations.Get()->facts.at({1}).created.action_id == created.action_id &&
        !source_checkpoint.relations.Get()->facts.at({1}).closed && source_checkpoint.active_actions.at(1).state == ActionState::PREPARED,
        "真实非空关系由第二行动采用且旧活动仍Prepared");
    // 升版候选仅改变发行定义版本；全部事件、关系、活动与出生来源从真实源保留。
    auto target_checkpoint = source_checkpoint; ++target_checkpoint.definition_version;
    WorldMigrationSource source, target;
    fixture::Capture(source_checkpoint, &source); fixture::Capture(target_checkpoint, &target, true);
    WorldMigrationPlanDocument document;
    fixture::Plan(source, target_checkpoint, &document);
    document.schema_version = 2; document.strategy = WorldMigrationStrategy::REL_DECLARATION_EVOLUTION;
    WorldMigrationDeclarationEvolution evolution;
    evolution.source_options = source_checkpoint.relations.Get()->options;
    evolution.target_options = target_checkpoint.relations.Get()->options;
    evolution.source_dispatch = evolution.target_dispatch = {1, WorldActionDispatchPolicy::EXACT_ACTION};
    evolution.target_defaults = {{11, current.source}, {12, create.source}};
    evolution.exact_active_policies = {{{original.address, 1}, 11, historical.source, WorldMigrationActivePolicy::KEEP}};
    document.declaration_evolution = evolution;
    document.queries.push_back({fixture::Ref("declaration-preserved"), WorldMigrationDeclarationPreservedState{}});
    std::vector<u8> base_bytes;
    Result(WorldCheckpointCodec::Encode(target_checkpoint, &base_bytes), Code::SUCCESS, "完整目标首WLC实际编码");
    for (const auto scenario : {WorldMigrationProbeScenario::CONTINUE, WorldMigrationProbeScenario::COMPLETE,
            WorldMigrationProbeScenario::CANCEL}) {
        std::unique_ptr<WorldRuntime> runtime;
        Result(WorldRuntime::CreateFromCheckpointWithCatalog(target_checkpoint, installation(target_checkpoint), &runtime),
            Code::SUCCESS, "每个探测场景独立正式冷恢复目标首边界");
        if (!runtime) return;
        Check(runtime->ExportCheckpoint() == target_checkpoint && runtime->GetDispatchPolicy() == evolution.target_dispatch,
            "独立场景完整目标历史与确切分派保持");
        WorldMigrationActiveProbeResult probe;
        probe.scenario = scenario; probe.action = {original.address, 1}; probe.rule_id = 11;
        probe.rule_source = historical.source; probe.base_checkpoint_bytes = base_bytes.size();
        probe.base_checkpoint_sha256 = SHA256::Hash(base_bytes);
        const unsigned count = scenario == WorldMigrationProbeScenario::COMPLETE ? 2 : 1;
        for (unsigned i = 0; i < count; ++i) {
            WorldMigrationActiveProbeStep step;
            step.requested_state = scenario == WorldMigrationProbeScenario::CANCEL ? ActionState::CANCELLED :
                i == 0 ? ActionState::RUNNING : ActionState::COMPLETED;
            step.requested_time = original.time + 1 + i;
            step.receipt = runtime->AdvanceLongAction(1, step.requested_state, step.requested_time, 0);
            Result(step.receipt.error_code, Code::SUCCESS, "探测回执来自旧v1正式Advance并成功采用");
            if (!step.receipt.Succeeded()) return;
            const auto after = runtime->ExportCheckpoint();
            step.after_context = {after.schema_version, after.profile, after.address, after.time_domain,
                after.definition_version, after.time_domain_version, after.revision, after.time};
            std::vector<u8> after_bytes;
            Result(WorldCheckpointCodec::Encode(after, &after_bytes), Code::SUCCESS, "实际Advance完整after WLC编码");
            WorldCheckpoint decoded;
            Result(WorldCheckpointCodec::Decode(after_bytes, &decoded), Code::SUCCESS, "实际after完整历史可独立解码");
            Check(decoded == after, "实际after WLC解码保持完整检查点");
            const i64 expected_field = scenario == WorldMigrationProbeScenario::CANCEL ? 18 : 15 + i;
            Check(after.entities.at({41}).fields.at(0) == PropertyValue(expected_field),
                "旧规则每阶段加1，取消额外返还独立原文预约3而完成消费");
            Check(step.receipt.rule_source == historical.source, "实际阶段回执保留确切旧v1来源");
            Check(step.receipt.reason == std::string("r\0\xff", 3), "实际阶段回执理由保留原字节");
            step.after_checkpoint_bytes = after_bytes.size(); step.after_checkpoint_sha256 = SHA256::Hash(after_bytes);
            if (step.requested_state == ActionState::RUNNING) {
                Check(step.receipt.relation_effect_count == 2 && step.receipt.relation_changes ==
                    std::vector<RelationChange>{{RelationEffectKind::CLOSE, {1}}, {RelationEffectKind::CLOSE, {1}}} &&
                    step.receipt.relation_contributions == std::vector<RelationContribution>{{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 2}},
                    "真实同结算重复CLOSE与原PRIMARY贡献保留两条");
                const auto& fact = after.relations.Get()->facts.at({1});
                Check(fact.spec == source_checkpoint.relations.Get()->facts.at({1}).spec &&
                    fact.created == source_checkpoint.relations.Get()->facts.at({1}).created && fact.closed &&
                    fact.closed->action_id == 1 && fact.closed->revision == after.revision && fact.closed->time == after.time,
                    "两条关闭效果采用一次关闭来源且保留真实创建历史");
            }
            probe.steps.push_back(step);
        }
        const auto* name = scenario == WorldMigrationProbeScenario::CONTINUE ? "probe-continue" :
            scenario == WorldMigrationProbeScenario::COMPLETE ? "probe-complete" : "probe-cancel";
        document.queries.push_back({fixture::Ref(name), WorldMigrationActiveExpectation{probe}});
    }
    Check(old_calls == 4 && default_calls == 0, "三个实际场景只调用四次旧v1且v2默认未越权运行");
    std::sort(document.queries.begin(), document.queries.end(), [](const auto& a, const auto& b) {
        return std::tie(a.reference.key.naming_version, a.reference.key.scope, a.reference.key.name) <
            std::tie(b.reference.key.naming_version, b.reference.key.scope, b.reference.key.name);
    });
    RoundtripDocument(document, {}, "真实重复CLOSE的合法schema2完整结构往返");
    WorldMigrationLink link;
    Result(WorldMigrationLinkBuilder::Build(source, target, document, &link), Code::SUCCESS,
        "真实非空源和目标首边界建立完整schema2关联");
    if (link.HasValue()) Result(WorldMigrationLinkBuilder::CheckBinding(link, source, target), Code::SUCCESS,
        "真实重复CLOSE计划核实际完整历史和两端原字节");
    Check(source_owner->ExportCheckpoint() == source_checkpoint, "三个独立探测保持原所有者完整非空源状态");
}
struct CopyCounter {
    unsigned* copies;
    explicit CopyCounter(unsigned* count) : copies(count) {}
    CopyCounter(const CopyCounter& other) : copies(other.copies) { ++*copies; }
};
void DecisionAndExecutionGuards() {
    stage = "schema2-decision-and-execution-guards";
    WorldMigrationPlan schema2;
    const auto decoded = WorldMigrationPlanCodec::Decode(golden::samples[2].plan, &schema2);
    Result(decoded, Code::SUCCESS, "范围及执行守卫使用完整合法Plan2原件");
    if (decoded != Code::SUCCESS) return;
    auto owner = fixture::Source(false);
    WorldMigrationSource old_source; fixture::Capture(owner->ExportCheckpoint(), &old_source);
    WorldCheckpoint old_target; WorldMigrationPlanDocument old_plan; std::vector<u8> old_bytes;
    execution::Plan(old_source, &old_target, &old_plan, &old_bytes);
    auto old_inputs = execution::Inputs(old_plan, false);
    execution::AddDecision(*old_source.Checkpoint(), old_target, &old_plan, &old_inputs, &old_bytes);
    WorldPreparedMigration prepared;
    Result(WorldMigrationExecution::Prepare(*owner, old_source, old_bytes, old_inputs, &prepared), Code::SUCCESS,
        "正式旧schema1非空候选准备");
    if (!prepared.HasValue()) return;
    WorldMigrationDecision decision;
    Result(WorldMigrationDecisionCodec::Decode(old_inputs.decisions.front().document, &decision), Code::SUCCESS,
        "旧WMD适用性检查的实际有效决定");
    const auto original_plan = *schema2.Describe();
    Check(original_plan.manual_items.empty(), "原独立最小Plan2没有需排除的人工决定或执行别名");
    SHA256::Digest scope = SHA256::Hash(std::string_view("existing-scope"));
    Result(WorldMigrationDecisionCodec::ComputePlanScope(original_plan, &scope), Code::SUCCESS,
        "有效Plan2按完整范围政策2计算成功");
    Check(scope == SHA256::Hash(golden::samples[2].plan) && *schema2.Describe() == original_plan,
        "无决定引用的完整scope2等于独立原Plan SHA且输入保持");
    auto unknown_plan = original_plan;
    unknown_plan.schema_version = std::numeric_limits<u32>::max();
    const auto saved_unknown = unknown_plan;
    const auto old_scope = scope;
    Result(WorldMigrationDecisionCodec::ComputePlanScope(unknown_plan, &scope), Code::ERR_WORLD_MIGRATION_VERSION,
        "未知计划版本仍在范围投影前拒绝");
    Check(scope == old_scope && unknown_plan == saved_unknown && *schema2.Describe() == original_plan,
        "未知版本拒绝保护完整非零旧范围和全部输入");
    WorldMigrationCodecOptions short_scope;
    short_scope.max_payload_bytes = golden::samples[2].plan.size() - 1;
    Result(WorldMigrationDecisionCodec::ComputePlanScope(original_plan, &scope, nullptr, short_scope),
        Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "完整原Plan载荷少一仍拒绝scope");
    Check(scope == old_scope && *schema2.Describe() == original_plan, "额度拒绝保护旧范围和完整原计划");
    WorldMigrationSource source, target;
    Result(WorldMigrationSourceCapture::CaptureCheckpoint(golden::samples[2].source, &source), Code::SUCCESS,
        "版本守卫实际schema2来源准备");
    Result(WorldMigrationSourceCapture::CaptureJournal(golden::samples[2].journal, &target), Code::SUCCESS,
        "版本守卫实际schema2目标准备");
    if (decision.HasValue()) Result(WorldMigrationDecisionCodec::CheckApplicability(*decision.Describe(),
        *schema2.Describe(), old_plan.manual_items.front(), *source.Checkpoint(), *target.Checkpoint()),
        Code::ERR_WORLD_MIGRATION_VERSION, "旧WMD1与Plan2版本配对在实际谓词与绑定前明确VERSION");
    const auto checkpoint = *source.Checkpoint();
    const auto descriptor = *source.Describe();
    const std::vector<u8> input_bytes(golden::samples[2].plan.begin(), golden::samples[2].plan.end());
    auto schema2_owner = std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain, checkpoint.time,
        checkpoint.definition_version, checkpoint.time_domain_version, checkpoint.relations.Get()->options);
    Check(schema2_owner->ExportCheckpoint() == checkpoint, "最小schema2实际所有者完整状态匹配");
    const auto before = schema2_owner->CaptureAdoptionBoundary();
    const worldloom::tests::migration_execution_schema2::SavedPrepared previous(prepared);
    const worldloom::tests::migration_execution_schema2::SavedSource saved_source(source);
    auto mismatched_plan = *schema2.Describe();
    Check(mismatched_plan.declaration_evolution->source_dispatch.value == WorldActionDispatchPolicy::DEFAULT_MATCH &&
        schema2_owner->GetDispatchPolicy().value == WorldActionDispatchPolicy::DEFAULT_MATCH,
        "原最小计划及实际source分派一致");
    mismatched_plan.declaration_evolution->source_dispatch.value = WorldActionDispatchPolicy::EXACT_ACTION;
    std::vector<u8> mismatched_bytes;
    Result(WorldMigrationPlanCodec::Encode(mismatched_plan, &mismatched_bytes), Code::SUCCESS,
        "已知合法EXACT到EXACT政策形状编码，但实际source仍为DEFAULT");
    const auto fixed_mismatch = mismatched_bytes;
    unsigned calls = 0, copies = 0;
    WorldMigrationExecutionInputs inputs;
    WorldMigrationGlobalExecutor executor;
    executor.execute = [&, witness = CopyCounter(&copies)](const WorldCheckpoint&, const WorldMigrationPlanDocument&,
        std::optional<WorldCheckpoint>*, std::string*) {
        (void)witness; ++calls; return Code::ERR_WORLD_MIGRATION_EXECUTION_FAILED;
    };
    inputs.registrations.push_back(worldloom::tests::migration_execution_schema2::Registration(mismatched_plan.converter, executor));
    const auto fixed_registration = inputs.registrations.front().reference;
    const auto fixed_specification = inputs.registrations.front().specification;
    Check(SHA256::Hash(fixed_specification) == fixed_registration.spec_sha256,
        "实际登记规范原文与独立计划reference完整SHA一致");
    copies = 0;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        Result(WorldMigrationExecution::Prepare(*schema2_owner, source, mismatched_bytes, inputs, &prepared),
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "实际source_dispatch错配在固定输入复制和宿主前拒绝");
        Check(calls == 0 && copies == 0, "source安装拒绝宿主执行与固定输入复制为零");
        Check(schema2_owner->MatchesAdoptionBoundary(before), "source安装拒绝保持完整实际运行所有者");
        Check(previous.Matches(prepared), "source安装拒绝保持完整非空旧Prepared及全部借用地址");
        Check(saved_source.Matches(source) && *source.Checkpoint() == checkpoint && *source.Describe() == descriptor &&
            Equal(golden::samples[2].plan, input_bytes) && mismatched_bytes == fixed_mismatch &&
            *schema2.Describe() == original_plan && inputs.registrations.front().reference == fixed_registration &&
            inputs.registrations.front().specification == fixed_specification,
            "重复source安装拒绝保护完整借用来源、原计划、错配计划和登记规范");
    }
}

void Samples() {
    for (const auto& sample : golden::samples) {
        WorldMigrationPlan plan;
        WorldMigrationLink link;
        std::string error;
        const auto plan_code = WorldMigrationPlanCodec::Decode(sample.plan, &plan, &error);
        std::printf("sample=%.*s plan_code=%u\n", static_cast<int>(sample.name.size()),
            sample.name.data(), static_cast<unsigned>(plan_code));
        Check(plan_code == ErrorCode::SUCCESS, "独立schema2计划解码成功");
        const auto link_code = WorldMigrationLinkCodec::Decode(sample.link, &link, &error);
        Check(link_code == ErrorCode::SUCCESS, "独立WLM2关联解码成功");
        if (plan_code != ErrorCode::SUCCESS || link_code != ErrorCode::SUCCESS) continue;
        IndependentFields(sample, *plan.Describe());
        Check(plan.Describe()->schema_version == 2 && static_cast<u8>(plan.Describe()->strategy) == 2 &&
            plan.Describe()->queries.size() == sample.queries, "独立版本、策略和查询数");
        std::vector<u8> encoded{1, 2, 3};
        Check(WorldMigrationPlanCodec::Encode(*plan.Describe(), &encoded) == ErrorCode::SUCCESS &&
            Equal(encoded, sample.plan), "计划编码与独立固定原文逐字节一致");
        Check(WorldMigrationLinkCodec::Encode(link, &encoded) == ErrorCode::SUCCESS &&
            Equal(encoded, sample.link), "关联编码与独立固定原文逐字节一致");
        WorldMigrationSource source, target;
        Check(WorldMigrationSourceCapture::CaptureCheckpoint(sample.source, &source) == ErrorCode::SUCCESS,
            "真实源检查点捕获");
        Check(WorldMigrationSourceCapture::CaptureJournal(sample.journal, &target) == ErrorCode::SUCCESS,
            "真实目标首日志段捕获");
        Check(WorldMigrationLinkBuilder::CheckBinding(link, source, target) == ErrorCode::SUCCESS,
            "独立关联核真实两端原字节");
        WorldMigrationLink built;
        Check(WorldMigrationLinkBuilder::Build(source, target, *plan.Describe(), &built) == ErrorCode::SUCCESS,
            "真实两端重建WLM2");
        if (built.HasValue()) Check(WorldMigrationLinkCodec::Encode(built, &encoded) == ErrorCode::SUCCESS &&
            Equal(encoded, sample.link), "重建关联原文保持");
        Capacities(sample, *plan.Describe(), source, target);
        FiniteInputFailures(sample);
        auto options = WorldMigrationCodecOptions{};
        options.max_total_entries = sample.entries;
        Check(WorldMigrationPlanCodec::CheckDocument(*plan.Describe(), nullptr, options) == ErrorCode::SUCCESS,
            "跨配置和查询的聚合条目恰限");
        --options.max_total_entries;
        Check(WorldMigrationPlanCodec::CheckDocument(*plan.Describe(), nullptr, options) ==
            ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "共同条目少一额度拒绝");
    }
}
void Legacy() {
    for (const auto& sample : legacy::samples) {
        WorldMigrationPlan plan;
        WorldMigrationLink link;
        Check(WorldMigrationPlanCodec::Decode(sample.plan, &plan) == ErrorCode::SUCCESS,
            "旧schema1固定原文仍可解析");
        Check(WorldMigrationLinkCodec::Decode(sample.wlm1, &link) == ErrorCode::SUCCESS,
            "旧WLM1固定原文仍可解析");
        std::vector<u8> encoded{9};
        if (plan.HasValue()) Check(WorldMigrationPlanCodec::Encode(*plan.Describe(), &encoded) == ErrorCode::SUCCESS &&
            Equal(encoded, sample.plan), "旧计划规范原文保持");
        if (link.HasValue()) Check(WorldMigrationLinkCodec::Encode(link, &encoded) == ErrorCode::SUCCESS &&
            Equal(encoded, sample.wlm1), "旧关联规范原文保持");
    }
}
}
int main() {
    Legacy(); Samples(); Corpus(); ClosureAndText(); ActualBindingFailures(); ActualRepeatedCloseProbe(); DecisionAndExecutionGuards();
    std::printf("schema2 contract: checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
