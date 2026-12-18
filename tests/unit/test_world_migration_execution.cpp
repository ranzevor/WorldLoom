#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_fixtures.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
unsigned checks = 0;
const char* stage = "initial";
void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) { std::fprintf(stderr, "FAIL stage=%s check=%u %s\n", stage, checks, reason); std::exit(2); }
}
static_assert(!std::is_copy_constructible_v<WorldPreparedMigration>);
static_assert(!std::is_constructible_v<WorldPreparedMigration, const WorldCheckpoint&>);
static_assert(!std::is_constructible_v<WorldPreparedMigration, const WorldAdoptionBoundary&>);
static_assert(noexcept(std::declval<WorldPreparedMigration&>().Swap(std::declval<WorldPreparedMigration&>())));

struct Scenario {
    std::unique_ptr<WorldRuntime> owner;
    WorldMigrationSource source;
    WorldCheckpoint target;
    WorldMigrationPlanDocument plan;
    std::vector<u8> bytes;
    WorldMigrationExecutionInputs inputs;
    explicit Scenario(bool active = true, bool branch = false, bool journal = false)
        : owner(fixture::Source(active, branch)) {
        fixture::Capture(owner->ExportCheckpoint(), &source, journal, 3, journal);
        execution::Plan(source, &target, &plan, &bytes);
        inputs = execution::Inputs(plan, active);
    }
};
void Prepare(Scenario& scenario, WorldPreparedMigration* output) {
    std::string error;
    const auto code = WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.bytes, scenario.inputs, output, &error);
    if (code != ErrorCode::SUCCESS) std::fprintf(stderr, "PREPARE code=%u message=%s\n", unsigned(code), error.c_str());
    Check(code == ErrorCode::SUCCESS, "实际迁移准备成功");
}
void ProtectFailure(Scenario& scenario, const WorldMigrationExecutionInputs& inputs, ErrorCode expected,
    const WorldMigrationExecutionOptions& options = {}) {
    WorldPreparedMigration old;
    Prepare(scenario, &old);
    const auto before = scenario.owner->CaptureAdoptionBoundary();
    const auto old_target = *old.TargetCheckpoint();
    const auto old_digest = old.Report()->plan_sha256;
    const auto original = *scenario.source.Describe();
    const auto bytes = scenario.bytes;
    std::string error;
    const auto code = WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.bytes, inputs, &old, &error, options);
    if (code != expected) std::fprintf(stderr, "EXPECTED=%u ACTUAL=%u ERROR=%s\n", unsigned(expected), unsigned(code), error.c_str());
    Check(code == expected && !error.empty(), "明确拒绝实际错误");
    Check(scenario.owner->MatchesAdoptionBoundary(before), "失败保持完整正式状态及绑定代数");
    Check(old.HasValue() && *old.TargetCheckpoint() == old_target && old.Report()->plan_sha256 == old_digest,
        "失败保持非空旧Prepared");
    Check(*scenario.source.Describe() == original && scenario.bytes == bytes, "失败保持借用原档与计划");
}
void SuccessAndLifecycle() {
    stage = "prepare-adopt-lifecycle";
    Scenario scenario;
    const auto before = scenario.owner->CaptureAdoptionBoundary();
    WorldPreparedMigration prepared;
    Prepare(scenario, &prepared);
    Check(scenario.owner->MatchesAdoptionBoundary(before), "准备不修改正式状态或规则");
    Check(*prepared.TargetCheckpoint() == scenario.target && *prepared.SourceCheckpoint() == *scenario.source.Checkpoint(), "实际首目标与来源完整一致");
    Check(prepared.Report()->source_restored && prepared.Report()->target_restored && prepared.Report()->reservation_actions_checked == 1,
        "两种实际恢复和机械退款完成");
    Check(prepared.Report()->replayed_source_requests == scenario.source.Checkpoint()->receipts.size() &&
        prepared.Report()->replayed_target_requests == scenario.target.receipts.size(), "两种恢复逐请求实际重放幂等回执");
    Check(prepared.PlanBytes().size() == scenario.bytes.size() && std::equal(scenario.bytes.begin(), scenario.bytes.end(), prepared.PlanBytes().begin()), "原计划块保持");
    const auto historical = std::find_if(prepared.Report()->rules.begin(), prepared.Report()->rules.end(), [](const auto& row) {
        return row.selector.rule_id == 11 && row.selector.source.version == 1 && !row.is_target_default;
    });
    Check(historical != prepared.Report()->rules.end() && historical->origin == WorldMigrationRuleOrigin::HOST_HISTORICAL, "缺失历史供应未伪称live捕获");
    Check(WorldMigrationLinkBuilder::CheckBinding(*prepared.Link(), *prepared.Source(), *prepared.TargetSegment()) == ErrorCode::SUCCESS, "实际原档关联成立");
    auto applied = WorldMigrationExecution::Adopt(*scenario.owner, prepared);
    Check(applied.Applied() && applied.error_code == ErrorCode::SUCCESS && scenario.owner->ExportCheckpoint() == scenario.target, "正式采用完整目标边界");
    const auto adopted = scenario.owner->CaptureAdoptionBoundary();
    Check(WorldMigrationExecution::Adopt(*scenario.owner, prepared).state == WorldMigrationAdoptionState::STALE_SOURCE &&
        scenario.owner->MatchesAdoptionBoundary(adopted), "重复采用无第二次效果");
    const auto active = scenario.target.active_actions.begin()->first;
    Check(scenario.owner->AdvanceLongAction(active, ActionState::RUNNING, -15, 200).Succeeded(), "原活动合法续行");
    const auto cancelled = scenario.owner->AdvanceLongAction(active, ActionState::CANCELLED, -14, 201);
    Check(cancelled.Succeeded() && std::get<i64>(scenario.owner->ReadField({2}, 1)->StorageValue()) == 40, "正式取消真实退款");
    const auto cancelled_checkpoint = scenario.owner->ExportCheckpoint();
    Check(scenario.owner->AdvanceLongAction(active, ActionState::CANCELLED, -14, 201) == cancelled &&
        scenario.owner->ExportCheckpoint() == cancelled_checkpoint, "同请求取消幂等");
    Check(scenario.owner->ResolveHistoricalRule(11, fixture::RuleSource(1)) != nullptr, "Prepared存在时历史实际定义可解析");
    WorldPreparedMigration empty;
    prepared.Swap(empty);
    Check(scenario.owner->ResolveHistoricalRule(11, fixture::RuleSource(1)) != nullptr, "目录由正式runtime持有");
    Check(scenario.owner->RegisterRuleSet(11, execution::Counter(2, 5)) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
        "同selector新回调不能覆盖目录");
    auto collision = execution::Counter(2, 5); ++collision.source.content_fingerprint;
    Check(scenario.owner->RegisterRuleSet(11, collision) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION, "已知发布版本不能改写指纹");
    Check(scenario.owner->AddRuleCompanion(11, collision.evaluator) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        scenario.owner->AddRuleReaction(11, collision.evaluator) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION, "封闭实现不能附加回调");
    Check(scenario.owner->RegisterRuleSet(11, execution::Counter(3, 4)) == ErrorCode::SUCCESS, "明确新版本可以安装");
    const auto action = scenario.owner->SubmitAction(fixture::Request(*scenario.owner, 11, 202));
    Check(action.Succeeded() && action.rule_source == fixture::RuleSource(3) &&
        std::get<u64>(scenario.owner->ReadField({1}, 2)->StorageValue()) == 13, "新默认真实规则生效");
    std::unique_ptr<WorldRuntime> cloned;
    Check(scenario.owner->CloneForCheckpoint(scenario.owner->ExportCheckpoint(), &cloned) == ErrorCode::SUCCESS &&
        cloned->ResolveHistoricalRule(11, fixture::RuleSource(1)) != nullptr, "克隆保留历史目录");
    WorldForkSeed seed;
    Check(scenario.owner->CaptureForkSeed(&seed) == ErrorCode::SUCCESS && scenario.owner->CloneForBranch({995, 2}, seed, &cloned) == ErrorCode::SUCCESS &&
        cloned->ResolveHistoricalRule(11, fixture::RuleSource(2)) != nullptr, "历史分叉传播目录");
}
void SourceAndRegistryFailures() {
    stage = "registry-output-rejection";
    Scenario scenario;
    auto missing = scenario.inputs; missing.registrations.erase(missing.registrations.begin());
    ProtectFailure(scenario, missing, ErrorCode::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND);
    auto wrong_spec = scenario.inputs; wrong_spec.registrations.front().specification.push_back('x');
    ProtectFailure(scenario, wrong_spec, ErrorCode::ERR_WORLD_MIGRATION_INVALID);
    auto duplicate = scenario.inputs; duplicate.registrations.push_back(duplicate.registrations.front());
    ProtectFailure(scenario, duplicate, ErrorCode::ERR_WORLD_MIGRATION_INVALID);
    auto absent_global = scenario.inputs;
    std::get<WorldMigrationGlobalExecutor>(absent_global.registrations.front().executor).execute =
        [](const WorldCheckpoint&, const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>*, std::string*) { return ErrorCode::SUCCESS; };
    ProtectFailure(scenario, absent_global, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);
    auto thrown = scenario.inputs;
    std::get<WorldMigrationGlobalExecutor>(thrown.registrations.front().executor).execute =
        [](const WorldCheckpoint&, const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>*, std::string*) -> ErrorCode { throw std::runtime_error("host"); };
    ProtectFailure(scenario, thrown, ErrorCode::ERR_WORLD_MIGRATION_EXECUTION_FAILED);
    auto no_recovery = scenario.inputs;
    std::get<WorldMigrationRecoveryExecutor>(no_recovery.registrations[1].executor).execute =
        [](std::span<const u8>, const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>*, std::string*) { return ErrorCode::SUCCESS; };
    ProtectFailure(scenario, no_recovery, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);
    auto no_history = scenario.inputs; no_history.historical.clear();
    ProtectFailure(scenario, no_history, ErrorCode::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND);
    auto wrong_new = scenario.inputs;
    wrong_new.defaults[1].selection = WorldMigrationNewRuleSelection{execution::Counter(2, 5)};
    ProtectFailure(scenario, wrong_new, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);
    auto active_conflict = scenario.inputs;
    RuleDefinition incompatible;
    incompatible.source = {"migration-long", 2, 8400}; incompatible.evaluator = execution::Counter(3).evaluator;
    active_conflict.defaults[2].selection = WorldMigrationNewRuleSelection{incompatible};
    ProtectFailure(scenario, active_conflict, ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT);
    WorldMigrationExecutionOptions options; options.max_registrations = 1;
    ProtectFailure(scenario, scenario.inputs, ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, options);
    options = {}; options.max_rule_entries = 1;
    ProtectFailure(scenario, scenario.inputs, ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, options);
    options = {}; options.max_result_entries = 1;
    ProtectFailure(scenario, scenario.inputs, ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, options);
}
void StaleAndJournal() {
    stage = "stale-journal";
    Scenario scenario(true, true, true);
    WorldPreparedMigration prepared;
    Prepare(scenario, &prepared);
    Check(*prepared.Source()->Describe() == *scenario.source.Describe() && prepared.Source()->FirstFrame()->begin == 0 &&
        prepared.Source()->LastFrame()->begin != 0 && prepared.Source()->Describe()->journal->truncated_tail, "WLJ descriptor与原首末帧深复制保持");
    std::unique_ptr<WorldRuntime> other;
    Check(scenario.owner->CloneForCheckpoint(scenario.owner->ExportCheckpoint(), &other) == ErrorCode::SUCCESS, "同CP另实例构造");
    const auto other_before = other->CaptureAdoptionBoundary();
    Check(WorldMigrationExecution::Adopt(*other, prepared).state == WorldMigrationAdoptionState::STALE_SOURCE && other->MatchesAdoptionBoundary(other_before),
        "同CP异owner不能采用");
    Check(scenario.owner->RestoreCheckpoint(scenario.owner->ExportCheckpoint()) == ErrorCode::SUCCESS, "相同CP合法恢复");
    Check(WorldMigrationExecution::Adopt(*scenario.owner, prepared).state == WorldMigrationAdoptionState::STALE_SOURCE, "恢复相同CP代数仍陈旧");
    Prepare(scenario, &prepared);
    auto inputs = scenario.inputs;
    const auto original = std::get<WorldMigrationGlobalExecutor>(inputs.registrations.front().executor).execute;
    std::get<WorldMigrationGlobalExecutor>(inputs.registrations.front().executor).execute = [&, original](const auto& source,
        const auto& plan, auto* output, auto* error) {
        const auto installed = scenario.owner->RegisterRuleSet(11, execution::Counter(2, 5));
        if (installed != ErrorCode::SUCCESS) return installed;
        return original(source, plan, output, error);
    };
    const auto target_before = *prepared.TargetCheckpoint();
    std::string error;
    Check(WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.bytes, inputs, &prepared, &error) == ErrorCode::ERR_WORLD_STALE_REVISION &&
        *prepared.TargetCheckpoint() == target_before, "回调期间合法源绑定改变拒陈旧并保旧输出");
    Check(scenario.owner->SubmitAction(fixture::Request(*scenario.owner, 11, 300)).Succeeded() &&
        std::get<u64>(scenario.owner->ReadField({1}, 2)->StorageValue()) == 14, "回调外部正式新绑定保持实际效果");
}
void EveryFieldReference() {
    stage = "all-field-uses";
    Scenario scenario;
    for (auto& field : scenario.plan.fields) {
        if (field.operation == WorldMigrationFieldOperation::KEEP && field.source->field_id == 0 && field.source->entity.value == 1)
            field.converter = fixture::Ref("keep-value");
        else if (field.operation == WorldMigrationFieldOperation::ADD) field.converter = fixture::Ref("add-value");
        else if (field.operation == WorldMigrationFieldOperation::REMOVE) field.converter = fixture::Ref("remove-value");
    }
    Check(WorldMigrationPlanCodec::Encode(scenario.plan, &scenario.bytes) == ErrorCode::SUCCESS, "旧schema1合法非CONVERT局部引用保持");
    scenario.inputs = execution::Inputs(scenario.plan);
    WorldPreparedMigration prepared;
    Prepare(scenario, &prepared);
    for (const char* name : {"keep-value", "add-value", "remove-value", "local"}) {
        Check(std::any_of(prepared.Report()->executions.begin(), prepared.Report()->executions.end(), [&](const auto& executed) {
            return executed.use == WorldMigrationExecutionUse::FIELD && executed.reference == fixture::Ref(name);
        }), "存在的每种操作局部引用真实执行");
        auto missing = scenario.inputs;
        missing.registrations.erase(std::remove_if(missing.registrations.begin(), missing.registrations.end(), [&](const auto& row) {
            return row.reference == fixture::Ref(name);
        }), missing.registrations.end());
        ProtectFailure(scenario, missing, ErrorCode::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND);
        auto absent = scenario.inputs;
        const auto local = std::find_if(absent.registrations.begin(), absent.registrations.end(), [&](const auto& row) {
            return row.reference == fixture::Ref(name);
        });
        std::get<WorldMigrationFieldExecutor>(local->executor).execute = [](const auto&, const auto&, auto*, auto*) { return ErrorCode::SUCCESS; };
        ProtectFailure(scenario, absent, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);
    }
    auto wrong_inverse = scenario.inputs;
    const auto inverse = std::find_if(wrong_inverse.registrations.begin(), wrong_inverse.registrations.end(), [](const auto& row) {
        return std::holds_alternative<WorldMigrationInverseExecutor>(row.executor);
    });
    std::get<WorldMigrationInverseExecutor>(inverse->executor).execute = [](const auto&, const auto&, auto* output, auto*) {
        output->emplace(0.0); return ErrorCode::SUCCESS;
    };
    ProtectFailure(scenario, wrong_inverse, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);
    for (auto state : {WorldMigrationQueryState::UNKNOWN, WorldMigrationQueryState::UNSUPPORTED, WorldMigrationQueryState::NOT_APPLICABLE}) {
        auto unknown = scenario.inputs;
        const auto query = std::find_if(unknown.registrations.begin(), unknown.registrations.end(), [](const auto& row) {
            return std::holds_alternative<WorldMigrationQueryExecutor>(row.executor);
        });
        std::get<WorldMigrationQueryExecutor>(query->executor).execute = [state](const auto&, const auto&, const auto&, auto* output, auto*) {
            output->emplace(WorldMigrationQueryValue{state, std::nullopt}); return ErrorCode::SUCCESS;
        };
        ProtectFailure(scenario, unknown, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);
    }
}
void DirectoryCommitAndCapacity() {
    stage = "directory-low-level-and-capacity";
    Scenario scenario(false);
    WorldPreparedMigration prepared;
    Prepare(scenario, &prepared);
    Check(WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(), "启用正式历史目录");
    const auto boundary = scenario.owner->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> candidate;
    Check(scenario.owner->CloneForCheckpoint(boundary.checkpoint, &candidate) == ErrorCode::SUCCESS, "受控clone保留条目身份");
    Check(candidate->SubmitAction(fixture::Request(*candidate, 11, 400)).Succeeded() &&
        scenario.owner->CommitCandidateIfUnchanged(boundary, *candidate) == ErrorCode::SUCCESS, "低层正常续演化共同采用目录");
    const auto adopted = scenario.owner->CaptureAdoptionBoundary();
    WorldRuntimeInstallation installation;
    installation.address = adopted.checkpoint.address; installation.profile = adopted.checkpoint.profile;
    installation.time_domain = adopted.checkpoint.time_domain; installation.definition_version = adopted.checkpoint.definition_version;
    installation.time_domain_version = adopted.checkpoint.time_domain_version; installation.relations = adopted.checkpoint.relations.Get()->options;
    installation.rules.emplace(11, execution::Counter(2, 5));
    Check(WorldRuntime::CreateFromCheckpoint(adopted.checkpoint, installation, &candidate) == ErrorCode::SUCCESS,
        "低层独立恢复保持旧兼容入口");
    Check(scenario.owner->CommitCandidateIfUnchanged(adopted, *candidate) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        scenario.owner->MatchesAdoptionBoundary(adopted), "空候选目录不能以同selector另一实现覆盖正式条目");
    Scenario limited(false);
    WorldMigrationExecutionOptions limits;
    limits.max_rule_entries = 3;
    std::string error;
    Check(WorldMigrationExecution::Prepare(*limited.owner, limited.source, limited.bytes, limited.inputs, &prepared, &error, limits) == ErrorCode::SUCCESS &&
        WorldMigrationExecution::Adopt(*limited.owner, prepared).Applied(), "恰满三条来源目录实际采用");
    const auto full = limited.owner->CaptureAdoptionBoundary();
    Check(limited.owner->RegisterRuleSet(11, execution::Counter(3)) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED &&
        limited.owner->MatchesAdoptionBoundary(full), "采用后新注册沿用原目录容量并保护完整状态");
    Scenario mechanical;
    mechanical.target.entities.at({2}).fields.at(1) = PropertyValue(i64{std::numeric_limits<i64>::max()});
    fixture::Plan(mechanical.source, mechanical.target, &mechanical.plan);
    Check(WorldMigrationPlanCodec::Encode(mechanical.plan, &mechanical.bytes) == ErrorCode::SUCCESS, "超退款目标仍能结构描述");
    mechanical.inputs = execution::Inputs(mechanical.plan);
    const auto target = mechanical.target;
    std::get<WorldMigrationGlobalExecutor>(mechanical.inputs.registrations.front().executor).execute = [target](const auto&, const auto&, auto* output, auto*) {
        output->emplace(target); return ErrorCode::SUCCESS;
    };
    const auto old = mechanical.owner->CaptureAdoptionBoundary();
    Check(WorldMigrationExecution::Prepare(*mechanical.owner, mechanical.source, mechanical.bytes, mechanical.inputs, &prepared, &error) ==
        ErrorCode::ERR_WORLD_MUTATION_CONFLICT && mechanical.owner->MatchesAdoptionBoundary(old), "预约机械释放累计溢出拒迁移并保护来源");
}
void ActualDecisionAndSharedReference() {
    stage = "decision-shared-reference";
    Scenario scenario;
    execution::AddDecision(*scenario.source.Checkpoint(), scenario.target, &scenario.plan, &scenario.inputs, &scenario.bytes, true);
    WorldPreparedMigration prepared;
    Prepare(scenario, &prepared);
    Check(prepared.Report()->approved_items.size() == 1 && prepared.Report()->decisions.size() == 1 &&
        prepared.Report()->decisions.front().bytes == scenario.inputs.decisions.front().document, "完整实际决定原字节共同持有");
    const auto& reference = scenario.inputs.decisions.front().reference;
    Check(std::count_if(prepared.Report()->executions.begin(), prepared.Report()->executions.end(), [&](const auto& row) {
        return row.reference == reference && row.use == WorldMigrationExecutionUse::QUERY;
    }) == 3, "跨用途同决定引用查询三边界分别真实执行");
    const auto specification = std::find_if(prepared.Report()->specifications.begin(), prepared.Report()->specifications.end(), [&](const auto& row) {
        return row.reference == reference && row.use == WorldMigrationExecutionUse::QUERY;
    });
    Check(specification != prepared.Report()->specifications.end() && specification->bytes == scenario.inputs.decisions.front().document,
        "同逻辑规范保留完全相同实际字节");
    auto missing = scenario.inputs; missing.decisions.clear();
    ProtectFailure(scenario, missing, ErrorCode::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND);
    auto bad_query = scenario.inputs;
    const auto query = std::find_if(bad_query.registrations.begin(), bad_query.registrations.end(), [&](const auto& row) { return row.reference == reference; });
    std::get<WorldMigrationQueryExecutor>(query->executor).execute = [](const auto&, const auto&, const auto&, auto*, auto*) { return ErrorCode::SUCCESS; };
    ProtectFailure(scenario, bad_query, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);
    Check(WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(), "实际批准及各用途执行后正式采用");
}
void AllExecutionAliases() {
    stage = "all-execution-uses-shared-specification";
    Scenario scenario;
    const auto placeholder = fixture::Ref("decision");
    scenario.plan.converter = placeholder;
    scenario.plan.recovery = placeholder;
    for (auto& field : scenario.plan.fields) {
        if (field.converter) field.converter = placeholder;
        if (field.inverse_converter) field.inverse_converter = placeholder;
    }
    execution::AddDecision(*scenario.source.Checkpoint(), scenario.target, &scenario.plan, &scenario.inputs, &scenario.bytes, true);
    const auto decision = scenario.inputs.decisions.front();
    scenario.plan.converter = decision.reference;
    scenario.plan.recovery = decision.reference;
    for (auto& field : scenario.plan.fields) {
        if (field.converter) field.converter = decision.reference;
        if (field.inverse_converter) field.inverse_converter = decision.reference;
    }
    Check(WorldMigrationPlanCodec::Encode(scenario.plan, &scenario.bytes) == ErrorCode::SUCCESS,
        "五执行用途共享同实际决定规范的计划合法");
    scenario.inputs = execution::Inputs(scenario.plan);
    scenario.inputs.decisions.push_back(decision);
    std::array<unsigned, 5> calls{};
    for (auto& registration : scenario.inputs.registrations) if (registration.reference == decision.reference) {
        registration.specification = decision.document;
        const auto index = registration.executor.index();
        std::visit([&, index](auto& executor) {
            const auto original = executor.execute;
            executor.execute = [&, index, original](auto&&... args) {
                ++calls[index];
                return original(std::forward<decltype(args)>(args)...);
            };
        }, registration.executor);
    }
    WorldPreparedMigration prepared;
    Prepare(scenario, &prepared);
    Check(calls == std::array<unsigned, 5>{1, 1, 1, 3, 1}, "同规范五类型执行器分别实际转换、逆转换、查询与恢复");
    const auto initial_calls = calls;
    for (std::size_t index = 0; index < initial_calls.size(); ++index) {
        Check(std::count_if(prepared.Report()->executions.begin(), prepared.Report()->executions.end(), [&](const auto& row) {
            return row.reference == decision.reference && static_cast<std::size_t>(row.use) == index + 1;
        }) == initial_calls[index], "实际执行次数与类型化报告一致");
        const auto spec = std::find_if(prepared.Report()->specifications.begin(), prepared.Report()->specifications.end(), [&](const auto& row) {
            return row.reference == decision.reference && static_cast<std::size_t>(row.use) == index + 1;
        });
        Check(spec != prepared.Report()->specifications.end() && spec->bytes == decision.document, "每用途共同持有精确同源规范字节");
        auto missing = scenario.inputs;
        std::erase_if(missing.registrations, [&](const auto& row) {
            return row.reference == decision.reference && row.executor.index() == index;
        });
        ProtectFailure(scenario, missing, ErrorCode::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND);
    }
    auto conflict = scenario.inputs;
    const auto inverse = std::find_if(conflict.registrations.begin(), conflict.registrations.end(), [](const auto& row) {
        return std::holds_alternative<WorldMigrationInverseExecutor>(row.executor);
    });
    inverse->specification.push_back(0);
    inverse->reference.spec_sha256 = SHA256::Hash(inverse->specification);
    ProtectFailure(scenario, conflict, ErrorCode::ERR_WORLD_MIGRATION_INVALID);
    Check(WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(), "五用途同规范分别验收后实际采用");
}
void VersionAndEmptyBoundaries() {
    stage = "version-and-empty-boundaries";
    for (unsigned mode = 0; mode < 3; ++mode) {
        Scenario scenario;
        WorldCheckpoint target(*scenario.source.Checkpoint());
        if (mode == 1) ++target.time_domain_version;
        else if (mode == 2) { ++target.time_domain_version; ++target.definition_version; }
        fixture::Plan(scenario.source, target, &scenario.plan);
        Check(WorldMigrationPlanCodec::Encode(scenario.plan, &scenario.bytes) == ErrorCode::SUCCESS, "同版本KEEP与单独/双坐标提升计划合法");
        scenario.inputs = execution::Inputs(scenario.plan);
        WorldPreparedMigration prepared;
        Prepare(scenario, &prepared);
        Check(*prepared.TargetCheckpoint() == target && WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(), "确切安装版本边界完整采用");
        const auto id = target.active_actions.begin()->first;
        Check(scenario.owner->AdvanceLongAction(id, ActionState::RUNNING, -15, 500).Succeeded() &&
            scenario.owner->AdvanceLongAction(id, ActionState::COMPLETED, -14, 501).Succeeded(), "原实际活动合法续行和完成");
        Check(scenario.owner->ExportCheckpoint().active_actions.empty() &&
            std::get<i64>(scenario.owner->ReadField({2}, 1)->StorageValue()) == 37, "完成消耗预约并保持资源不退款");
    }
    auto owner = fixture::Source(false, false, true);
    WorldMigrationSource source;
    fixture::Capture(owner->ExportCheckpoint(), &source);
    auto target = *source.Checkpoint(); ++target.definition_version;
    WorldMigrationPlanDocument plan;
    fixture::Plan(source, target, &plan);
    std::vector<u8> bytes;
    Check(WorldMigrationPlanCodec::Encode(plan, &bytes) == ErrorCode::SUCCESS && target.revision == 0 && target.time < 0,
        "空非零地址根世界保留负时刻及修订零");
    auto inputs = execution::Inputs(plan, false);
    inputs.defaults.clear(); inputs.historical.clear();
    WorldPreparedMigration prepared;
    std::string error;
    Check(WorldMigrationExecution::Prepare(*owner, source, bytes, inputs, &prepared, &error) == ErrorCode::SUCCESS &&
        WorldMigrationExecution::Adopt(*owner, prepared).Applied(), "空目录仍明确启用并采用真实检查点");
    Check(owner->RegisterRuleSet(11, execution::Counter(1)) == ErrorCode::SUCCESS &&
        owner->RegisterRuleSet(11, execution::Counter(1, 5)) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
        "启用空目录后首个实际定义封闭同selector");
}
void IntegerAndFixedInputOwnership() {
    stage = "actual-integer-and-fixed-inputs";
    Scenario numeric;
    numeric.target.entities.at({1}).fields.at(1) = PropertyValue(i64{2000});
    fixture::Plan(numeric.source, numeric.target, &numeric.plan);
    for (auto& field : numeric.plan.fields) if (field.operation == WorldMigrationFieldOperation::CONVERT) {
        const auto suffix = std::to_string(field.source->field_id);
        field.converter = fixture::Ref(("local-" + suffix).c_str());
        field.conversion_policy = WorldMigrationConversionPolicy::REVERSIBLE;
        field.inverse_converter = fixture::Ref(("inverse-" + suffix).c_str());
    }
    numeric.plan.losses.erase(std::remove_if(numeric.plan.losses.begin(), numeric.plan.losses.end(), [](const auto& loss) {
        return loss.kind == WorldMigrationLossKind::CURRENT_FIELD_MEANING_CHANGED;
    }), numeric.plan.losses.end());
    Check(WorldMigrationPlanCodec::Encode(numeric.plan, &numeric.bytes) == ErrorCode::SUCCESS, "实际整型及实数双逆变换计划合法");
    numeric.inputs = execution::Inputs(numeric.plan);
    WorldPreparedMigration prepared;
    Prepare(numeric, &prepared);
    Check(std::get<i64>(prepared.TargetCheckpoint()->entities.at({1}).fields.at(1).StorageValue()) == 2000 &&
        std::count_if(prepared.Report()->executions.begin(), prepared.Report()->executions.end(), [](const auto& row) {
            return row.use == WorldMigrationExecutionUse::INVERSE;
        }) == 2, "全局真实倍增且两个确切inverse分别执行");
    Scenario owned(true, true, true);
    const auto original_descriptor = *owned.source.Describe();
    const auto original_plan = owned.bytes;
    const auto original = std::get<WorldMigrationGlobalExecutor>(owned.inputs.registrations.front().executor).execute;
    std::get<WorldMigrationGlobalExecutor>(owned.inputs.registrations.front().executor).execute = [&, original](const auto& source,
        const auto& plan, auto* output, auto* error) {
        WorldMigrationSource emptied;
        owned.source.Swap(emptied);
        owned.inputs.registrations.clear(); owned.inputs.defaults.clear(); owned.inputs.historical.clear(); owned.inputs.decisions.clear();
        owned.bytes.clear();
        return original(source, plan, output, error);
    };
    std::string error;
    Check(WorldMigrationExecution::Prepare(*owned.owner, owned.source, owned.bytes, owned.inputs, &prepared, &error) == ErrorCode::SUCCESS,
        "回调修改外部借用输入仍使用先前拥有型固定快照");
    Check(!owned.source.HasValue() && owned.bytes.empty() && owned.inputs.registrations.empty(), "合法外部副作用保持真实状态");
    Check(*prepared.Source()->Describe() == original_descriptor && prepared.PlanBytes().size() == original_plan.size() &&
        std::equal(original_plan.begin(), original_plan.end(), prepared.PlanBytes().begin()), "拥有型原档和指定原块仍完整可用");
    Check(WorldMigrationExecution::Adopt(*owned.owner, prepared).Applied() && owned.owner->ExportCheckpoint() == owned.target,
        "外部输入销毁后封闭候选仍实际采用");
}
void QueryHostBehavior() {
    stage = "actual-preserved-query-host";
    Scenario scenario;
    const auto query = std::find_if(scenario.plan.queries.begin(), scenario.plan.queries.end(), [](const auto& item) {
        return std::holds_alternative<WorldMigrationPreservedState>(item.subject);
    });
    Check(query != scenario.plan.queries.end(), "计划存在实际保留查询");
    const auto executor = execution::QueryExecutor();
    std::optional<WorldMigrationQueryValue> output;
    Check(executor.execute(*scenario.source.Checkpoint(), scenario.target, *query, &output, nullptr) == ErrorCode::SUCCESS &&
        output && output->state == WorldMigrationQueryState::PRESERVED, "实际保留历史与字段转换可查询");
    const auto reject = [&](const auto& change) {
        WorldCheckpoint changed(scenario.target);
        change(changed);
        output.reset();
        Check(executor.execute(*scenario.source.Checkpoint(), changed, *query, &output, nullptr) ==
            ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH && !output, "宿主查询实际拒绝未保留边界或历史");
    };
    reject([](auto& state) { ++state.revision; });
    reject([](auto& state) { ++state.time; });
    reject([](auto& state) { ++state.next_event_id; });
    reject([](auto& state) { state.events.clear(); });
    reject([](auto& state) { state.entities.begin()->second.born.time += 1; });
    reject([](auto& state) { state.active_actions.clear(); });
    reject([](auto& state) { state.definition_version = 0; });
    reject([&](auto& state) {
        state.definition_version = scenario.source.Checkpoint()->definition_version;
        state.time_domain_version = scenario.source.Checkpoint()->time_domain_version;
    });
}
void SameVersionDefaultProtection() {
    const char* names[] = {"replace-default", "remove-default", "add-default", "select-historical-default", "replace-default-key"};
    for (unsigned mode = 0; mode != 5; ++mode) {
        stage = names[mode];
        auto owner = fixture::Source(false);
        WorldMigrationSource source;
        fixture::Capture(owner->ExportCheckpoint(), &source);
        WorldMigrationPlanDocument plan;
        fixture::Plan(source, *source.Checkpoint(), &plan);
        std::vector<u8> bytes;
        fixture::Must(WorldMigrationPlanCodec::Encode(plan, &bytes) == ErrorCode::SUCCESS);
        auto inputs = execution::Inputs(plan, false);
        WorldPreparedMigration prepared;
        std::string error;
        fixture::Must(WorldMigrationExecution::Prepare(*owner, source, bytes, inputs, &prepared, &error) == ErrorCode::SUCCESS);
        Check(prepared.Report()->rules.size() == 3 && prepared.Report()->source_restored && prepared.Report()->target_restored,
            "同版本确切默认允许真实历史补齐及两端恢复");
        fixture::Must(WorldMigrationExecution::Adopt(*owner, prepared).Applied());
        Check(owner->ExportCheckpoint() == *source.Checkpoint() && owner->ResolveHistoricalRule(11, fixture::RuleSource(1)),
            "合法no-op保持完整检查点并安装实际历史定义");
        inputs.historical.clear();
        fixture::Must(WorldMigrationExecution::Prepare(*owner, source, bytes, inputs, &prepared, &error) == ErrorCode::SUCCESS);
        const auto boundary = owner->CaptureAdoptionBoundary();
        const auto original = *source.Describe();
        const auto original_bytes = bytes;
        const auto* old_archive = prepared.Source();
        const auto* old_source = prepared.SourceCheckpoint();
        const auto* old_target = prepared.TargetCheckpoint();
        const auto old_target_value = *old_target;
        const auto old_digest = prepared.Report()->plan_sha256;
        const auto* old_report = prepared.Report();
        const auto* old_link = prepared.Link();
        const auto* old_segment = prepared.TargetSegment();
        const auto old_plan_bytes = prepared.PlanBytes().data();
        WorldMigrationCapture captured;
        fixture::Must(owner->CaptureMigrationBoundary(&captured) == ErrorCode::SUCCESS);
        auto changed(inputs);
        if (mode == 0) changed.defaults.at(1).selection = WorldMigrationNewRuleSelection{execution::Counter(3, 9)};
        else if (mode == 1) changed.defaults.erase(changed.defaults.begin() + 1);
        else if (mode == 2) changed.defaults.push_back({99, WorldMigrationNewRuleSelection{execution::Counter(3, 9)}});
        else if (mode == 3) changed.defaults.at(1).selection = WorldMigrationCapturedRuleSelection{fixture::RuleSource(1)};
        else changed.defaults.at(1) = {99, WorldMigrationNewRuleSelection{execution::Counter(3, 9)}};
        error.clear();
        const auto code = WorldMigrationExecution::Prepare(*owner, source, bytes, changed, &prepared, &error);
        std::printf("case=%s prepare_code=%u rejected=%u\n", stage, unsigned(code), unsigned(code != ErrorCode::SUCCESS));
        Check(code == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH && !error.empty(), "同双版本拒绝默认集合或实际实现变化");
        Check(owner->MatchesAdoptionBoundary(boundary), "失败保持完整正式状态和绑定代数");
        Check(prepared.HasValue() && prepared.Source() == old_archive && prepared.SourceCheckpoint() == old_source &&
            prepared.TargetCheckpoint() == old_target && *prepared.TargetCheckpoint() == old_target_value &&
            prepared.Report() == old_report && prepared.Link() == old_link && prepared.TargetSegment() == old_segment &&
            prepared.Report()->plan_sha256 == old_digest && prepared.PlanBytes().data() == old_plan_bytes &&
            prepared.PlanBytes().size() == original_bytes.size() &&
            std::equal(original_bytes.begin(), original_bytes.end(), prepared.PlanBytes().begin()),
            "失败保持非空旧Prepared的全部只读视图与目标、摘要、原计划");
        Check(*source.Describe() == original && bytes == original_bytes, "失败保持封闭原档与指定计划");
        WorldMigrationCapture retained;
        fixture::Must(owner->CaptureMigrationBoundary(&retained) == ErrorCode::SUCCESS);
        Check(retained.DefaultRuleCount() == captured.DefaultRuleCount() && retained.RuleEntryCount() == captured.RuleEntryCount() &&
            retained.FindRule(11, fixture::RuleSource(1))->source == captured.FindRule(11, fixture::RuleSource(1))->source &&
            retained.DefaultRule(11)->source == captured.DefaultRule(11)->source, "失败保持历史与默认实际共享条目");
        Check(WorldMigrationExecution::Adopt(*owner, prepared).Applied(), "失败后原合法候选仍可实际采用");
        const auto before_action = std::get<u64>(owner->ReadField({1}, 2)->StorageValue());
        const auto action = owner->SubmitAction(fixture::Request(*owner, mode == 2 ? 99 : 11, 200));
        const auto after_action = std::get<u64>(owner->ReadField({1}, 2)->StorageValue());
        std::printf("case=%s action_code=%u source_version=%llu delta=%llu\n", stage, unsigned(action.error_code),
            static_cast<unsigned long long>(action.rule_source.version), static_cast<unsigned long long>(after_action - before_action));
        Check(mode == 2 ? !action.Succeeded() && after_action == before_action :
            action.Succeeded() && action.rule_source == fixture::RuleSource(2) && after_action == before_action + 1,
            "失败后正式行动保持原默认效果与完整来源");
    }
}

