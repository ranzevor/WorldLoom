#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_fixtures.hpp"
#include "../support/world_runtime_catalog_fixtures.hpp"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
unsigned checks = 0;
const char* stage = "initial";
constexpr u64 kSourceBytes = 25;

void Check(bool value, const char* reason) {
    ++checks;
    if (!value) {
        std::fprintf(stderr, "FAIL stage=%s check=%u %s\n", stage, checks, reason);
        std::exit(2);
    }
}

RuleDefinition CompositeCounter() {
    auto rule = execution::Counter(2);
    rule.composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
    rule.companions.push_back([](const ActionSnapshot& view) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{2})}};
        return result;
    });
    rule.reactions.push_back([](const ActionSnapshot& view) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        if (view.entities.at(view.request.actor).fields.at(1) == PropertyValue(i64{42}))
            result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{1})}};
        return result;
    });
    return RuleDefinition(rule);
}

struct Case {
    std::unique_ptr<WorldRuntime> owner;
    WorldMigrationSource source;
    WorldCheckpoint target;
    WorldMigrationPlanDocument plan;
    std::vector<u8> bytes;
    WorldMigrationExecutionInputs inputs;

    explicit Case(bool keep = true, u64 amount = 1, bool composite = false)
        : owner(fixture::Source(false)) {
        if (composite || amount != 1)
            Check(owner->RegisterRuleSet(11, composite ? CompositeCounter() : execution::Counter(2, amount)) ==
                ErrorCode::SUCCESS, "未启用来源安装确切实际默认");
        Rebuild(keep);
    }
    void Rebuild(bool keep) {
        fixture::Capture(owner->ExportCheckpoint(), &source);
        if (keep) {
            target = *source.Checkpoint();
            fixture::Plan(source, target, &plan);
            Check(WorldMigrationPlanCodec::Encode(plan, &bytes) == ErrorCode::SUCCESS, "完整KEEP计划真实编码");
        } else execution::Plan(source, &target, &plan, &bytes);
        inputs = execution::Inputs(plan, false);
    }
};

void Prepare(Case& value, WorldPreparedMigration* output, const WorldMigrationExecutionOptions& options = {}) {
    std::string error;
    const auto code = WorldMigrationExecution::Prepare(*value.owner, value.source, value.bytes, value.inputs, output, &error, options);
    if (code != ErrorCode::SUCCESS) std::fprintf(stderr, "prepare_code=%u reason=%s\n", static_cast<unsigned>(code), error.c_str());
    Check(code == ErrorCode::SUCCESS && output->HasValue(), "正式Prepare交付完整目录候选");
}

void Enable(Case& value, const WorldMigrationExecutionOptions& options = {}) {
    WorldPreparedMigration prepared;
    Prepare(value, &prepared, options);
    Check(prepared.Report()->rules.size() == 3, "默认两项及实际旧历史形成三条完整来源");
    Check(WorldMigrationExecution::Adopt(*value.owner, prepared).Applied(), "正式Adopt共同启用目录");
}

void CheckActual(WorldRuntime& owner, RuleId id, u64 amount, bool composite = false) {
    const auto before = owner.CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> probe;
    Check(owner.CloneForCheckpoint(before.checkpoint, &probe) == ErrorCode::SUCCESS, "受控独立候选保留实际默认");
    const auto original = std::get<u64>(before.checkpoint.entities.at({1}).fields.at(2).StorageValue());
    const auto receipt = probe->SubmitAction(fixture::Request(*probe, id, 700));
    Check(receipt.Succeeded() && probe->ReadField({1}, 2) == PropertyValue(original + amount), "真实规则效果区分旧新回调");
    if (composite) Check(probe->ReadField({2}, 1) == PropertyValue(i64{43}), "真实伴随与反应共同采用");
    Check(owner.MatchesAdoptionBoundary(before), "独立实际执行保护正式来源及代数");
}

