#include <worldloom/kernel/world_migration_execution.hpp>
#include "../../support/world_migration_execution_schema2_fixtures.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace worldloom::kernel;
using Code = ErrorCode;
namespace ex2 = worldloom::tests::migration_execution_schema2;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
std::size_t checks = 0;

static_assert(std::variant_size_v<WorldMigrationExecutor> == 6);
static_assert(std::is_same_v<std::variant_alternative_t<0, WorldMigrationExecutor>, WorldMigrationGlobalExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<1, WorldMigrationExecutor>, WorldMigrationFieldExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<2, WorldMigrationExecutor>, WorldMigrationInverseExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<3, WorldMigrationExecutor>, WorldMigrationQueryExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<4, WorldMigrationExecutor>, WorldMigrationRecoveryExecutor>);
static_assert(std::is_same_v<std::variant_alternative_t<5, WorldMigrationExecutor>, WorldMigrationTypedQueryExecutor>);
static_assert(static_cast<unsigned>(WorldMigrationExecutionUse::GLOBAL) == 1);
static_assert(static_cast<unsigned>(WorldMigrationExecutionUse::FIELD) == 2);
static_assert(static_cast<unsigned>(WorldMigrationExecutionUse::INVERSE) == 3);
static_assert(static_cast<unsigned>(WorldMigrationExecutionUse::QUERY) == 4);
static_assert(static_cast<unsigned>(WorldMigrationExecutionUse::RECOVERY) == 5);
static_assert(std::is_same_v<decltype(WorldMigrationGlobalExecutor::execute),
    std::function<Code(const WorldCheckpoint&, const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>*, std::string*)>>);
static_assert(std::is_same_v<decltype(WorldMigrationFieldExecutor::execute),
    std::function<Code(const std::optional<PropertyValue>&, const WorldMigrationFieldMapping&,
        std::optional<WorldMigrationFieldValue>*, std::string*)>>);
static_assert(std::is_same_v<decltype(WorldMigrationInverseExecutor::execute),
    std::function<Code(const PropertyValue&, const WorldMigrationFieldMapping&, std::optional<PropertyValue>*, std::string*)>>);
static_assert(std::is_same_v<decltype(WorldMigrationQueryExecutor::execute),
    std::function<Code(const WorldCheckpoint&, const WorldCheckpoint&, const WorldMigrationQuery&,
        std::optional<WorldMigrationQueryValue>*, std::string*)>>);
static_assert(std::is_same_v<decltype(WorldMigrationTypedQueryExecutor::execute),
    std::function<Code(const WorldCheckpoint&, const WorldCheckpoint&, const WorldMigrationQuery&,
        std::optional<WorldMigrationTypedQueryValue>*, std::string*)>>);
static_assert(std::is_same_v<decltype(WorldMigrationRecoveryExecutor::execute),
    std::function<Code(std::span<const u8>, const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>*, std::string*)>>);
static_assert(std::is_same_v<decltype(std::declval<WorldPreparedMigration&>().TargetCheckpoint()), const WorldCheckpoint*>);
static_assert(std::is_same_v<decltype(std::declval<WorldPreparedMigration&>().PlanBytes()), std::span<const u8>>);
static_assert(std::is_same_v<decltype(WorldMigrationExecution::MatchesCandidateBoundary(
    std::declval<const WorldRuntime&>(),std::declval<const WorldMigrationCapture&>())),bool>);
static_assert(!std::is_copy_constructible_v<WorldPreparedMigration> && !std::is_copy_assignable_v<WorldPreparedMigration>);

void Require(bool ok, const char* reason) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL consumer=world_migration_execution check=%zu reason=%s\n", checks, reason);
        std::exit(1);
    }
}
struct CopyWitness {
    unsigned* count;
    explicit CopyWitness(unsigned* value) : count(value) {}
    CopyWitness(const CopyWitness& other) : count(other.count) { ++*count; }
    CopyWitness(CopyWitness&&) = default;
};

