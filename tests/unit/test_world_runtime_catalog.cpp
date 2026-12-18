#include "../support/world_runtime_catalog_fixtures.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::runtime_catalog;
unsigned checks = 0, failures = 0;
const char* stage = "initial";

void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL stage=%s check=%u %s\n", stage, checks, reason); }
}
void Require(bool ok, const char* reason) { Check(ok, reason); if (!ok) std::exit(2); }

void CheckStep(WorldRuntime& runtime, const WorldCheckpoint& before, const ActionReceipt& receipt,
    u64 version, i64 resource_delta = 0, bool terminal = false, RuleId id = fixture::kRule) {
    Require(receipt.Succeeded(), "正式行动阶段成功");
    const auto after = runtime.ExportCheckpoint();
    const u32 rounds = version == 1 ? 2u : 1u;
    Check(receipt.rule_source == fixture::Source(version, id) && receipt.reaction_rounds == rounds &&
        receipt.derived_event_count == rounds * 2, "选中完整版本来源与反应预算");
    Check(fixture::Field(after, 1) == fixture::Field(before, 1) + resource_delta &&
        fixture::Field(after, 2) == fixture::Field(before, 2) + static_cast<i64>(version) &&
        fixture::Field(after, 3) == fixture::Field(before, 3) + static_cast<i64>(version * 10) &&
        fixture::Field(after, 4) == fixture::Field(before, 4) + static_cast<i64>(version * 100),
        "主伴随反应和原预约产生版本对应效果");
    const auto& record = after.actions.at(receipt.action_id);
    const auto original = before.actions.find(receipt.action_id);
    Check(record.rule_source == fixture::Source(version, id) && record.phases.back().rule_source == receipt.rule_source &&
        record.phases.back().origin == receipt.origin && record.phases.back().reaction_rounds == rounds,
        "行动和正式阶段保留确切实现来源");
    if (original != before.actions.end())
        Check(record.phases.size() == original->second.phases.size() + 1 &&
            std::equal(original->second.phases.begin(), original->second.phases.end(), record.phases.begin()),
            "续行保留所有原阶段");
    const auto previous_active = before.active_actions.find(receipt.action_id);
    if (previous_active != before.active_actions.end()) {
        if (terminal) Check(!after.active_actions.contains(receipt.action_id), "终态移除原活动");
        else {
            const auto& active = after.active_actions.at(receipt.action_id);
            Check(active.reservations == previous_active->second.reservations &&
                active.rule_source == previous_active->second.rule_source &&
                active.start_origin == previous_active->second.start_origin,
                "续行不重新预约且保持原开始来源");
        }
    }
    std::array<unsigned, 4> created{};
    unsigned closed = 0;
    for (const auto& change : receipt.relation_changes) {
        const auto& fact = after.relations.Get()->facts.at(change.identity);
        if (change.kind == RelationEffectKind::CLOSE) {
            ++closed;
            Check(terminal && fact.closed && fact.closed->action_id == receipt.action_id &&
                before.relations.Get()->facts.contains(change.identity), "终态关闭原行动已有事实");
        } else {
            const auto contributor = std::get<i64>(fact.spec.attributes.at(32).StorageValue());
            const auto& text = std::get<std::string>(fact.spec.attributes.at(33).StorageValue());
            Require(contributor >= 1 && contributor <= 3, "关系贡献类别有效");
            ++created[static_cast<std::size_t>(contributor)];
            Check(fact.spec.attributes.at(31) == PropertyValue(static_cast<i64>(version)) &&
                text == std::string(160, version == 1 ? 'a' : 'b') && fact.created.action_id == receipt.action_id &&
                fact.created.rule_id == id && !fact.closed, "关系采用完整版本和拥有型捕获内容");
        }
    }
    unsigned expected_closed = 0;
    for (const auto& [identity, fact] : before.relations.Get()->facts) {
        const auto& retained = after.relations.Get()->facts.at(identity);
        if (terminal && !fact.closed && fact.created.action_id == receipt.action_id) {
            ++expected_closed;
            Check(retained.spec == fact.spec && retained.created == fact.created && retained.closed.has_value(),
                "关闭保留原关系事实和发行来源");
        } else Check(retained == fact, "已有非关闭事实完整保留");
    }
    Check(created[1] == 1 && created[2] == 1 && created[3] == rounds && closed == expected_closed &&
        receipt.relation_effect_count == 2 + rounds + closed &&
        after.relations.Get()->facts.size() == before.relations.Get()->facts.size() + 2 + rounds,
        "各评估器和每轮关系效果真实采用一次");
    Require(receipt.relation_contributions.size() == 2 + rounds, "关系贡献包含主伴随与每轮反应");
    Check(receipt.relation_contributions[0] == RelationContribution{RelationEvaluatorRole::PRIMARY, 0, 0, 0, closed + 1} &&
        receipt.relation_contributions[1] == RelationContribution{RelationEvaluatorRole::COMPANION, 0, 0, closed + 1, 1},
        "主伴随关系贡献范围正确");
    for (u32 round = 1; round <= rounds; ++round)
        Check(receipt.relation_contributions[round + 1] ==
            RelationContribution{RelationEvaluatorRole::REACTION, 0, round, closed + 1 + round, 1},
            "反应关系贡献按真实轮次记录");
    Check(after.events.size() == before.events.size() + 1 &&
        std::equal(before.events.begin(), before.events.end(), after.events.begin()) &&
        after.events.back().origin == receipt.origin, "正式发布保留完整旧事件并追加本阶段");
    Check(WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS, "正式结果完整检查点结构有效");
}