void CheckHistoricalActual(WorldRuntime& owner, const RuleImplementationSource& source, u64 amount) {
    const auto before = owner.CaptureAdoptionBoundary();
    const auto rule = owner.ResolveHistoricalRule(11, source);
    Check(rule && rule->source == source, "历史解析取得确切完整来源的独立定义");
    ActionSnapshot snapshot;
    static_cast<WorldSnapshot&>(snapshot) = owner.Snapshot();
    snapshot.request = fixture::Request(owner, 11, 702);
    const auto result = rule->evaluator(snapshot);
    const std::vector<StateMutation> expected{{{1}, 2, MutationOp::ADD, PropertyValue(amount)}};
    Check(result.state == ActionState::COMPLETED && result.mutations == expected,
        "历史实际定义保留原回调数值，不能只保留selector文字");
    Check(owner.MatchesAdoptionBoundary(before), "历史独立定义评估不改变正式状态或默认");
}

struct PreparedBefore {
    const WorldCheckpoint* source_view;
    const WorldCheckpoint* target_view;
    const WorldMigrationExecutionReport* report_view;
    WorldCheckpoint source;
    WorldCheckpoint target;
    std::vector<u8> plan;

    explicit PreparedBefore(const WorldPreparedMigration& value)
        : source_view(value.SourceCheckpoint()), target_view(value.TargetCheckpoint()), report_view(value.Report()),
          source(*source_view), target(*target_view), plan(value.PlanBytes().begin(), value.PlanBytes().end()) {}
    void CheckUnchanged(const WorldPreparedMigration& value) const {
        Check(value.SourceCheckpoint() == source_view && value.TargetCheckpoint() == target_view && value.Report() == report_view &&
            *value.SourceCheckpoint() == source && *value.TargetCheckpoint() == target &&
            std::vector<u8>(value.PlanBytes().begin(), value.PlanBytes().end()) == plan, "拒绝保持非空旧Prepared及原计划");
    }
};

void RejectPrepare(Case& value, const WorldMigrationExecutionInputs& inputs, const WorldMigrationExecutionOptions& options,
    ErrorCode expected) {
    WorldPreparedMigration old;
    Prepare(value, &old);
    const PreparedBefore previous(old);
    const auto boundary = value.owner->CaptureAdoptionBoundary();
    const auto descriptor = *value.source.Describe();
    const auto original_bytes = value.bytes;
    std::string error;
    Check(WorldMigrationExecution::Prepare(*value.owner, value.source, value.bytes, inputs, &old, &error, options) == expected,
        "正式Prepare按具体原因拒绝");
    previous.CheckUnchanged(old);
    Check(value.owner->MatchesAdoptionBoundary(boundary) && *value.source.Describe() == descriptor && value.bytes == original_bytes,
        "拒绝保持实际owner和借用source/plan");
    CheckActual(*value.owner, 11, 1);
}

void ExactCallbacksAndBytes() {
    stage = "callbacks-exact-plus-one";
    Case composite(true, 1, true);
    WorldMigrationExecutionOptions options;
    options.max_rule_callbacks = 5;
    Enable(composite, options);
    CheckActual(*composite.owner, 11, 1, true);
    const auto full = composite.owner->CaptureAdoptionBoundary();
    Check(composite.owner->RegisterRuleSet(11, execution::Counter(3)) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED &&
        composite.owner->MatchesAdoptionBoundary(full), "五个真实主伴随反应回调恰满后再加一个拒绝");
    Check(composite.owner->ResolveHistoricalRule(11, fixture::RuleSource(1)) != nullptr &&
        composite.owner->ResolveHistoricalRule(11, fixture::RuleSource(2)) != nullptr &&
        composite.owner->ResolveHistoricalRule(11, fixture::RuleSource(3)) == nullptr, "回调超额保持旧目录且不残留新条目");
    CheckActual(*composite.owner, 11, 1, true);
    Case too_few_callbacks;
    options.max_rule_callbacks = 2;
    RejectPrepare(too_few_callbacks, too_few_callbacks.inputs, options, ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED);

    stage = "source-bytes-exact-plus-one";
    Case text;
    Check(fixture::RuleSource().id.size() == 6 && std::string("migration-rel").size() + 2 * fixture::RuleSource().id.size() == kSourceBytes,
        "来源字节包含NUL和非UTF8原字节，三条恰为25字节");
    options = {};
    options.max_rule_source_bytes = kSourceBytes;
    Enable(text, options);
    auto one_byte = execution::Counter(1, 2);
    one_byte.source = {"n", 1, 9101};
    const auto text_full = text.owner->CaptureAdoptionBoundary();
    Check(text.owner->RegisterRuleSet(51, one_byte) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED &&
        text.owner->MatchesAdoptionBoundary(text_full) && !text.owner->HasRule(51) &&
        text.owner->ResolveHistoricalRule(51, one_byte.source) == nullptr,
        "25字节恰满后新增一字节来源拒绝且无残留");
    Case one_short;
    options.max_rule_source_bytes = kSourceBytes - 1;
    RejectPrepare(one_short, one_short.inputs, options, ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED);
    CheckActual(*text.owner, 11, 1);
}