void FillOldPrepared(WorldPreparedMigration* output) {
    auto owner = fixture::Source(true, true);
    WorldMigrationSource source;
    fixture::Capture(owner->ExportCheckpoint(), &source, true, 3, true);
    WorldCheckpoint target;
    WorldMigrationPlanDocument plan;
    std::vector<u8> bytes;
    execution::Plan(source, &target, &plan, &bytes);
    auto inputs = execution::Inputs(plan);
    execution::AddDecision(*source.Checkpoint(), target, &plan, &inputs, &bytes);
    Require(WorldMigrationExecution::Prepare(*owner, source, bytes, inputs, output) == Code::SUCCESS && output->HasValue(),
        "独立单头消费者建立非空旧schema1 Prepared");
    Require(!output->SourceCheckpoint()->entities.empty() && !output->SourceCheckpoint()->receipts.empty() &&
        !output->SourceCheckpoint()->active_actions.empty() && !output->SourceCheckpoint()->relations.Get()->facts.empty(),
        "旧输出包含完整字段、活动、cache与关系历史");
}

void SourceDispatchGuard() {
    ex2::Scenario s(ex2::golden::samples[0]);
    const auto checkpoint = *s.source.Checkpoint();
    Require(!checkpoint.entities.empty() && !checkpoint.actions.empty() && !checkpoint.active_actions.empty() &&
        !checkpoint.receipts.empty() && !checkpoint.events.empty() && checkpoint.relations.IsPresent(),
        "实际安装拒绝使用完整非空来源");
    Require(s.owner->GetDispatchPolicy().value == WorldActionDispatchPolicy::DEFAULT_MATCH,
        "正式公开安装保留真实DEFAULT来源分派");
    s.plan.declaration_evolution->source_dispatch.value = WorldActionDispatchPolicy::EXACT_ACTION;
    Require(WorldMigrationDecisionCodec::ComputePlanScope(s.plan, &s.decision.plan_scope_sha256) == Code::SUCCESS &&
        WorldMigrationDecisionCodec::Encode(s.decision, &s.decision_bytes) == Code::SUCCESS,
        "合法EXACT到EXACT计划重新绑定完整scope2实际批准原文");
    s.plan.manual_items.front().decision->spec_sha256 = SHA256::Hash(s.decision_bytes);
    Require(WorldMigrationPlanCodec::Encode(s.plan, &s.plan_bytes) == Code::SUCCESS &&
        WorldMigrationDecisionCodec::CheckBinding(s.decision_bytes, s.plan, s.plan.manual_items.front(),
            *s.source.Checkpoint(), s.target) == Code::SUCCESS,
        "完整错配计划与真实WMD2决定通过原字节及实际检查点绑定");
    s.inputs.registrations.clear();
    s.inputs.decisions.clear();
    s.BindExecutors();
    for (const auto& registered : s.inputs.registrations)
        Require(SHA256::Hash(registered.specification) == registered.reference.spec_sha256,
            "全部实际执行规范原文保持独立reference完整SHA");
    WorldPreparedMigration prepared;
    FillOldPrepared(&prepared);
    const ex2::SavedPrepared previous(prepared);
    const ex2::SavedSource saved_source(s.source);
    const auto adoption = s.owner->CaptureAdoptionBoundary();
    const auto fixed_plan = s.plan;
    const auto fixed_decision = s.decision;
    const auto fixed_plan_bytes = s.plan_bytes, fixed_decision_bytes = s.decision_bytes;
    unsigned input_copies = 0;
    auto& executor = std::get<WorldMigrationGlobalExecutor>(s.inputs.registrations.front().executor);
    const auto original = executor;
    executor.execute = [original, witness = CopyWitness(&input_copies)](const WorldCheckpoint& cp,
        const WorldMigrationPlanDocument& plan, std::optional<WorldCheckpoint>* output, std::string* error) {
        (void)witness;
        return original.execute(cp, plan, output, error);
    };
    input_copies = 0;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        Require(WorldMigrationExecution::Prepare(*s.owner, s.source, s.plan_bytes, s.inputs, &prepared) ==
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "实际source_dispatch错配在复制及宿主前拒绝");
        Require(s.calls.global == 0 && s.calls.recovery == 0 && s.calls.legacy_query == 0 && s.calls.typed_query == 0 &&
            s.calls.old_rule == 0 && s.calls.new_rule == 0 && input_copies == 0,
            "安装拒绝未执行规则或宿主且未复制固定输入callable");
        Require(previous.Matches(prepared), "重复安装拒绝保护完整非空旧Prepared及所有借用地址");
        Require(s.owner->MatchesAdoptionBoundary(adoption) && s.owner->ExportCheckpoint() == checkpoint &&
            saved_source.Matches(s.source) && s.plan == fixed_plan && s.decision == fixed_decision &&
            s.plan_bytes == fixed_plan_bytes && s.decision_bytes == fixed_decision_bytes,
            "重复安装拒绝保护实际所有者及完整来源、计划和决定");
    }
}