void ExerciseSplit(WorldRuntime& runtime, ActionId old_action, ActionState next = ActionState::WAITING) {
    auto before = runtime.ExportCheckpoint();
    const u64 key = 8000 + before.revision * 4;
    const auto old = runtime.AdvanceLongAction(old_action, next, before.time + 1, key);
    CheckStep(runtime, before, old, 1);
    before = runtime.ExportCheckpoint();
    const auto current = runtime.SubmitAction(fixture::Request(runtime, key + 1));
    CheckStep(runtime, before, current, 2);
}

void TestOwnedDispatchAndReplay() {
    stage = "owned-same-rule-dispatch";
    auto source = fixture::Active();
    const auto checkpoint = source.owner->ExportCheckpoint();
    auto counts = std::make_shared<fixture::EvaluationCounts>();
    std::unique_ptr<WorldRuntime> runtime;
    {
        auto installation = fixture::Installation(checkpoint, 2, true, WorldActionDispatchPolicy::EXACT_ACTION, counts);
        Require(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, installation, &runtime) == ErrorCode::SUCCESS,
            "v1真实活动由v2默认和v1历史冷恢复");
    }
    Require(runtime && runtime->ExportCheckpoint() == checkpoint &&
        fixture::CheckInstalled(*runtime, WorldActionDispatchPolicy::EXACT_ACTION), "销毁输入后完整目录与政策有效");
    Check(counts->Total() == 0, "安装不执行宿主规则");
    auto before = runtime->ExportCheckpoint();
    Check(runtime->StartLongAction(source.start_request) == source.start_receipt &&
        runtime->AdvanceLongAction(source.action_id, ActionState::RUNNING, 1, fixture::kRunningKey) == source.running_receipt &&
        runtime->ExportCheckpoint() == before && counts->Total() == 0, "默认改变后重放完整原启动和推进回执");
    const auto waiting = runtime->AdvanceLongAction(source.action_id, ActionState::WAITING, 2, 201);
    CheckStep(*runtime, before, waiting, 1);
    Check(counts->primary == 1 && counts->companion == 1 && counts->reaction == 3,
        "历史完整回调按两轮和停止轮真实执行");
    before = runtime->ExportCheckpoint();
    const auto evaluated = counts->Total();
    Check(runtime->AdvanceLongAction(source.action_id, ActionState::WAITING, 2, 201) == waiting &&
        runtime->ExportCheckpoint() == before && counts->Total() == evaluated, "历史推进缓存重放不评估不重复发布");
    auto request = fixture::Request(*runtime, 202);
    const auto submitted = runtime->SubmitAction(request);
    CheckStep(*runtime, before, submitted, 2);
    before = runtime->ExportCheckpoint();
    const auto after_submit_evaluated = counts->Total();
    Check(runtime->SubmitAction(request) == submitted && runtime->ExportCheckpoint() == before &&
        counts->Total() == after_submit_evaluated, "新默认即时行动重放完整回执");
    request = fixture::Request(*runtime, 203, ActionState::RUNNING);
    const auto started = runtime->StartLongAction(request);
    CheckStep(*runtime, before, started, 2, -7);
    Check(runtime->ExportCheckpoint().active_actions.at(started.action_id).reservations ==
        std::vector<StateMutation>{{{1}, 1, MutationOp::ADD, PropertyValue(i64{-7})}}, "新长行动采用v2原预约");
    before = runtime->ExportCheckpoint();
    const auto after_start_evaluated = counts->Total();
    Check(runtime->StartLongAction(request) == started && runtime->ExportCheckpoint() == before &&
        counts->Total() == after_start_evaluated, "新长行动启动重放不再次预约");
    Check(source.owner->ExportCheckpoint() == checkpoint, "冷恢复及执行保持真实来源实例");
}