void FullSharedMerge() {
    stage = "full-shared-merge";
    Case value;
    WorldMigrationExecutionOptions options;
    options.max_rule_entries = 3;
    options.max_rule_callbacks = 3;
    options.max_rule_source_bytes = kSourceBytes;
    Enable(value, options);
    const auto before = value.owner->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> candidate;
    Check(value.owner->CloneForCheckpoint(before.checkpoint, &candidate) == ErrorCode::SUCCESS, "恰满目录受控Clone共享身份");
    Check(candidate->SubmitAction(fixture::Request(*candidate, 11, 701)).Succeeded(), "候选真实续演化");
    const auto future = candidate->ExportCheckpoint();
    Check(value.owner->CommitCandidateIfUnchanged(before, *candidate) == ErrorCode::SUCCESS &&
        value.owner->ExportCheckpoint() == future && candidate->ExportCheckpoint() == future,
        "全部三条同身份重叠只计一次，恰满目录低层采用成功");
    WorldMigrationCapture captured;
    Check(value.owner->CaptureMigrationBoundary(&captured) == ErrorCode::SUCCESS && captured.RuleEntryCount() == 3 &&
        captured.DefaultRuleCount() == 2, "共同采用不重复历史条目且保留实际默认");
    Check(value.owner->CommitCandidateIfUnchanged(before, *candidate) == ErrorCode::ERR_WORLD_STALE_REVISION,
        "旧低层边界不能重复采用");
    CheckActual(*value.owner, 11, 1);
}

void UnionCapacity() {
    for (unsigned axis = 0; axis < 3; ++axis) {
        stage = axis == 0 ? "union-entries" : axis == 1 ? "union-callbacks" : "union-source-bytes";
        Case value;
        WorldMigrationExecutionOptions options;
        if (axis == 0) options.max_rule_entries = 4;
        else if (axis == 1) options.max_rule_callbacks = 4;
        else options.max_rule_source_bytes = kSourceBytes + 1;
        Enable(value, options);
        std::unique_ptr<WorldRuntime> candidate;
        Check(value.owner->CloneForCheckpoint(value.owner->ExportCheckpoint(), &candidate) == ErrorCode::SUCCESS,
            "共同旧目录构造两端独立候选");
        auto left = execution::Counter(1, 2); left.source = {"l", 1, 9201};
        auto right = execution::Counter(1, 4); right.source = {"r", 1, 9202};
        Check(value.owner->RegisterRuleSet(51, left) == ErrorCode::SUCCESS &&
            candidate->RegisterRuleSet(52, right) == ErrorCode::SUCCESS, "两端单独新增一条均满足持有额度");
        const auto owner_before = value.owner->CaptureAdoptionBoundary();
        const auto candidate_before = candidate->CaptureAdoptionBoundary();
        Check(value.owner->CommitCandidateIfUnchanged(owner_before, *candidate) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED &&
            value.owner->MatchesAdoptionBoundary(owner_before) && candidate->MatchesAdoptionBoundary(candidate_before),
            "去重并集超一项、一个回调或一字节时保护两端完整边界");
        Check(value.owner->ResolveHistoricalRule(51, left.source) != nullptr && value.owner->ResolveHistoricalRule(52, right.source) == nullptr &&
            candidate->ResolveHistoricalRule(52, right.source) != nullptr && candidate->ResolveHistoricalRule(51, left.source) == nullptr,
            "合并超额不交付半份目录");
        Check(!value.owner->HasRule(52) && !candidate->HasRule(51), "合并超额不泄漏另一端的默认绑定");
        CheckActual(*value.owner, 51, 2);
        CheckActual(*candidate, 52, 4);
    }
}