void TypedInterfaceAndCommonAdoption(unsigned sample) {
    WorldMigrationExecutionOptions options{{}, 4096, 8ull * 1024 * 1024, 37, 41, 2029, 100000};
    Require(options.max_typed_result_bytes == 16ull * 1024 * 1024,
        "独立消费者的旧聚合实参保留，新尾额度使用默认值");
    WorldMigrationTypedQueryValue value;
    Require(value.state == WorldMigrationQueryState::UNKNOWN && std::holds_alternative<std::monostate>(value.value),
        "公开typed默认值准确表示未知");
    value = {WorldMigrationQueryState::PRESERVED, WorldMigrationPreservedMarker{}};
    WorldMigrationExecutedTypedQuery row{{}, WorldMigrationQueryRun::PREPARED, value};
    WorldMigrationExecutionReport report{{}, {}, {}, {}, {}, {}, {}, 0, 0, 0, false, false};
    Require(report.typed_queries.empty(), "旧报告聚合实参保留，新尾集合准确默认空");
    report.typed_queries.push_back(row);
    Require(report.typed_queries.front().result == value && static_cast<unsigned>(WorldMigrationExecutionUse::TYPED_QUERY) == 6,
        "新四类型、use6及报告尾成员可由单头消费者实际使用");

    ex2::Scenario s(worldloom::tests::ex2_nonempty_fixed::samples[sample]);
    const auto original_checkpoint = s.owner->ExportCheckpoint();
    const auto original_limits = s.owner->GetCatalogLimits();
    const auto original_dispatch = s.owner->GetDispatchPolicy();
    WorldForkSeed old_seed;
    Require(s.owner->CaptureForkSeed(&old_seed) == Code::SUCCESS && *old_seed.View() == original_checkpoint,
        "单头消费者沿公开入口捕获完整旧seed");
    const WorldAddress child{original_checkpoint.address.world_id, original_checkpoint.address.branch_id + 100};
    std::unique_ptr<WorldRuntime> branch_control;
    Require(s.owner->CloneForBranch(child, old_seed, &branch_control) == Code::SUCCESS,
        "单头消费者迁移前建立真实旧分支控制");
    const auto expected_branch = branch_control->ExportCheckpoint();
    WorldMigrationCapture captured;
    Require(s.owner->CaptureMigrationBoundary(&captured) == Code::SUCCESS &&
        s.owner->GetCatalogLimits().has_value() == (sample == 1),
        "完整非空来源捕获保持DEFAULT无目录与EXACT已启用目录状态");
    const auto old_source = s.source.Checkpoint()->active_actions.at(1).rule_source;
    const auto old_rule = captured.FindRule(11, old_source), seed = captured.DefaultRule(12);
    const auto source_default = captured.DefaultRule(11);
    Require(old_rule && seed && source_default && captured.RuleEntryCount() == (sample == 0 ? 2u : 3u) &&
        *old_rule->source == RuleImplementationSource{"r", 1, 201} &&
        *source_default->source == RuleImplementationSource{"r", sample == 0 ? 1u : 2u, sample == 0 ? 201u : 202u},
        "按实际KEEP选择旧v1，DEFAULT默认v1与EXACT默认v2及历史v1分别保存");
    WorldPreparedMigration prepared;
    Require(WorldMigrationExecution::Prepare(*s.owner, s.source, s.plan_bytes, s.inputs, &prepared, nullptr, options) == Code::SUCCESS,
        "公开typed执行器完成真实非空Plan2与WMD2准备");
    Require(prepared.HasValue() && *prepared.TargetCheckpoint() == s.target && !prepared.Report()->typed_queries.empty(),
        "真实typed结果和独立完整目标进入公开报告");
    const auto typed = std::find_if(prepared.Report()->specifications.begin(), prepared.Report()->specifications.end(),
        [](const auto& item) { return item.use == WorldMigrationExecutionUse::TYPED_QUERY; });
    Require(typed != prepared.Report()->specifications.end() && !typed->bytes.empty() &&
        SHA256::Hash(typed->bytes) == typed->reference.spec_sha256,
        "use6规范原文随真实调用完整封存");
    const auto before = s.owner->CaptureAdoptionBoundary();
    const auto adopted = WorldMigrationExecution::Adopt(*s.owner, prepared);
    Require(adopted.Applied() && s.owner->ExportCheckpoint() == s.target &&
        s.owner->CaptureAdoptionBoundary().binding_generation == before.binding_generation + 1,
        "公开消费者真实共同采用完整目标并恰增一次代数");
    WorldMigrationCapture installed;
    Require(s.owner->CaptureMigrationBoundary(&installed) == Code::SUCCESS && installed.DefaultRuleCount() == 2 &&
        installed.RuleEntryCount() == 3 && s.owner->GetDispatchPolicy() == s.plan.declaration_evolution->target_dispatch,
        "共同采用保持确切默认、历史条目数及目标分派");
    const auto retained = installed.FindRule(11, *old_rule->source), retained_seed = installed.DefaultRule(12);
    Require(retained && retained_seed && retained->source == old_rule->source && retained_seed->source == seed->source &&
        retained->composition == old_rule->composition &&
        retained->budget.max_reaction_rounds == old_rule->budget.max_reaction_rounds &&
        retained->budget.max_derived_events == old_rule->budget.max_derived_events &&
        retained->companion_count == old_rule->companion_count && retained->reaction_count == old_rule->reaction_count,
        "存活捕获的旧不可变定义子对象地址和完整元信息跨采用保持");
    Require(s.owner->GetCatalogLimits() == std::optional<WorldRuntimeCatalogLimits>{{37, 41, 2029}},
        "非默认目录三项额度随真实共同采用交付");
    const auto target_default = installed.DefaultRule(11);
    Require(target_default && *target_default->source == RuleImplementationSource{"r", 2, 202} &&
        (sample == 0 || target_default->source == source_default->source),
        "目标v2默认与旧v1历史分别核验，EXACT现有默认定义身份保持");
    const IssuedActionIdentity issued{s.target.active_actions.at(1).start_origin.address, 1};
    const auto query = std::find_if(s.plan.queries.begin(), s.plan.queries.end(), [&](const auto& value) {
        const auto* active = std::get_if<WorldMigrationActiveExpectation>(&value.subject);
        return active && active->expected.action == issued && active->expected.rule_id == 11 &&
            active->expected.rule_source == *old_rule->source &&
            active->expected.scenario == WorldMigrationProbeScenario::CONTINUE;
    });
    const auto* active = query == s.plan.queries.end() ? nullptr :
        std::get_if<WorldMigrationActiveExpectation>(&query->subject);
    Require(active && !active->expected.steps.empty(), "公开计划具有独立旧v1阶段期望");
    const auto& step = active->expected.steps.front();
    const auto receipt = s.owner->AdvanceLongAction(1, step.requested_state, step.requested_time, 0);
    Require(receipt == step.receipt && s.calls.old_rule == 5 && s.calls.new_rule == 0,
        "采用后的旧v1实际阶段与完整独立回执相等，新默认未误选");
    const auto parent = s.owner->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> branch;
    WorldCheckpoint exported(original_checkpoint);
    Require(s.owner->ExportCheckpointForBranch(child, old_seed, &exported) == Code::SUCCESS && exported == expected_branch &&
        s.owner->CloneForBranch(child, old_seed, &branch) == Code::SUCCESS && branch->ExportCheckpoint() == expected_branch &&
        branch->GetCatalogLimits() == original_limits && branch->GetDispatchPolicy() == original_dispatch &&
        s.owner->MatchesAdoptionBoundary(parent) && *old_seed.View() == original_checkpoint,
        "实际共同采用后旧seed分叉保持原配置、目录额度、完整父未来及旧seed");
    const auto child_before = branch->ExportCheckpoint();
    for (const auto& [key, cached] : child_before.receipts) {
        (void)key;
        const auto replayed = cached.kind == RequestKind::START_LONG_ACTION ? branch->StartLongAction(cached.request) :
            branch->SubmitAction(cached.request);
        Require(replayed == cached.receipt && branch->ExportCheckpoint() == child_before,
            "已交付分支的完整旧请求回执实际重放");
    }
    auto branch_expected = step.receipt;
    branch_expected.origin.address = child;
    branch_expected.origin.definition_version = original_checkpoint.definition_version;
    branch_expected.origin.time_domain_version = original_checkpoint.time_domain_version;
    s.owner.reset();
    s.inputs = {};
    const auto continued = branch->AdvanceLongAction(1, step.requested_state, step.requested_time, 0);
    Require(continued == branch_expected && s.calls.old_rule == 6 && s.calls.new_rule == 0,
        "来源及安装输入销毁后分支真实旧v1完整回执等于独立旧版本期望");
}
}