void TestTerminalDispatch() {
    for (const auto terminal : {ActionState::COMPLETED, ActionState::CANCELLED}) {
        stage = terminal == ActionState::COMPLETED ? "historical-complete" : "historical-cancel";
        auto source = fixture::Active();
        auto counts = std::make_shared<fixture::EvaluationCounts>();
        auto runtime = fixture::Installed(source.owner->ExportCheckpoint(), 2, true,
            WorldActionDispatchPolicy::EXACT_ACTION, counts);
        auto before = runtime->ExportCheckpoint();
        const auto receipt = runtime->AdvanceLongAction(source.action_id, terminal, 2, 301);
        CheckStep(*runtime, before, receipt, 1, terminal == ActionState::CANCELLED ? 3 : 0, true);
        before = runtime->ExportCheckpoint();
        const auto evaluated = counts->Total();
        Check(runtime->AdvanceLongAction(source.action_id, terminal, 2, 301) == receipt &&
            runtime->ExportCheckpoint() == before && counts->Total() == evaluated,
            "完成和取消缓存保留原回执且不再次释放预约");
        Check(runtime->AdvanceLongAction(source.action_id, terminal, 2, 302).error_code ==
            ErrorCode::ERR_WORLD_ACTION_NOT_FOUND && runtime->ExportCheckpoint() == before &&
            counts->Total() == evaluated, "不同请求不能复活终态行动");
        const auto current = runtime->SubmitAction(fixture::Request(*runtime, 303));
        CheckStep(*runtime, before, current, 2);
    }
}

void TestActualBudgetRejection() {
    stage = "actual-complete-definition-budgets";
    auto source = fixture::Active();
    const auto checkpoint = source.owner->ExportCheckpoint();
    auto installation = fixture::Installation(checkpoint);
    auto& limited = installation.installation.rules.at(fixture::kRule);
    limited.source.id += "/derived-limited";
    limited.source.content_fingerprint += 1000;
    limited.budget.max_derived_events = 1;
    std::unique_ptr<WorldRuntime> runtime;
    Require(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, installation, &runtime) == ErrorCode::SUCCESS,
        "完整非零受限预算定义合法安装");
    auto before = runtime->ExportCheckpoint();
    CheckStep(*runtime, before, runtime->AdvanceLongAction(source.action_id, ActionState::WAITING, 2), 1);
    before = runtime->ExportCheckpoint();
    const auto boundary = runtime->CaptureAdoptionBoundary();
    Check(runtime->SubmitAction(fixture::Request(*runtime, 351)).error_code ==
        ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED && runtime->MatchesAdoptionBoundary(boundary) &&
        runtime->ExportCheckpoint() == before, "新默认派生预算拒绝且不发布候选");
    Check(runtime->StartLongAction(fixture::Request(*runtime, 352, ActionState::RUNNING)).error_code ==
        ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED && runtime->MatchesAdoptionBoundary(boundary) &&
        runtime->ExportCheckpoint() == before, "新默认启动派生预算拒绝且不扣预约");
    auto initial = fixture::Initial();
    const auto empty = initial->ExportCheckpoint();
    auto round_installation = fixture::Installation(empty, 1, false);
    auto& round_limited = round_installation.installation.rules.at(fixture::kRule);
    round_limited.source.id += "/round-limited";
    round_limited.source.content_fingerprint += 1000;
    round_limited.budget.max_reaction_rounds = 1;
    Require(WorldRuntime::CreateFromCheckpointWithCatalog(empty, round_installation, &runtime) == ErrorCode::SUCCESS,
        "一轮非零预算定义合法安装");
    const auto limited_before = runtime->ExportCheckpoint();
    Check(runtime->SubmitAction(fixture::Request(*runtime, 353)).error_code ==
        ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED && runtime->ExportCheckpoint() == limited_before,
        "真实两轮反应超额拒绝完整候选");
}