void CapturePreflight() {
    stage = "capture-before-converter";
    Case value;
    auto dormant = execution::Counter(1, 2);
    dormant.source = {"d", 1, 9301};
    Check(value.owner->RegisterRuleSet(53, dormant) == ErrorCode::SUCCESS, "安装尚无行动历史的实际默认");
    value.Rebuild(true);
    const auto missing_default = value.inputs;
    value.inputs.defaults.push_back({53, WorldMigrationCapturedRuleSelection{dormant.source}});
    bool referenced = false;
    for (const auto& selector : value.plan.old_rules) if (selector.rule_id == 53) referenced = true;
    Check(!referenced, "未引用默认不能由plan旧历史集合推断");
    auto calls = std::make_shared<unsigned>(0);
    auto& global = std::get<WorldMigrationGlobalExecutor>(value.inputs.registrations.front().executor);
    const auto execute = global.execute;
    global.execute = [calls, execute](const auto& source, const auto& plan, auto* output, auto* error) {
        ++*calls;
        return execute(source, plan, output, error);
    };
    WorldPreparedMigration old;
    Prepare(value, &old);
    unsigned selected_dormant = 0;
    for (const auto& rule : old.Report()->rules)
        if (rule.selector.rule_id == 53 && rule.selector.source == dormant.source &&
            rule.is_target_default && rule.origin == WorldMigrationRuleOrigin::LIVE_DEFAULT) ++selected_dormant;
    Check(old.Report()->rules.size() == 4 && selected_dormant == 1, "完整KEEP保留未被旧历史引用的确切实际默认");
    Check(*calls == 1, "计数包装仍执行真实转换器");
    const PreparedBefore previous(old);
    const auto before = value.owner->CaptureAdoptionBoundary();
    const auto source_before = *value.source.Describe();
    const auto bytes_before = value.bytes;
    std::string error;
    Check(WorldMigrationExecution::Prepare(*value.owner, value.source, value.bytes, missing_default, &old, &error) ==
        ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH && !error.empty(), "同双版本遗漏未引用默认仍精确拒绝");
    previous.CheckUnchanged(old);
    Check(value.owner->MatchesAdoptionBoundary(before) && *value.source.Describe() == source_before && value.bytes == bytes_before,
        "遗漏默认拒绝保护完整来源、旧候选及原计划");
    CheckActual(*value.owner, 53, 2);
    for (unsigned axis = 0; axis < 3; ++axis) {
        WorldMigrationExecutionOptions options;
        if (axis == 0) options.max_rule_entries = 2;
        else if (axis == 1) options.max_rule_callbacks = 2;
        else options.max_rule_source_bytes = 19;
        *calls = 0;
        std::string error;
        Check(WorldMigrationExecution::Prepare(*value.owner, value.source, value.bytes, value.inputs, &old, &error, options) ==
            ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED && *calls == 0 && value.owner->MatchesAdoptionBoundary(before),
            "首次捕获默认并集超额在实际转换回调前拒绝");
        Check(value.owner->ResolveHistoricalRule(11, fixture::RuleSource(2)) == nullptr,
            "首次捕获失败不向正式旧目录写入定义");
        previous.CheckUnchanged(old);
    }
    Check(value.owner->RegisterRuleSet(11, execution::Counter(2)) == ErrorCode::SUCCESS,
        "失败Prepare不提前启用正式目录或封闭旧低层重绑");
}