int main() {
    WorldPreparedMigration empty;
    WorldRuntime scalar({1020, 1});
    const auto receipt = WorldMigrationExecution::Adopt(scalar, empty);
    Require(!receipt.Applied() && receipt.state == WorldMigrationAdoptionState::INVALID_PREPARED,
        "旧标量消费者空凭证采用拒绝保持");
    Require(!empty.HasValue() && !empty.Source() && !empty.TargetCheckpoint() && empty.PlanBytes().empty(),
        "旧标量消费者空候选视图保持");
    WorldMigrationCapture capture;
    Require(!WorldMigrationExecution::MatchesCandidateBoundary(scalar,capture),"公开只读候选入口拒绝空封闭捕获");
    ex2::Scenario scenario(ex2::golden::samples[0]);
    WorldPreparedMigration candidate;
    Require(WorldMigrationExecution::Prepare(*scenario.owner,scenario.source,scenario.plan_bytes,scenario.inputs,&candidate)==Code::SUCCESS &&
        WorldMigrationExecution::Adopt(*scenario.owner,candidate).Applied(),"独立消费者真实准备及采用完整目录目标");
    std::unique_ptr<WorldRuntime> reference,clone;
    Require(scenario.owner->CloneForCheckpoint(scenario.target,&reference)==Code::SUCCESS &&
        reference->CaptureMigrationBoundary(&capture)==Code::SUCCESS &&
        reference->CloneForCheckpoint(scenario.target,&clone)==Code::SUCCESS &&
        WorldMigrationExecution::MatchesCandidateBoundary(*clone,capture) && !clone->MatchesMigrationBoundary(capture),
        "公开消费者匹配真实共享安装而保留独立authority");
    const auto before=clone->CaptureAdoptionBoundary();
    Require(clone->RestoreCheckpoint(scenario.target)==Code::SUCCESS && clone->ExportCheckpoint()==scenario.target &&
        clone->CaptureAdoptionBoundary().binding_generation==before.binding_generation+1 &&
        !WorldMigrationExecution::MatchesCandidateBoundary(*clone,capture),"同状态正式Restore在公开候选入口实际代数失配");
    Require(detail::NextWorldMigrationBindingGeneration(0)==std::optional<u64>{1} &&
        detail::NextWorldMigrationBindingGeneration(std::numeric_limits<u64>::max()-1)==
            std::optional<u64>{std::numeric_limits<u64>::max()} &&
        !detail::NextWorldMigrationBindingGeneration(std::numeric_limits<u64>::max()),"消费者普通定宽增长边界保持");
    SourceDispatchGuard();
    TypedInterfaceAndCommonAdoption(0);
    TypedInterfaceAndCommonAdoption(1);
    std::printf("status=passed consumer=world_migration_execution checks=%zu\n", checks);
    return 0;
}