void TestHistoricalOnlyRule() {
    stage = "historical-only-rule-id";
    auto source = fixture::Active();
    const auto checkpoint = source.owner->ExportCheckpoint();
    auto installation = fixture::Installation(checkpoint);
    installation.installation.rules.clear();
    installation.installation.rules.emplace(22, fixture::Rule(2, {}, 22));
    std::unique_ptr<WorldRuntime> runtime;
    Require(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, installation, &runtime) == ErrorCode::SUCCESS,
        "历史活动RuleId无需出现在默认map");
    auto before = runtime->ExportCheckpoint();
    CheckStep(*runtime, before, runtime->AdvanceLongAction(source.action_id, ActionState::WAITING, 2), 1);
    before = runtime->ExportCheckpoint();
    Check(runtime->SubmitAction(fixture::Request(*runtime)).error_code == ErrorCode::ERR_WORLD_RULE_NOT_FOUND &&
        runtime->ExportCheckpoint() == before, "新请求不把历史目录当作默认");
    CheckStep(*runtime, before, runtime->SubmitAction(fixture::Request(*runtime, 0, ActionState::PROPOSED, 22)), 2, 0, false, 22);
}

void TestPropagation() {
    stage = "policy-and-catalog-propagation";
    Check(!WorldMigrationCapture{}.DispatchPolicy() && !WorldForkSeed{}.DispatchPolicy(), "空封闭捕获无政策视图");
    auto source = fixture::Active();
    auto owner = fixture::Installed(source.owner->ExportCheckpoint());
    const auto initial = owner->ExportCheckpoint();
    WorldMigrationCapture capture;
    WorldForkSeed seed;
    Require(owner->CaptureMigrationBoundary(&capture) == ErrorCode::SUCCESS && owner->MatchesMigrationBoundary(capture) &&
        owner->CaptureForkSeed(&seed) == ErrorCode::SUCCESS, "实际捕获完整目录政策及分叉种子");
    Check(capture.DispatchPolicy() == owner->GetDispatchPolicy() && seed.DispatchPolicy() == owner->GetDispatchPolicy() &&
        capture.DefaultRule(fixture::kRule) && fixture::CheckDefinition(*capture.DefaultRule(fixture::kRule), 2) &&
        capture.FindRule(fixture::kRule, fixture::Source(1)) && capture.RuleEntryCount() == 2,
        "capture与seed反映EXACT安装而非默认空政策");
    std::unique_ptr<WorldRuntime> clone;
    Require(owner->CloneForCheckpoint(initial, &clone) == ErrorCode::SUCCESS &&
        fixture::CheckInstalled(*clone, WorldActionDispatchPolicy::EXACT_ACTION), "同配置clone继承完整目录政策");
    ExerciseSplit(*clone, source.action_id);
    Check(owner->ExportCheckpoint() == initial && owner->MatchesMigrationBoundary(capture), "clone演化不改变来源捕获");
    const auto future = clone->ExportCheckpoint();
    Require(owner->RestoreCheckpoint(future) == ErrorCode::SUCCESS && owner->ExportCheckpoint() == future &&
        fixture::CheckInstalled(*owner, WorldActionDispatchPolicy::EXACT_ACTION), "普通Restore保留owner政策与目录");
    ExerciseSplit(*owner, source.action_id, ActionState::RUNNING);
    Check(!owner->MatchesMigrationBoundary(capture), "正式恢复和行动使原capture陈旧");

    auto adopter = fixture::Installed(initial);
    const auto boundary = adopter->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> candidate;
    Require(adopter->CloneForCheckpoint(initial, &candidate) == ErrorCode::SUCCESS, "同政策候选继承共享定义身份");
    ExerciseSplit(*candidate, source.action_id);
    const auto candidate_checkpoint = candidate->ExportCheckpoint();
    Require(adopter->CommitCandidateIfUnchanged(boundary, *candidate, nullptr, &candidate_checkpoint) == ErrorCode::SUCCESS &&
        adopter->ExportCheckpoint() == candidate_checkpoint && candidate->ExportCheckpoint() == candidate_checkpoint &&
        fixture::CheckInstalled(*adopter, WorldActionDispatchPolicy::EXACT_ACTION), "同政策Commit采用完整候选且保护候选");
    ExerciseSplit(*adopter, source.action_id, ActionState::RUNNING);

    auto parent = fixture::Installed(initial);
    WorldForkSeed historical;
    Require(parent->CaptureForkSeed(&historical) == ErrorCode::SUCCESS, "实际EXACT种子捕获");
    auto copied_seed = historical;
    Require(parent->RegisterRuleSet(22, fixture::Rule(2, {}, 22)) == ErrorCode::SUCCESS,
        "捕获后正式新增另一默认规则");
    Check(parent->GetDispatchPolicy() == WorldRuntimeDispatchPolicy{1, WorldActionDispatchPolicy::EXACT_ACTION},
        "普通注册保持EXACT政策");
    std::unique_ptr<WorldRuntime> current_branch, seeded_branch;
    Require(parent->CloneForBranch({fixture::kAddress.world_id, 2}, &current_branch) == ErrorCode::SUCCESS &&
        parent->CloneForBranch({fixture::kAddress.world_id, 3}, copied_seed, &seeded_branch) == ErrorCode::SUCCESS,
        "当前及显式同配置seed分支建立");
    Require(fixture::CheckInstalled(*seeded_branch, WorldActionDispatchPolicy::EXACT_ACTION), "seed分支继承捕获时完整目录");
    Check(current_branch->GetDispatchPolicy() == copied_seed.DispatchPolicy(), "当前分支继承EXACT政策");
    ExerciseSplit(*current_branch, source.action_id);
    ExerciseSplit(*seeded_branch, source.action_id);
    auto before = seeded_branch->ExportCheckpoint();
    Check(seeded_branch->SubmitAction(fixture::Request(*seeded_branch, 0, ActionState::PROPOSED, 22)).error_code ==
        ErrorCode::ERR_WORLD_RULE_NOT_FOUND && seeded_branch->ExportCheckpoint() == before,
        "显式seed分支不借用父后续新增默认");
    before = current_branch->ExportCheckpoint();
    CheckStep(*current_branch, before, current_branch->SubmitAction(fixture::Request(*current_branch, 0,
        ActionState::PROPOSED, 22)), 2, 0, false, 22);
    auto alien = fixture::Installed(initial);
    auto output = fixture::NonemptyOutput();
    const auto pointer = output.get(); const auto old_output = output->ExportCheckpoint();
    Check(alien->CloneForBranch({fixture::kAddress.world_id, 4}, historical, &output) ==
        ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && output.get() == pointer && output->ExportCheckpoint() == old_output,
        "独立同址owner不能使用另一owner种子且保护非空输出");
    alignas(WorldRuntime) std::array<std::byte, sizeof(WorldRuntime)> storage{};
    auto* original_owner = std::construct_at(reinterpret_cast<WorldRuntime*>(storage.data()), fixture::kAddress,
        4, 0, 2, 3, fixture::Options());
    Require(original_owner->CreateEntity({1}, {{1, PropertyValue(i64{100})}}).Succeeded() &&
        original_owner->CreateEntity({2}, {{1, PropertyValue(i64{7})}}).Succeeded(), "同址重建来源真实建立非空实体");
    const auto original_checkpoint = original_owner->ExportCheckpoint();
    WorldForkSeed obsolete;
    Require(original_owner->CaptureForkSeed(&obsolete) == ErrorCode::SUCCESS, "重建前真实捕获种子");
    std::destroy_at(original_owner);
    auto* rebuilt_owner = std::construct_at(reinterpret_cast<WorldRuntime*>(storage.data()), fixture::kAddress,
        4, 0, 2, 3, fixture::Options());
    Require(rebuilt_owner->CreateEntity({1}, {{1, PropertyValue(i64{100})}}).Succeeded() &&
        rebuilt_owner->CreateEntity({2}, {{1, PropertyValue(i64{7})}}).Succeeded() &&
        rebuilt_owner->ExportCheckpoint() == original_checkpoint, "同对象地址同世界地址重建相同完整边界");
    Check(rebuilt_owner->CloneForBranch({fixture::kAddress.world_id, 5}, obsolete, &output) ==
        ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && output.get() == pointer && output->ExportCheckpoint() == old_output,
        "同址重建不能继承已销毁owner种子且保护非空输出");
    std::destroy_at(rebuilt_owner);
}