void IndependentInitialIdentity() {
    stage = "initial-and-independent-identity";
    Case owner(true, 1), other(true, 5);
    Check(owner.owner->ExportCheckpoint() == other.owner->ExportCheckpoint(), "相同完整CP对应不同实际默认");
    Enable(other);
    CheckActual(*owner.owner, 11, 1);
    CheckActual(*other.owner, 11, 5);
    auto before = owner.owner->CaptureAdoptionBoundary();
    const auto other_before = other.owner->CaptureAdoptionBoundary();
    Check(owner.owner->CommitCandidateIfUnchanged(before, *other.owner) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        owner.owner->MatchesAdoptionBoundary(before) && other.owner->MatchesAdoptionBoundary(other_before),
        "首次低层启用不能把同selector另一实际回调冒认为owner默认");
    Enable(owner);
    before = owner.owner->CaptureAdoptionBoundary();
    Check(owner.owner->CommitCandidateIfUnchanged(before, *other.owner) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        owner.owner->MatchesAdoptionBoundary(before) && other.owner->MatchesAdoptionBoundary(other_before),
        "双方独立初次封闭后同selector仍须共享实际条目身份");
    CheckActual(*owner.owner, 11, 1);
    CheckActual(*other.owner, 11, 5);
}

void PublishedVersionAndHistoricalSelectors() {
    stage = "published-version-history";
    Case normal;
    auto replacement = normal.inputs;
    auto changed = execution::Counter(2, 5);
    replacement.defaults[1].selection = WorldMigrationNewRuleSelection{changed};
    RejectPrepare(normal, replacement, {}, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);
    ++changed.source.content_fingerprint;
    replacement.defaults[1].selection = WorldMigrationNewRuleSelection{changed};
    RejectPrepare(normal, replacement, {}, ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH);

    Case legacy;
    auto actual = execution::Counter(2, 3);
    ++actual.source.content_fingerprint;
    Check(legacy.owner->RegisterRuleSet(11, actual) == ErrorCode::SUCCESS &&
        legacy.owner->SubmitAction(fixture::Request(*legacy.owner, 11, 710)).Succeeded(), "旧未启用路径真实产生同版本另一指纹历史");
    legacy.Rebuild(true);
    legacy.inputs.historical.push_back({11, execution::Counter(2)});
    legacy.inputs.defaults[1].selection = WorldMigrationCapturedRuleSelection{actual.source};
    WorldPreparedMigration prepared;
    Case sentinel;
    Prepare(sentinel, &prepared);
    const PreparedBefore old_output(prepared);
    const auto owner_before = legacy.owner->CaptureAdoptionBoundary();
    const auto source_before = *legacy.source.Describe();
    const auto checkpoint_before = *legacy.source.Checkpoint();
    const auto plan_before = legacy.bytes;
    WorldMigrationCapture captured;
    Check(legacy.owner->CaptureMigrationBoundary(&captured) == ErrorCode::SUCCESS &&
        !legacy.owner->GetCatalogLimits() && !checkpoint_before.actions.empty() && !checkpoint_before.receipts.empty(),
        "未启用来源保留同发布版本不同指纹的真实非空行动与cache历史");
    std::string diagnostic;
    const auto code = WorldMigrationExecution::Prepare(*legacy.owner, legacy.source, legacy.bytes, legacy.inputs,
        &prepared, &diagnostic);
    Check(legacy.owner->MatchesAdoptionBoundary(owner_before) && legacy.owner->MatchesMigrationBoundary(captured) &&
        *legacy.source.Describe() == source_before && *legacy.source.Checkpoint() == checkpoint_before && legacy.bytes == plan_before,
        "首次封闭的成功或拒绝均不修改正式来源、安装或计划");
    if (code != ErrorCode::SUCCESS) {
        old_output.CheckUnchanged(prepared);
        std::fprintf(stderr, "prepare_code=%u reason=%s\n", static_cast<unsigned>(code), diagnostic.c_str());
    }
    Check(code == ErrorCode::SUCCESS && prepared.HasValue(),
        "schema1首次封闭补齐确切既有历史，不将schema2发行规则追溯施加到旧历史");
    Check(prepared.Report()->rules.size() == 4 && WorldMigrationExecution::Adopt(*legacy.owner, prepared).Applied(),
        "完整历史selector分别封闭且不归一覆盖");
    Check(legacy.owner->ResolveHistoricalRule(11, fixture::RuleSource(2)) != nullptr &&
        legacy.owner->ResolveHistoricalRule(11, actual.source) != nullptr, "同版本两项真实旧selector继续解析");
    CheckHistoricalActual(*legacy.owner, fixture::RuleSource(1), 1);
    CheckHistoricalActual(*legacy.owner, fixture::RuleSource(2), 1);
    CheckHistoricalActual(*legacy.owner, actual.source, 3);
    const auto before = legacy.owner->CaptureAdoptionBoundary();
    auto another = actual; ++another.source.content_fingerprint;
    Check(legacy.owner->RegisterRuleSet(11, another) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        legacy.owner->RegisterRuleSet(11, execution::Counter(2, 9)) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        legacy.owner->MatchesAdoptionBoundary(before), "封闭后新指纹或原完整selector不同回调均拒绝");
    CheckActual(*legacy.owner, 11, 3);
    Check(legacy.owner->RegisterRuleSet(11, execution::Counter(3, 7)) == ErrorCode::SUCCESS,
        "明确新版本实际定义可注册");
    CheckActual(*legacy.owner, 11, 7);
    Check(legacy.owner->ResolveHistoricalRule(11, fixture::RuleSource(1)) != nullptr &&
        legacy.owner->ResolveHistoricalRule(11, fixture::RuleSource(2)) != nullptr && legacy.owner->ResolveHistoricalRule(11, actual.source) != nullptr,
        "新版本不删除已封闭历史选择器");
    CheckHistoricalActual(*legacy.owner, fixture::RuleSource(2), 1);
    CheckHistoricalActual(*legacy.owner, actual.source, 3);
}