void DefaultNoOpAndVersionControls() {
    stage = "default-no-op-and-version-controls";
    for (unsigned mode = 0; mode != 4; ++mode) {
        auto owner = fixture::Source(false);
        WorldMigrationSource source;
        fixture::Capture(owner->ExportCheckpoint(), &source);
        auto target = *source.Checkpoint();
        if (mode == 1 || mode == 3) ++target.definition_version;
        if (mode == 2 || mode == 3) ++target.time_domain_version;
        WorldMigrationPlanDocument plan;
        fixture::Plan(source, target, &plan);
        std::vector<u8> bytes;
        Check(WorldMigrationPlanCodec::Encode(plan, &bytes) == ErrorCode::SUCCESS, "确切默认或单独及双版本升级计划合法");
        auto inputs = execution::Inputs(plan, false);
        if (mode == 0) std::reverse(inputs.defaults.begin(), inputs.defaults.end());
        else inputs.defaults.at(1).selection = WorldMigrationNewRuleSelection{execution::Counter(3, 9)};
        WorldPreparedMigration prepared;
        std::string error;
        const auto boundary = owner->CaptureAdoptionBoundary();
        Check(WorldMigrationExecution::Prepare(*owner, source, bytes, inputs, &prepared, &error) == ErrorCode::SUCCESS &&
            owner->MatchesAdoptionBoundary(boundary), "默认选择重排或真实升级可准备且正式状态不变");
        Check(WorldMigrationExecution::Adopt(*owner, prepared).Applied() && owner->ExportCheckpoint() == target,
            "默认重排或真实升级完整采用指定边界");
        const auto receipt = owner->SubmitAction(fixture::Request(*owner, 11, 200));
        const u64 expected_version = mode == 0 ? 2 : 3;
        const u64 expected_increment = mode == 0 ? 1 : 9;
        Check(receipt.Succeeded() && receipt.rule_source == fixture::RuleSource(expected_version) &&
            std::get<u64>(owner->ReadField({1}, 2)->StorageValue()) == 9 + expected_increment,
            "实际新行动按保留默认或升级后的真实新定义结算");
    }
    auto owner = fixture::Source(false, false, true);
    WorldMigrationSource source;
    fixture::Capture(owner->ExportCheckpoint(), &source);
    WorldMigrationPlanDocument plan;
    fixture::Plan(source, *source.Checkpoint(), &plan);
    std::vector<u8> bytes;
    Check(WorldMigrationPlanCodec::Encode(plan, &bytes) == ErrorCode::SUCCESS, "空规则同版本完整KEEP计划合法");
    auto inputs = execution::Inputs(plan, false);
    inputs.defaults.clear(); inputs.historical.clear();
    WorldPreparedMigration prepared;
    std::string error;
    Check(WorldMigrationExecution::Prepare(*owner, source, bytes, inputs, &prepared, &error) == ErrorCode::SUCCESS,
        "空规则合法同版本准备并启用目录");
    const auto boundary = owner->CaptureAdoptionBoundary();
    const auto* old_report = prepared.Report();
    const auto* old_target = prepared.TargetCheckpoint();
    inputs.defaults.push_back({11, WorldMigrationNewRuleSelection{execution::Counter(3, 9)}});
    Check(WorldMigrationExecution::Prepare(*owner, source, bytes, inputs, &prepared, &error) ==
        ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH && !error.empty(), "空规则同版本拒绝新增默认");
    Check(owner->MatchesAdoptionBoundary(boundary) && prepared.Report() == old_report && prepared.TargetCheckpoint() == old_target,
        "空规则拒绝保留完整所有者及非空候选");
    Check(WorldMigrationExecution::Adopt(*owner, prepared).Applied() && owner->ExportCheckpoint() == *source.Checkpoint(),
        "空规则原合法候选拒绝后仍可采用");
    WorldMigrationCapture captured;
    Check(owner->CaptureMigrationBoundary(&captured) == ErrorCode::SUCCESS && captured.DefaultRuleCount() == 0 &&
        captured.RuleEntryCount() == 0, "空规则采用后实际默认及历史目录均保持空");
}

}
int main() {
    SuccessAndLifecycle();
    SourceAndRegistryFailures();
    StaleAndJournal();
    EveryFieldReference();
    DirectoryCommitAndCapacity();
    ActualDecisionAndSharedReference();
    AllExecutionAliases();
    VersionAndEmptyBoundaries();
    IntegerAndFixedInputOwnership();
    QueryHostBehavior();
    SameVersionDefaultProtection();
    DefaultNoOpAndVersionControls();
    std::printf("migration execution checks=%u failures=0\n", checks);
}