struct DefinitionSummary {
    RuleImplementationSource source;
    RuleCompositionPolicy composition;
    u32 rounds, derived;
    bool primary;
    std::vector<bool> companions, reactions;
    bool operator==(const DefinitionSummary&) const = default;
};
DefinitionSummary Summary(const RuleDefinition& rule) {
    DefinitionSummary result{rule.source, rule.composition, rule.budget.max_reaction_rounds,
        rule.budget.max_derived_events, static_cast<bool>(rule.evaluator), {}, {}};
    for (const auto& evaluator : rule.companions) result.companions.push_back(static_cast<bool>(evaluator));
    for (const auto& evaluator : rule.reactions) result.reactions.push_back(static_cast<bool>(evaluator));
    return result;
}
struct InstallationSummary {
    WorldAddress address;
    TimeDomainId time_domain;
    DefinitionVersion definition_version;
    TimeDomainVersion time_domain_version;
    WorldRuntimeProfile profile;
    std::optional<RelationOptions> relations;
    std::map<RuleId, DefinitionSummary> defaults;
    std::vector<std::pair<RuleId, DefinitionSummary>> historical;
    WorldRuntimeDispatchPolicy dispatch;
    WorldRuntimeCatalogLimits limits;
    bool operator==(const InstallationSummary&) const = default;
};
InstallationSummary Summary(const WorldRuntimeCatalogInstallation& supplied) {
    const auto& actual = supplied.installation;
    InstallationSummary result{actual.address, actual.time_domain, actual.definition_version,
        actual.time_domain_version, actual.profile, actual.relations, {}, {}, supplied.dispatch, supplied.limits};
    for (const auto& [id, rule] : actual.rules) result.defaults.emplace(id, Summary(rule));
    for (const auto& rule : supplied.historical) result.historical.emplace_back(rule.rule_id, Summary(rule.definition));
    return result;
}