void RestoreHistoricalDependency() {
    stage = "restore-new-terminal-history";
    Case value;
    Enable(value);
    const auto before = value.owner->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> future;
    Check(value.owner->CloneForCheckpoint(before.checkpoint, &future) == ErrorCode::SUCCESS &&
        future->RegisterRuleSet(11, execution::Counter(3, 5)) == ErrorCode::SUCCESS &&
        future->SubmitAction(fixture::Request(*future, 11, 711)).Succeeded(), "共享候选通过实际新规则发布终态历史");
    const auto checkpoint = future->ExportCheckpoint();
    Check(WorldRuntime::CheckCheckpoint(checkpoint) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpointHistory(before.checkpoint, checkpoint) == ErrorCode::SUCCESS,
        "新增终态CP结构及既有历史延续真实合法");
    Check(value.owner->RestoreCheckpoint(checkpoint) == ErrorCode::ERR_WORLD_RULE_NOT_FOUND &&
        value.owner->MatchesAdoptionBoundary(before) && value.owner->ResolveHistoricalRule(11, fixture::RuleSource(3)) == nullptr,
        "普通Restore缺实际新终态定义拒绝且不污染旧目录");
    CheckActual(*value.owner, 11, 1);
    Check(value.owner->CommitCandidateIfUnchanged(before, *future) == ErrorCode::SUCCESS &&
        value.owner->ExportCheckpoint() == checkpoint && value.owner->ResolveHistoricalRule(11, fixture::RuleSource(3)) != nullptr,
        "同身份旧目录加新版本经低层共同采用补齐实际依赖");
    const auto adopted = value.owner->CaptureAdoptionBoundary();
    Check(value.owner->RestoreCheckpoint(checkpoint) == ErrorCode::SUCCESS &&
        !value.owner->MatchesAdoptionBoundary(adopted) && value.owner->ExportCheckpoint() == checkpoint,
        "已补齐目录的相同CP恢复成功且改变采用代数");
    CheckActual(*value.owner, 11, 5);
}
void Schema1DispatchPreservation() {
    stage = "schema1-dispatch-preservation";
    namespace runtime = worldloom::tests::runtime_catalog;
    auto scenario = runtime::Active();
    const auto checkpoint = scenario.owner->ExportCheckpoint();
    auto exact = runtime::Installed(checkpoint, 1, false, WorldActionDispatchPolicy::EXACT_ACTION);
    WorldMigrationSource source;
    fixture::Capture(checkpoint, &source);
    WorldMigrationPlanDocument plan;
    fixture::Plan(source, checkpoint, &plan);
    std::vector<u8> bytes;
    Check(WorldMigrationPlanCodec::Encode(plan, &bytes) == ErrorCode::SUCCESS, "旧schema1真实完整KEEP编码");
    auto inputs = execution::Inputs(plan, false);
    inputs.historical.clear();
    inputs.defaults.clear();
    inputs.defaults.push_back({runtime::kRule, WorldMigrationCapturedRuleSelection{runtime::Source(1)}});
    WorldPreparedMigration prepared;
    Check(WorldMigrationExecution::Prepare(*exact, source, bytes, inputs, &prepared) == ErrorCode::SUCCESS,
        "活动与默认一致的EXACT来源通过旧schema1真实恢复和准备");
    Check(prepared.Report()->source_restored && prepared.Report()->target_restored &&
        prepared.Report()->replayed_source_requests == checkpoint.receipts.size() &&
        prepared.Report()->replayed_target_requests == checkpoint.receipts.size(),
        "旧schema1两实际恢复完整重放缓存");
    Check(WorldMigrationExecution::Adopt(*exact, prepared).Applied() && exact->ExportCheckpoint() == checkpoint &&
        exact->GetDispatchPolicy().value == WorldActionDispatchPolicy::EXACT_ACTION,
        "旧schema1正式采用保持EXACT实际安装政策");
    Check(exact->AdvanceLongAction(scenario.action_id, ActionState::COMPLETED, 2, runtime::kTerminalKey).Succeeded(),
        "旧schema1采用后确切活动真实完成");
    auto mixed = runtime::Installed(checkpoint);
    const auto before = mixed->CaptureAdoptionBoundary();
    const auto* old_report = prepared.Report();
    const auto old_target = *prepared.TargetCheckpoint();
    inputs.defaults.clear();
    inputs.defaults.push_back({runtime::kRule, WorldMigrationCapturedRuleSelection{runtime::Source(2)}});
    Check(WorldMigrationExecution::Prepare(*mixed, source, bytes, inputs, &prepared) ==
        ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT,
        "旧schema1保持默认与活动一致守卫，不放宽合法混装EXACT来源");
    Check(prepared.Report() == old_report && *prepared.TargetCheckpoint() == old_target &&
        mixed->MatchesAdoptionBoundary(before), "旧schema1有限拒绝保护非空Prepared和完整owner边界");
    std::unique_ptr<WorldRuntime> clone;
    Check(mixed->CloneForCheckpoint(checkpoint, &clone) == ErrorCode::SUCCESS &&
        clone->GetDispatchPolicy() == mixed->GetDispatchPolicy() &&
        clone->AdvanceLongAction(scenario.action_id, ActionState::COMPLETED, 2, runtime::kTerminalKey).Succeeded(),
        "同政策普通Clone仍支持真实旧活动与新默认并存");
}
}

int main() {
    ExactCallbacksAndBytes();
    FullSharedMerge();
    UnionCapacity();
    CapturePreflight();
    IndependentInitialIdentity();
    PublishedVersionAndHistoricalSelectors();
    RestoreHistoricalDependency();
    Schema1DispatchPreservation();
    std::printf("migration catalog checks=%u failures=0\n", checks);
}
