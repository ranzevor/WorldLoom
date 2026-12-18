// 关系由真实规则行动建立；恢复夹具验证历史保护、首次安装和容量边界。
#include <worldloom/kernel/world_temporal_evolution.hpp>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{749, 1};
unsigned checks = 0;
const char* stage = "initial";
void Require(bool ok, const char* reason) {
    ++checks;
    if (!ok) { std::fprintf(stderr, "FAIL stage=%s check=%u %s\n", stage, checks, reason); std::exit(1); }
}
RuleImplementationSource Source(u64 version = 1) { return {std::string(220, 'r'), version, 7400 + version}; }
RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {std::string(210, 'c'), 1, 5501};
    RelationTypeDefinition type;
    type.key = {100, 1}; type.meaning = "唯一物件的多方归属";
    type.source = {std::string(220, 't'), 1, 5502};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}, {3, "见证人", 1, 1, false}};
    type.attributes = {{31, {31, PropertyValueKind::TEXT, true, "实际移交说明", ""}}};
    options.types.emplace(type.key, type);
    return options;
}
RelationFactSpec Spec(u64 object = 1, u64 owner = 2, WorldTime begin = 0) {
    RelationFactSpec spec;
    spec.type = {100, 1}; spec.endpoints = {{1, {object}}, {2, {owner}}, {3, {3}}};
    spec.attributes = {{31, PropertyValue(std::string(230, 'a'))}};
    spec.begin = begin;
    return spec;
}
RelationEffect Create(const RelationFactSpec& spec) { return {RelationEffectKind::CREATE, {}, spec}; }
RelationEffect Close(u64 id = 1) { return {RelationEffectKind::CLOSE, {id}, {}}; }
ActionEvaluation Value(ActionState state = ActionState::COMPLETED) { ActionEvaluation result; result.state = state; return result; }
ActionRequest Request(const WorldRuntime& runtime, RuleId rule, u64 key = 0) {
    return {.address = runtime.GetAddress(), .actor = {2}, .target = {1}, .rule_id = rule, .request_id = key,
        .at_time = std::nullopt};
}
std::unique_ptr<WorldRuntime> Initial(const RelationOptions& options = Options()) {
    auto runtime = std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3, options);
    for (u64 id = 1; id <= 6; ++id)
        Require(runtime->CreateEntity({id}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(std::string(210, 'e'))}}).Succeeded(), "实体正式创建");
    return runtime;
}
void Bind(WorldRuntime& runtime, RuleId id, const RuleEvaluator& evaluator, const RuleImplementationSource& source = Source()) {
    Require(runtime.RegisterRule(id, evaluator, source) == ErrorCode::SUCCESS, "带确切来源注册真实规则");
}
ActionReceipt MakeFact(WorldRuntime& runtime, WorldTime begin = 0) {
    Bind(runtime, 11, [begin](const ActionSnapshot&) { auto value = Value(); value.relation_effects = {Create(Spec(1, 2, begin))}; return value; });
    const auto result = runtime.SubmitAction(Request(runtime, 11, 111));
    Require(result.Succeeded(), "正式行动采用非空关系");
    return result;
}
void Validate(const WorldRuntime& runtime) {
    std::string error;
    const auto code = WorldRuntime::CheckCheckpoint(runtime.ExportCheckpoint(), &error);
    if (code != ErrorCode::SUCCESS) std::fprintf(stderr, "validation=%s\n", error.c_str());
    Require(code == ErrorCode::SUCCESS, "完整结构来源核验成功");
}
void TestProfileAndTransfer() {
    stage = "profile-transfer";
    WorldRuntime scalar(kAddress);
    Require(scalar.GetProfile() == WorldRuntimeProfile::SCALAR &&
        WorldRuntime::IsScalarCheckpointRepresentation(scalar.ExportCheckpoint()) &&
        WorldRuntime::IsScalarSnapshotRepresentation(scalar.Snapshot()), "原构造schema2和canonical absence");
    auto runtime = Initial();
    Require(runtime->GetProfile() == WorldRuntimeProfile::RELATIONS &&
        runtime->ExportCheckpoint().schema_version == 3 && runtime->Snapshot().relations.IsPresent(), "显式关系schema3完整快照");
    Require(!WorldRuntime::IsScalarCheckpointRepresentation(runtime->ExportCheckpoint()) &&
        !WorldRuntime::IsScalarSnapshotRepresentation(runtime->Snapshot()), "关系世界不能标量降格");
    Require(runtime->RegisterRule(90, [](const ActionSnapshot&) { return Value(); }) == ErrorCode::ERR_WORLD_ACTION_INVALID,
        "关系规则缺来源拒绝");
    for (unsigned bad = 0; bad < 4; ++bad) {
        bool threw = false;
        try { WorldRuntime invalid(bad == 0 ? WorldAddress{} : kAddress, bad == 1 ? 0 : 4, 0,
            bad == 2 ? 0 : 2, 3, bad == 3 ? RelationOptions{} : Options()); }
        catch (const std::invalid_argument&) { threw = true; }
        Require(threw, "关系构造非法输入明确拒绝");
    }
    const auto created = MakeFact(*runtime);
    const auto before = runtime->ExportCheckpoint();
    Require(created.relation_effect_count == 1 && created.relation_changes == std::vector<RelationChange>{{RelationEffectKind::CREATE, {1}}}, "回执实际创建身份");
    auto snapshot = runtime->Snapshot(); snapshot.relations.Get()->facts.clear();
    Require(runtime->ExportCheckpoint() == before, "快照深复制不能改权威关系");
    const auto request = Request(*runtime, 11, 111);
    Require(runtime->SubmitAction(request) == created && runtime->ExportCheckpoint() == before, "重复请求缓存关系回执");
    auto conflict = request; conflict.parameters = "different";
    Require(runtime->SubmitAction(conflict).error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT &&
        runtime->ExportCheckpoint() == before, "冲突请求保护完整世界");
    Require(runtime->SubmitAction(Request(*runtime, 11, 119)).error_code == ErrorCode::ERR_WORLD_MUTATION_CONFLICT &&
        runtime->ExportCheckpoint() == before, "实际唯一归属冲突保护缓存和四序列");
    Bind(*runtime, 12, [](const ActionSnapshot& view) {
        auto value = Value();
        value.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{-1})}};
        // 同结算重复关闭保留提案解释，一次实际终止；创建不合并。
        value.relation_effects = {Create(Spec(1, 4, 5)), Close(), Close()}; value.resulting_time = 5;
        return value;
    });
    const auto receipt = runtime->SubmitAction(Request(*runtime, 12, 112));
    Require(receipt.Succeeded() && receipt.effects_applied && receipt.relation_effect_count == 3, "混合唯一移交和重复关闭完整采用");
    const auto after = runtime->ExportCheckpoint();
    const auto& facts = after.relations.Get()->facts;
    Require(facts.size() == 2 && after.relations.Get()->next_relation_id == 3 &&
        facts.at({1}).closed->time == 5 && facts.at({2}).created.time == 5, "事实历史和第四序列完整");
    Require(RelationModel::Query(*after.relations.Get(), {1}, 4).status == RelationQueryStatus::ACTIVE &&
        RelationModel::Query(*after.relations.Get(), {1}, 5).status == RelationQueryStatus::INACTIVE &&
        RelationModel::Query(*after.relations.Get(), {2}, 5).status == RelationQueryStatus::ACTIVE, "半开区间查询实际移交");
    Require(after.entities.at({2}).fields.at(1) == PropertyValue(i64{9}) && after.events.back().relation_effect_count == 3 &&
        after.actions.at(receipt.action_id).phases.back().relation_changes == receipt.relation_changes, "字段、事件、阶段和回执共同采用");
    Validate(*runtime);
    WorldRuntime restored(kAddress, 4, 0, 2, 3, Options());
    Require(restored.RestoreCheckpoint(after) == ErrorCode::SUCCESS && restored.ExportCheckpoint() == after,
        "新实例恢复非空终态历史无需安装旧终态规则");
    std::unique_ptr<WorldRuntime> clone;
    Require(runtime->CloneForCheckpoint(after, &clone) == ErrorCode::SUCCESS && clone->ExportCheckpoint() == after,
        "同地址clone完整关系历史和规则");
    auto output = before; const auto old_output = output;
    Require(runtime->ExportCheckpointForBranch({749, 2}, &output) == ErrorCode::SUCCESS &&
        output.address == WorldAddress{749, 2} && output.relations == after.relations &&
        output.branch.IsPresent() && output.branch.Get()->forks.size() == 1 &&
        output.events.back().origin == after.events.back().origin &&
        WorldRuntime::CheckCheckpoint(output) == ErrorCode::SUCCESS && runtime->ExportCheckpoint() == after,
        "非空关系正式fork保留历史来源和源世界");
    output = old_output;
    Require(runtime->ExportCheckpointForBranch(kAddress, &output) == ErrorCode::ERR_WORLD_INVALID_ID &&
        output == old_output && runtime->ExportCheckpoint() == after, "重复分支地址拒绝保护旧输出");
    auto foreign = after; foreign.address = {749, 2};
    const auto old_clone = clone.get();
    Require(runtime->CloneForCheckpoint(foreign, &clone) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        clone.get() == old_clone && clone->ExportCheckpoint() == after, "跨地址clone拒绝保护旧候选");
    auto empty_relation = Initial(); auto empty_output = after;
    const auto empty_before = empty_relation->ExportCheckpoint();
    Require(empty_relation->ExportCheckpointForBranch({749, 2}, &empty_output) == ErrorCode::SUCCESS &&
        empty_output.address == WorldAddress{749, 2} && empty_output.relations.Get()->facts.empty() &&
        empty_output.entities == empty_before.entities && WorldRuntime::CheckCheckpoint(empty_output) == ErrorCode::SUCCESS &&
        empty_relation->ExportCheckpoint() == empty_before, "空事实非空实体也经正式fork保留出生来源");
    bool profile_migration_called = false;
    Require(runtime->RestoreCheckpointWithMigration(scalar.ExportCheckpoint(), [&](const auto&, auto*, auto*) {
        profile_migration_called = true; return ErrorCode::SUCCESS;
    }) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && !profile_migration_called && runtime->ExportCheckpoint() == after,
        "跨profile迁移拒绝且不执行转换");
    auto changed_options = Options(); changed_options.limits.source.content_fingerprint++;
    WorldRuntime different(kAddress, 4, 0, 2, 3, changed_options);
    const auto empty = different.ExportCheckpoint();
    Require(different.RestoreCheckpoint(after) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && different.ExportCheckpoint() == empty,
        "完整配置精确匹配不是只核数字版本");
    bool called = false;
    Require(different.RestoreCheckpointWithMigration(after, [&](const auto&, auto*, auto*) {
        called = true; return ErrorCode::SUCCESS;
    }) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && !called, "关系配置迁移在转换前明确拒绝");
}
void TestReactions() {
    stage = "reactions-final-time";
    for (const WorldTime begin : {WorldTime{5}, WorldTime{20}}) {
        auto runtime = Initial();
        RuleDefinition rule; rule.source = Source();
        rule.evaluator = [begin](const ActionSnapshot&) {
            auto value = Value(); value.relation_effects = {Create(Spec(1, 2, begin))};
            value.mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-1})}};
            value.resulting_time = 2; return value;
        };
        rule.reactions = {[](const ActionSnapshot& view) {
            auto value = Value(); if (view.time < 10) value.resulting_time = 10; return value;
        }};
        Require(runtime->RegisterRuleSet(20, rule) == ErrorCode::SUCCESS, "最终时间规则真实安装");
        const auto before = runtime->ExportCheckpoint();
        const auto receipt = runtime->SubmitAction(Request(*runtime, 20, 120));
        if (begin == 5) {
            Require(receipt.error_code == ErrorCode::ERR_WORLD_TIME_REGRESSION && runtime->ExportCheckpoint() == before,
                "最终time10重验拒绝begin5完整混合回滚");
        } else {
            const auto after = runtime->ExportCheckpoint();
            Require(receipt.Succeeded() && receipt.time == 10 && receipt.reaction_rounds == 1 && receipt.derived_event_count == 1,
                "begin20和纯时间反应合法采用");
            Require(after.relations.Get()->facts.at({1}).created.time == 10 && after.events.back().time == 10 &&
                after.actions.at(receipt.action_id).phases.back().time == 10, "正式来源使用最终time10");
            Validate(*runtime);
        }
    }
    auto runtime = Initial(); MakeFact(*runtime);
    RuleDefinition close_rule; close_rule.source = Source(); close_rule.evaluator = [](const auto&) { return Value(); };
    close_rule.reactions = {[](const ActionSnapshot& view) {
        auto value = Value(); if (!view.relations.Get()->facts.at({1}).closed) value.relation_effects = {Close()}; return value;
    }};
    Require(runtime->RegisterRuleSet(21, close_rule) == ErrorCode::SUCCESS, "关系-only反应安装");
    const auto close_receipt = runtime->SubmitAction(Request(*runtime, 21));
    Require(close_receipt.Succeeded() && close_receipt.reaction_rounds == 1 && close_receipt.derived_event_count == 1 &&
        close_receipt.relation_contributions.front().role == RelationEvaluatorRole::REACTION &&
        close_receipt.relation_contributions.front().round == 1, "关系-only反应执行并保留贡献");
    Validate(*runtime);
    auto repeated = Initial(); MakeFact(*repeated);
    close_rule.reactions = {[](const auto&) { auto value = Value(); value.relation_effects = {Close()}; return value; }};
    Require(repeated->RegisterRuleSet(21, close_rule) == ErrorCode::SUCCESS, "跨轮重复关闭反应安装");
    const auto repeat_before = repeated->ExportCheckpoint();
    Require(repeated->SubmitAction(Request(*repeated, 21)).error_code == ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT &&
        repeated->ExportCheckpoint() == repeat_before, "跨轮已关闭事实冲突整批回滚");
    auto derived = Initial(); MakeFact(*derived);
    close_rule.budget = {8, 1};
    close_rule.reactions = {[](const ActionSnapshot& view) {
        auto value = Value(); if (!view.relations.Get()->facts.at({1}).closed) value.relation_effects = {Close(), Close()}; return value;
    }};
    Require(derived->RegisterRuleSet(21, close_rule) == ErrorCode::SUCCESS, "原关系列表派生额度安装");
    const auto derived_before = derived->ExportCheckpoint();
    Require(derived->SubmitAction(Request(*derived, 21)).error_code == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED &&
        derived->ExportCheckpoint() == derived_before, "重复CLOSE原两效果受派生额度限制");
    auto options = Options(); options.limits.max_effects_per_settlement = 1;
    auto limited = Initial(options); MakeFact(*limited);
    RuleDefinition aggregate; aggregate.source = Source();
    aggregate.evaluator = [](const auto&) { auto value = Value(); value.relation_effects = {Close()}; return value; };
    aggregate.reactions = {[](const ActionSnapshot& view) {
        auto value = Value(); if (view.relations.Get()->facts.size() == 1) value.relation_effects = {Create(Spec(4, 5, view.time))}; return value;
    }};
    Require(limited->RegisterRuleSet(22, aggregate) == ErrorCode::SUCCESS, "全轮关系容量规则安装");
    const auto limited_before = limited->ExportCheckpoint();
    Require(limited->SubmitAction(Request(*limited, 22)).error_code == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED &&
        limited->ExportCheckpoint() == limited_before, "主加反应累计关系效果受单结算额度限制");
    auto companion = Initial();
    RuleDefinition composed; composed.source = Source(); composed.composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
    composed.evaluator = [](const auto&) { auto value = Value(); value.relation_effects = {Create(Spec())}; return value; };
    composed.companions = {[](const auto&) { auto value = Value(); value.relation_effects = {Create(Spec(4, 5))}; return value; }};
    Require(companion->RegisterRuleSet(23, composed) == ErrorCode::SUCCESS, "主伴随真实组合规则");
    const auto receipt = companion->SubmitAction(Request(*companion, 23));
    Require(receipt.Succeeded() && receipt.relation_effect_count == 2 && receipt.relation_contributions.size() == 2 &&
        receipt.relation_contributions[0].role == RelationEvaluatorRole::PRIMARY &&
        receipt.relation_contributions[1].role == RelationEvaluatorRole::COMPANION &&
        receipt.relation_contributions[1].effect_begin == 1, "主伴随贡献实际覆盖与确定身份顺序");
    Validate(*companion);
    auto rejected = composed; rejected.companions = {[](const auto&) { return Value(ActionState::REJECTED); }};
    Require(companion->RegisterRuleSet(24, rejected) == ErrorCode::SUCCESS, "组合拒绝规则");
    const auto rejected_receipt = companion->SubmitAction(Request(*companion, 24));
    Require(rejected_receipt.Succeeded() && rejected_receipt.state == ActionState::REJECTED &&
        rejected_receipt.relation_effect_count == 0 && rejected_receipt.relation_contributions.empty() &&
        companion->ExportCheckpoint().relations.Get()->facts.size() == 2, "拒绝清除主关系提案无部分采用");
    Validate(*companion);

    auto final_close = Initial(); MakeFact(*final_close);
    RuleDefinition closing; closing.source = Source();
    closing.evaluator = [](const auto&) { auto value = Value(); value.relation_effects = {Close()}; value.resulting_time = 2; return value; };
    closing.reactions = {[](const ActionSnapshot& view) { auto value = Value(); if (view.time < 10) value.resulting_time = 10; return value; }};
    Require(final_close->RegisterRuleSet(25, closing) == ErrorCode::SUCCESS, "最终时间关闭规则");
    Require(final_close->SubmitAction(Request(*final_close, 25)).Succeeded() &&
        final_close->ExportCheckpoint().relations.Get()->facts.at({1}).closed->time == 10,
        "CLOSE按最终time10重建不用暂time2来源");
    Validate(*final_close);
    auto temporary = Initial();
    RuleDefinition temp; temp.source = Source();
    temp.evaluator = [](const auto&) { auto value = Value(); value.relation_effects = {Create(Spec())}; return value; };
    temp.reactions = {[](const auto&) { auto value = Value(); value.relation_effects = {Close()}; return value; }};
    Require(temporary->RegisterRuleSet(26, temp) == ErrorCode::SUCCESS, "暂身份关闭提案安装");
    const auto temporary_before = temporary->ExportCheckpoint();
    Require(temporary->SubmitAction(Request(*temporary, 26)).error_code == ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT &&
        temporary->ExportCheckpoint() == temporary_before, "本结算暂身份不能关闭整批拒绝");
    auto round_budget = Initial();
    RuleDefinition rounds; rounds.source = Source(); rounds.budget = {1, 10};
    rounds.evaluator = [](const auto&) { return Value(); };
    rounds.reactions = {[](const ActionSnapshot& view) {
        auto value = Value(); const auto size = view.relations.Get()->facts.size();
        if (size < 2) value.relation_effects = {Create(size == 0 ? Spec() : Spec(4, 5))};
        return value;
    }};
    Require(round_budget->RegisterRuleSet(27, rounds) == ErrorCode::SUCCESS, "真实两轮关系反应安装");
    const auto rounds_before = round_budget->ExportCheckpoint();
    Require(round_budget->SubmitAction(Request(*round_budget, 27)).error_code == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED &&
        round_budget->ExportCheckpoint() == rounds_before, "关系-only接受轮次额度失败全链回滚");
}
void TestLongAndRestore() {
    stage = "long-action-source";
    auto runtime = Initial();
    RuleDefinition rule; rule.source = Source();
    rule.evaluator = [](const ActionSnapshot& view) {
        auto value = Value(view.request.requested_state);
        if (view.request.action_id == 0) {
            value.relation_effects = {Create(Spec())};
            value.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        } else if (view.request.requested_state == ActionState::RUNNING && view.relations.Get()->facts.size() == 1) {
            value.relation_effects = {Create(Spec(4, 5, view.time))};
        } else if (view.request.requested_state == ActionState::WAITING) {
            value.relation_effects = {Close(2)};
        }
        return value;
    };
    Require(runtime->RegisterRuleSet(31, rule) == ErrorCode::SUCCESS, "长行动实际来源规则");
    const auto start = runtime->StartLongAction(Request(*runtime, 31, 131));
    Require(start.Succeeded() && start.state == ActionState::PREPARED && start.relation_effect_count == 1, "Prepared关系正式采用");
    const auto prepared = runtime->ExportCheckpoint();
    Require(prepared.active_actions.at(start.action_id).rule_source == Source() &&
        prepared.entities.at({2}).fields.at(1) == PropertyValue(i64{7}), "预约扣除和稳定实现来源");
    Require(runtime->RegisterRuleSet(31, rule) == ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT &&
        runtime->AddRuleCompanion(31, [](const auto&) { return Value(); }) == ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT &&
        runtime->AddRuleReaction(31, [](const auto&) { return Value(); }) == ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT,
        "活动行动禁止全部重绑定入口");
    Require(runtime->ExportCheckpoint() == prepared, "重绑定拒绝保护完整Prepared状态");
    WorldRuntime fresh(kAddress, 4, 0, 2, 3, Options());
    const auto empty = fresh.ExportCheckpoint();
    Require(fresh.RestoreCheckpoint(prepared) == ErrorCode::ERR_WORLD_RULE_NOT_FOUND && fresh.ExportCheckpoint() == empty,
        "新实例active恢复缺绑定明确拒绝");
    auto wrong = rule; wrong.source = Source(2);
    Require(fresh.RegisterRuleSet(31, wrong) == ErrorCode::SUCCESS &&
        fresh.RestoreCheckpoint(prepared) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && fresh.ExportCheckpoint() == empty,
        "active同rule_id但不同完整来源拒绝");
    for (unsigned mismatch = 0; mismatch < 2; ++mismatch) {
        auto alternate = rule;
        if (mismatch == 0) alternate.source.id += "different";
        else alternate.source.content_fingerprint++;
        Require(fresh.RegisterRuleSet(31, alternate) == ErrorCode::SUCCESS &&
            fresh.RestoreCheckpoint(prepared) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && fresh.ExportCheckpoint() == empty,
            "active实现来源ID与指纹也精确比较");
    }
    Require(fresh.RegisterRuleSet(31, rule) == ErrorCode::SUCCESS &&
        fresh.RestoreCheckpoint(prepared) == ErrorCode::SUCCESS && fresh.ExportCheckpoint() == prepared,
        "先安装确切来源再完整恢复active");
    std::unique_ptr<WorldRuntime> clone;
    Require(runtime->CloneForCheckpoint(prepared, &clone) == ErrorCode::SUCCESS && clone->ExportCheckpoint() == prepared,
        "active clone先复制真实绑定");
    const auto running = runtime->AdvanceLongAction(start.action_id, ActionState::RUNNING, 1, 132);
    const auto waiting = runtime->AdvanceLongAction(start.action_id, ActionState::WAITING, 2, 133);
    const auto cancelled = runtime->AdvanceLongAction(start.action_id, ActionState::CANCELLED, 3, 134);
    Require(running.Succeeded() && waiting.Succeeded() && cancelled.Succeeded(), "Running Waiting Cancelled正式阶段");
    const auto after = runtime->ExportCheckpoint();
    Require(after.actions.at(start.action_id).phases.size() == 4 && after.active_actions.empty() &&
        after.entities.at({2}).fields.at(1) == PropertyValue(i64{10}), "取消只释放已有标量预约");
    Require(!after.relations.Get()->facts.at({1}).closed && after.relations.Get()->facts.at({2}).closed->time == 2,
        "取消不回滚Prepared关系 Waiting显式CLOSE保留");
    Require(runtime->AdvanceLongAction(start.action_id, ActionState::WAITING, 2, 133) == waiting &&
        runtime->StartLongAction(Request(*runtime, 31, 131)) == start && runtime->ExportCheckpoint() == after,
        "终态后仍返回确切旧阶段关系缓存");
    Validate(*runtime);
    auto throwing = Initial(); MakeFact(*throwing);
    Bind(*throwing, 42, [](const ActionSnapshot&) -> ActionEvaluation { throw std::runtime_error("真实评估器失败"); });
    const auto exception_before = throwing->ExportCheckpoint();
    const auto exception_request = Request(*throwing, 42, 142);
    Require(throwing->SubmitAction(exception_request).error_code == ErrorCode::ERR_WORLD_ACTION_INVALID &&
        throwing->ExportCheckpoint() == exception_before, "异常回调保护非空关系完整旧世界和请求键");
    Bind(*throwing, 42, [](const auto&) { auto value = Value(); value.relation_effects = {Close()}; return value; });
    Require(throwing->SubmitAction(exception_request).Succeeded(), "回调失败后原键可真实重试");
    Validate(*throwing);
    Require(runtime->RegisterRuleSet(31, wrong) == ErrorCode::SUCCESS, "终态规则允许升级历史来源仍保留");
    Validate(*runtime);
    auto completed = Initial();
    Require(completed->RegisterRuleSet(31, rule) == ErrorCode::SUCCESS, "完成路径安装");
    const auto second = completed->StartLongAction(Request(*completed, 31));
    Require(completed->AdvanceLongAction(second.action_id, ActionState::RUNNING, 1).Succeeded() &&
        completed->AdvanceLongAction(second.action_id, ActionState::COMPLETED, 2).Succeeded() &&
        completed->ReadField({2}, 1) == PropertyValue(i64{7}) && completed->ExportCheckpoint().relations.Get()->facts.size() == 2,
        "完成消费预约且不回滚已采用关系");
    Validate(*completed);
}
void TestIntegrityAndBoundaries() {
    stage = "integrity-boundaries";
    auto runtime = Initial(); const auto receipt = MakeFact(*runtime);
    const auto before = runtime->ExportCheckpoint();
    for (unsigned bad = 0; bad < 12; ++bad) {
        auto corrupt = before;
        auto& action = corrupt.actions.at(receipt.action_id);
        switch (bad) {
            case 0: corrupt.relations.Get()->facts.at({1}).created.action_id = 900; break;
            case 1: corrupt.relations.Get()->facts.at({1}).created.rule_id++; break;
            case 2: corrupt.relations.Get()->facts.at({1}).created.revision--; break;
            case 3: corrupt.relations.Get()->facts.at({1}).created.time++; break;
            case 4: action.phases.back().relation_changes.clear(); break;
            case 5: action.phases.back().relation_effect_count = 0; break;
            case 6: action.relation_changes.front().identity = {900}; break;
            case 7: corrupt.events.back().relation_effect_count = 0; break;
            case 8: corrupt.receipts.at(111).receipt.relation_effect_count = 0; break;
            case 9: action.phases.back().relation_contributions.front().effect_begin++; break;
            case 10: action.phases.back().rule_source.version = 0; break;
            case 11: corrupt.schema_version = 2; corrupt.profile = WorldRuntimeProfile::SCALAR; break;
        }
        Require(runtime->RestoreCheckpoint(corrupt) != ErrorCode::SUCCESS && runtime->ExportCheckpoint() == before,
            "来源/阶段/事件/缓存/降格篡改拒绝并保留旧世界");
    }
    auto cursor = before; cursor.relations.Get()->next_relation_id = std::numeric_limits<u64>::max();
    const auto live_cursor_boundary = runtime->CaptureAdoptionBoundary();
    Require(runtime->RestoreCheckpoint(cursor) != ErrorCode::SUCCESS &&
        runtime->ExportCheckpoint() == before && runtime->MatchesAdoptionBoundary(live_cursor_boundary),
        "同发布边界不能改关系发行游标");
    WorldRuntime sequence_world(kAddress, 4, 0, 2, 3, Options());
    Require(sequence_world.RestoreCheckpoint(cursor) == ErrorCode::SUCCESS && sequence_world.ExportCheckpoint() == cursor,
        "新空安装目标首次结构恢复关系序列上界");
    Bind(sequence_world, 40, [](const ActionSnapshot& view) {
        auto value = Value(); value.relation_effects = {Create(Spec(4, 5, view.time))}; return value;
    });
    const auto last = sequence_world.SubmitAction(Request(sequence_world, 40));
    Require(last.Succeeded() && last.relation_changes.front().identity.value == std::numeric_limits<u64>::max() &&
        sequence_world.ExportCheckpoint().relations.Get()->next_relation_id == 0, "最后关系身份仅一次采用然后耗尽");
    const auto exhausted = sequence_world.ExportCheckpoint();
    Require(sequence_world.SubmitAction(Request(sequence_world, 40)).error_code == ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED &&
        sequence_world.ExportCheckpoint() == exhausted, "关系序列耗尽完整保护");
    Validate(sequence_world);
    auto stale = Initial(); MakeFact(*stale);
    const auto boundary = stale->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> candidate;
    Require(stale->CloneForCheckpoint(boundary.checkpoint, &candidate) == ErrorCode::SUCCESS, "完整采用候选");
    auto changed = boundary.checkpoint;
    changed.relations.Get()->facts.at({1}).spec.attributes.at(31) = PropertyValue(std::string(230, 'z'));
    Require(stale->RestoreCheckpoint(changed) != ErrorCode::SUCCESS &&
        stale->ExportCheckpoint() == boundary.checkpoint && stale->MatchesAdoptionBoundary(boundary),
        "同修订关系事实改写拒绝并保留世界和绑定代数");
    Bind(*stale, 43, [](const ActionSnapshot&) {
        auto value = Value(); value.mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{1})}}; return value;
    });
    const auto mutation = stale->SubmitAction(Request(*stale, 43, 143));
    const auto advanced = stale->ExportCheckpoint();
    Require(mutation.Succeeded() && advanced.revision == boundary.checkpoint.revision + 1 &&
        advanced.entities.at({2}).fields.at(1) == PropertyValue(i64{11}) &&
        advanced.relations == boundary.checkpoint.relations, "真实规则只在新发布修订改变当前字段");
    Require(!stale->MatchesAdoptionBoundary(boundary) &&
        stale->CommitCandidateIfUnchanged(boundary, *candidate) == ErrorCode::ERR_WORLD_STALE_REVISION &&
        stale->ExportCheckpoint() == advanced, "真实新发布拒绝旧候选并保留当前世界");
    const auto newer = stale->CaptureAdoptionBoundary();
    Require(stale->AdvanceTime(3) == ErrorCode::SUCCESS && !stale->MatchesAdoptionBoundary(newer), "时间操作保留关系并改变完整边界");
    Validate(*stale);

    for (const unsigned sequence : {0u, 1u}) {
        auto exhausted_world = Initial(); MakeFact(*exhausted_world);
        auto edge = exhausted_world->ExportCheckpoint();
        if (sequence == 0) edge.next_action_id = 0; else edge.next_event_id = 0;
        const auto installed_boundary = exhausted_world->CaptureAdoptionBoundary();
        Require(exhausted_world->RestoreCheckpoint(edge) != ErrorCode::SUCCESS &&
            exhausted_world->MatchesAdoptionBoundary(installed_boundary), "存活同边界不能改行动或事件耗尽游标");
        WorldRuntime recovered(kAddress, 4, 0, 2, 3, Options());
        Require(recovered.RestoreCheckpoint(edge) == ErrorCode::SUCCESS && recovered.ExportCheckpoint() == edge,
            "新空安装目标首次恢复非空关系与耗尽游标");
        Bind(recovered, 41, [](const ActionSnapshot&) {
            auto value = Value(); value.relation_effects = {Close()};
            value.mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-1})}}; return value;
        });
        Require(recovered.SubmitAction(Request(recovered, 41)).error_code == ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED &&
            recovered.ExportCheckpoint() == edge, "旧序列耗尽拒绝完整混合关系结算");
    }
}
void TestTemporal() {
    stage = "temporal-complete-path";
    auto runtime = Initial(); MakeFact(*runtime);
    Bind(*runtime, 51, [](const ActionSnapshot&) {
        auto value = Value(); value.relation_effects = {Close()};
        value.mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-1})}}; return value;
    });
    WorldTemporalEvolutionModel model;
    model.next_boundary = [](const WorldRuntime& world, WorldTime, std::optional<WorldTime>* next, std::string*) {
        if (world.GetWorldTime() < 3) *next = 3; else next->reset(); return ErrorCode::SUCCESS;
    };
    model.process_due = [](WorldRuntime& world, WorldTime, std::string*) {
        const auto receipt = world.SubmitAction(Request(world, 51, 151)); return receipt.error_code;
    };
    const auto before = runtime->ExportCheckpoint();
    WorldTemporalEvolutionCandidate candidate;
    Require(WorldTemporalEvolution::Prepare(*runtime, 5, 1, model, &candidate) == ErrorCode::SUCCESS,
        "捕获clone实际到期阶段完整准备");
    const auto prepared = candidate.Runtime()->ExportCheckpoint();
    Require(runtime->ExportCheckpoint() == before && candidate.TargetTime() == 5 && prepared.time == 5 &&
        prepared.relations.Get()->facts.at({1}).closed->time == 3 && prepared.relations.Get()->next_relation_id == 2,
        "区间候选关闭来源真实time3来源旧世界不动");
    Require(prepared.actions.at(2).phases.front().relation_changes.front() == RelationChange{RelationEffectKind::CLOSE, {1}} &&
        prepared.events[prepared.events.size() - 2].relation_effect_count == 1, "实际关闭phase event来源");
    const auto* prior = candidate.Runtime(); const auto prior_checkpoint = prior->ExportCheckpoint();
    auto late_failure = model;
    late_failure.complete_actions = [](WorldRuntime&, WorldTime, std::string*) { return ErrorCode::ERR_WORLD_RULE_CONFLICT; };
    Require(WorldTemporalEvolution::Prepare(*runtime, 5, 1, late_failure, &candidate) == ErrorCode::ERR_WORLD_RULE_CONFLICT &&
        runtime->ExportCheckpoint() == before && candidate.Runtime() == prior && prior->ExportCheckpoint() == prior_checkpoint,
        "晚阶段失败保护非空旧世界旧候选关系和四序列");
    Require(WorldTemporalEvolution::Commit(*runtime, candidate) == ErrorCode::SUCCESS && runtime->ExportCheckpoint() == prepared,
        "完整来源比较采用实际关系区间候选");
    Require(RelationModel::Query(*runtime->Snapshot().relations.Get(), {1}, 2).status == RelationQueryStatus::ACTIVE &&
        RelationModel::Query(*runtime->Snapshot().relations.Get(), {1}, 3).status == RelationQueryStatus::INACTIVE,
        "完整时间流水线保留历史区间查询");
    Validate(*runtime);
}
void TestCompactedPhaseEvent() {
    stage = "compacted-phase-event";
    auto runtime = Initial();
    Require(runtime->AdvanceTime(1) == ErrorCode::SUCCESS, "在关系行动之前推进时间");
    const auto receipt = MakeFact(*runtime, 1);
    Require(runtime->CompactHistoryBefore(receipt.revision) == ErrorCode::SUCCESS, "压缩行动之前的时间事件");
    const auto before = runtime->ExportCheckpoint();
    Require(before.events.size() >= 2 && before.events.back().event_id == receipt.origin.event_id &&
        before.events[before.events.size() - 2].event_id + 1 < receipt.origin.event_id &&
        WorldRuntime::CheckCheckpoint(before) == ErrorCode::SUCCESS, "事件编号不连续时仍能核对阶段来源");
    for (unsigned bad = 0; bad < 5; ++bad) {
        auto corrupt = before;
        auto& published = corrupt.events.back();
        auto& previous = corrupt.events[corrupt.events.size() - 2];
        switch (bad) {
            case 0: previous.revision = published.revision; break;
            case 1: previous.event_id = published.event_id; break;
            case 2: ++published.relation_effect_count; break;
            case 3: ++published.reaction_rounds; break;
            case 4: ++published.derived_event_count; break;
        }
        Require(WorldRuntime::CheckCheckpoint(corrupt) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            runtime->RestoreCheckpoint(corrupt) != ErrorCode::SUCCESS && runtime->ExportCheckpoint() == before,
            "重复修订、重复事件身份或阶段计数错配必须拒绝且保留原世界");
    }
}
void TestCheckpointEventTime() {
    stage = "checkpoint-event-time";
    auto runtime = Initial();
    Bind(*runtime, 61, [](const auto&) {
        auto value = Value(); value.relation_effects = {Create(Spec(1, 2, 5))}; value.resulting_time = 5; return value;
    });
    Require(runtime->SubmitAction(Request(*runtime, 61, 161)).Succeeded() && runtime->AdvanceTime(10) == ErrorCode::SUCCESS,
        "真实关系行动time5随后正式时间事件time10");
    const auto before = runtime->ExportCheckpoint();
    auto corrupt = before; corrupt.time = 5;
    unsigned failures = 0;
    const auto check = [&](bool ok, const char* reason) {
        ++checks;
        if (!ok) { ++failures; std::fprintf(stderr, "FAIL stage=%s %s\n", stage, reason); }
    };
    check(WorldRuntime::CheckCheckpoint(corrupt) != ErrorCode::SUCCESS, "拒绝最后事件time10世界time5矛盾检查点");
    check(runtime->RestoreCheckpoint(corrupt) != ErrorCode::SUCCESS && runtime->ExportCheckpoint() == before,
        "矛盾时间恢复拒绝且保持完整非空旧世界");
    check(runtime->AdvanceTime(8) == ErrorCode::ERR_WORLD_TIME_REGRESSION && runtime->ExportCheckpoint() == before,
        "拒绝坏恢复后仍以真实time10保护time8回退");
    if (failures) std::exit(1);
}
}
int main() {
    TestProfileAndTransfer(); TestReactions(); TestLongAndRestore(); TestIntegrityAndBoundaries(); TestTemporal();
    TestCompactedPhaseEvent(); TestCheckpointEventTime();
    std::printf("world_relations_runtime checks=%u\n", checks); return 0;
}