void CheckRejected(const WorldCheckpoint& checkpoint, const WorldRuntimeCatalogInstallation& supplied,
    ErrorCode expected) {
    const auto checkpoint_before = checkpoint;
    const auto input_before = Summary(supplied);
    auto output = fixture::NonemptyOutput();
    const auto pointer = output.get();
    const auto boundary = output->CaptureAdoptionBoundary();
    const auto policy = output->GetDispatchPolicy();
    const auto limits = output->GetCatalogLimits();
    const auto code = WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, supplied, &output);
    Check(code == expected, "冷工厂按契约分类拒绝");
    Require(output.get() == pointer && output->ExportCheckpoint() == boundary.checkpoint &&
        output->MatchesAdoptionBoundary(boundary) && output->GetDispatchPolicy() == policy &&
        output->GetCatalogLimits() == limits && fixture::CheckInstalled(*output, WorldActionDispatchPolicy::DEFAULT_MATCH, 2, false),
        "拒绝保护非空旧输出身份完整状态政策额度和定义");
    Check(checkpoint == checkpoint_before && Summary(supplied) == input_before, "拒绝保护检查点和全部安装输入元信息");
    auto before = output->ExportCheckpoint();
    const auto active = before.active_actions.begin()->first;
    CheckStep(*output, before, output->AdvanceLongAction(active, ActionState::WAITING, before.time + 1, 901), 2);
    before = output->ExportCheckpoint();
    CheckStep(*output, before, output->SubmitAction(fixture::Request(*output, 902)), 2);
    auto retry = fixture::Installation(checkpoint);
    Require(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, retry, &output) == ErrorCode::SUCCESS &&
        output->ExportCheckpoint() == checkpoint && fixture::CheckInstalled(*output, WorldActionDispatchPolicy::EXACT_ACTION),
        "拒绝后同输出按真实合法安装立即重试");
}

void TestInstallationRejection() {
    stage = "installation-rejection-and-output-protection";
    auto source = fixture::Active();
    const auto checkpoint = source.owner->ExportCheckpoint();
    auto invalid = fixture::Installation(checkpoint, 2, false);
    CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_RULE_NOT_FOUND);
    invalid = fixture::Installation(checkpoint);
    ++invalid.historical.front().definition.source.content_fingerprint;
    CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_RULE_NOT_FOUND);
    invalid = fixture::Installation(checkpoint, 2, true, WorldActionDispatchPolicy::DEFAULT_MATCH);
    CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    for (const bool policy_schema : {false, true}) {
        invalid = fixture::Installation(checkpoint);
        if (policy_schema) invalid.dispatch.schema_version = 2;
        else invalid.dispatch.value = static_cast<WorldActionDispatchPolicy>(3);
        CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    }
    invalid = fixture::Installation(checkpoint);
    invalid.historical.push_back(invalid.historical.front());
    CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_ACTION_INVALID);
    invalid = fixture::Installation(checkpoint);
    invalid.historical.push_back({fixture::kRule, fixture::Rule(2)});
    CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_ACTION_INVALID);
    invalid = fixture::Installation(checkpoint);
    auto conflict = invalid.historical.front(); ++conflict.definition.source.content_fingerprint;
    invalid.historical.push_back(conflict);
    CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    invalid = fixture::Installation(checkpoint);
    auto default_conflict = fixture::Rule(2); ++default_conflict.source.content_fingerprint;
    invalid.historical.push_back({fixture::kRule, default_conflict});
    CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    for (unsigned defect = 0; defect < 8; ++defect) {
        invalid = fixture::Installation(checkpoint);
        auto& rule = invalid.historical.front().definition;
        if (defect == 0) invalid.historical.front().rule_id = 0;
        if (defect == 1) rule.source.id.clear();
        if (defect == 2) rule.evaluator = {};
        if (defect == 3) rule.companions.front() = {};
        if (defect == 4) rule.reactions.front() = {};
        if (defect == 5) rule.composition = static_cast<RuleCompositionPolicy>(0);
        if (defect == 6) rule.budget.max_reaction_rounds = 0;
        if (defect == 7) rule.budget.max_derived_events = 0;
        CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_ACTION_INVALID);
    }
    for (unsigned context = 0; context < 7; ++context) {
        invalid = fixture::Installation(checkpoint);
        auto& installation = invalid.installation;
        if (context == 0) ++installation.address.branch_id;
        if (context == 1) ++installation.time_domain;
        if (context == 2) ++installation.definition_version;
        if (context == 3) ++installation.time_domain_version;
        if (context == 4) installation.profile = WorldRuntimeProfile::SCALAR;
        if (context == 5) installation.relations.reset();
        if (context == 6) ++installation.relations->limits.max_facts;
        CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    }
    const auto legal = fixture::Installation(checkpoint);
    Check(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, legal, nullptr) ==
        ErrorCode::ERR_WORLD_CHECKPOINT_INVALID, "空输出指针拒绝");
    auto default_owner = fixture::Installed(checkpoint, 1, false, WorldActionDispatchPolicy::DEFAULT_MATCH);
    Require(fixture::CheckInstalled(*default_owner, WorldActionDispatchPolicy::DEFAULT_MATCH, 1, false),
        "DEFAULT一致活动可合法冷安装");
    auto before = default_owner->ExportCheckpoint();
    CheckStep(*default_owner, before, default_owner->AdvanceLongAction(source.action_id, ActionState::WAITING, 2), 1);
    Check(source.owner->ExportCheckpoint() == checkpoint, "拒绝夹具和合法重试保持原来源历史");
}

void TestCapacityAndRawSource() {
    stage = "catalog-capacity-and-source-bytes";
    auto source = fixture::Active();
    const auto checkpoint = source.owner->ExportCheckpoint();
    auto exact = fixture::Installation(checkpoint);
    exact.limits = {2, 6, fixture::Source(1).id.size() + fixture::Source(2).id.size()};
    for (unsigned dimension = 0; dimension < 6; ++dimension) {
        auto invalid = exact;
        if (dimension == 0) --invalid.limits.max_entries;
        if (dimension == 1) --invalid.limits.max_callbacks;
        if (dimension == 2) --invalid.limits.max_source_bytes;
        if (dimension == 3) invalid.limits.max_entries = 0;
        if (dimension == 4) invalid.limits.max_callbacks = 0;
        if (dimension == 5) invalid.limits.max_source_bytes = 0;
        CheckRejected(checkpoint, invalid, ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED);
    }
    std::unique_ptr<WorldRuntime> runtime;
    Require(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, exact, &runtime) == ErrorCode::SUCCESS &&
        runtime->GetCatalogLimits() == exact.limits, "三个目录额度精确边界均可安装");
    std::unique_ptr<WorldRuntime> clone;
    Require(runtime->CloneForCheckpoint(checkpoint, &clone) == ErrorCode::SUCCESS &&
        clone->GetCatalogLimits() == exact.limits, "clone传播实际非默认目录额度");
    ExerciseSplit(*clone, source.action_id);
    WorldForkSeed seed;
    std::unique_ptr<WorldRuntime> branch;
    Require(runtime->CaptureForkSeed(&seed) == ErrorCode::SUCCESS &&
        runtime->CloneForBranch({fixture::kAddress.world_id, 7}, seed, &branch) == ErrorCode::SUCCESS &&
        branch->GetCatalogLimits() == exact.limits, "seed分支传播实际目录额度");
    ExerciseSplit(*branch, source.action_id);

    auto empty_source = fixture::Initial();
    const auto empty_checkpoint = empty_source->ExportCheckpoint();
    auto raw = fixture::Installation(empty_checkpoint, 2, false);
    auto& definition = raw.installation.rules.at(fixture::kRule);
    definition.source.id = std::string("raw\0", 4) + std::string(1, static_cast<char>(0xff)) + "字节";
    raw.limits = {1, 3, definition.source.id.size()};
    const auto supplied_source = definition.source;
    Require(WorldRuntime::CreateFromCheckpointWithCatalog(empty_checkpoint, raw, &runtime) == ErrorCode::SUCCESS &&
        runtime->GetCatalogLimits() == raw.limits, "来源额度按含零非UTF8及中文的原字节计量");
    const auto receipt = runtime->SubmitAction(fixture::Request(*runtime));
    Check(receipt.Succeeded() && receipt.rule_source == supplied_source &&
        fixture::Field(runtime->ExportCheckpoint(), 2) == 2 && fixture::Field(runtime->ExportCheckpoint(), 4) == 200,
        "原字节来源不被截断或文本转码且实际可执行");
    --raw.limits.max_source_bytes;
    auto output = fixture::NonemptyOutput();
    const auto pointer = output.get(); const auto old = output->ExportCheckpoint();
    Check(WorldRuntime::CreateFromCheckpointWithCatalog(empty_checkpoint, raw, &output) ==
        ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED && output.get() == pointer && output->ExportCheckpoint() == old,
        "原字节额度少一拒绝且保护非空输出");
}

void TestCompletedHistoryResolution() {
    for (const bool cached : {false, true}) {
        stage = cached ? "completed-history-with-cache" : "completed-history-without-cache";
        auto completed = fixture::Completed(cached);
        const auto checkpoint = completed.owner->ExportCheckpoint();
        Require(checkpoint.active_actions.empty() && (cached ? !checkpoint.receipts.empty() : checkpoint.receipts.empty()),
            "真实终态有缓存和无缓存历史分别形成");
        CheckRejected(checkpoint, fixture::Installation(checkpoint, 2, false), ErrorCode::ERR_WORLD_RULE_NOT_FOUND);
        auto runtime = fixture::Installed(checkpoint);
        const auto before = runtime->ExportCheckpoint();
        if (cached)
            Check(runtime->AdvanceLongAction(completed.action_id, ActionState::COMPLETED, 2, fixture::kTerminalKey) ==
                completed.terminal_receipt && runtime->ExportCheckpoint() == before, "终态合法缓存在新默认下重放");
        CheckStep(*runtime, before, runtime->SubmitAction(fixture::Request(*runtime, 401)), 2);
    }
}

void TestPolicyCommitRejection() {
    stage = "bidirectional-policy-commit-rejection";
    auto initial = fixture::Initial();
    const auto checkpoint = initial->ExportCheckpoint();
    Require(checkpoint.entities.size() == 2 && checkpoint.actions.empty() && checkpoint.receipts.empty(),
        "政策反例使用非空实体且无规则历史");
    auto installation = fixture::Installation(checkpoint);
    installation.installation.rules.clear(); installation.historical.clear();
    for (const bool reverse : {false, true}) {
        std::unique_ptr<WorldRuntime> exact, matching;
        installation.dispatch.value = WorldActionDispatchPolicy::EXACT_ACTION;
        Require(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, installation, &exact) == ErrorCode::SUCCESS,
            "空目录EXACT实例实际创建");
        installation.dispatch.value = WorldActionDispatchPolicy::DEFAULT_MATCH;
        Require(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, installation, &matching) == ErrorCode::SUCCESS,
            "空目录DEFAULT实例实际创建");
        WorldRuntime& owner = reverse ? *matching : *exact;
        WorldRuntime& candidate = reverse ? *exact : *matching;
        const auto boundary = owner.CaptureAdoptionBoundary();
        const auto candidate_before = candidate.ExportCheckpoint();
        const auto policy = owner.GetDispatchPolicy();
        const auto candidate_policy = candidate.GetDispatchPolicy();
        Check(owner.CommitCandidateIfUnchanged(boundary, candidate, nullptr, &candidate_before) ==
            ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && owner.ExportCheckpoint() == boundary.checkpoint &&
            owner.MatchesAdoptionBoundary(boundary) && candidate.ExportCheckpoint() == candidate_before &&
            owner.GetDispatchPolicy() == policy && candidate.GetDispatchPolicy() == candidate_policy,
            "即使空目录相同完整检查点也不能跨政策低层Commit");
        Require(owner.RestoreCheckpoint(boundary.checkpoint) == ErrorCode::SUCCESS && owner.GetDispatchPolicy() == policy &&
            owner.RegisterRuleSet(22, fixture::Rule(2, {}, 22)) == ErrorCode::SUCCESS && owner.GetDispatchPolicy() == policy,
            "普通Restore及正式注册保持既有政策");
        auto before = owner.ExportCheckpoint();
        CheckStep(owner, before, owner.SubmitAction(fixture::Request(owner, 501, ActionState::PROPOSED, 22)), 2, 0, false, 22);
    }
}

} // namespace

int main() {
    TestOwnedDispatchAndReplay();
    TestTerminalDispatch();
    TestActualBudgetRejection();
    TestHistoricalOnlyRule();
    TestPropagation();
    TestInstallationRejection();
    TestCapacityAndRawSource();
    TestCompletedHistoryResolution();
    TestPolicyCommitRejection();
    std::printf("runtime_catalog checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
