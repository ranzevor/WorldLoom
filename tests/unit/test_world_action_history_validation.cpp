// 行动历史遵守正式生命周期：初态、相邻阶段、终态与即时行动阶段数量。
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{798, 1};
unsigned checks = 0, failures = 0;
const char* stage = "initial";

void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL stage=%s check=%u %s\n", stage, checks, reason); }
}
void Require(bool ok, const char* reason) { Check(ok, reason); if (!ok) std::exit(2); }
RuleImplementationSource Source(RuleId id, u64 version = 1) {
    return {"history-rule-" + std::to_string(id), version, 91000 + id * 10 + version};
}
RelationOptions Options() {
    RelationOptions result; result.limits.source = {"history-capacity", 1, 9801};
    RelationTypeDefinition type; type.key = {100, 1}; type.meaning = "物件归属";
    type.source = {"history-ownership", 1, 9802};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}};
    type.attributes = {{31, {31, PropertyValueKind::TEXT, true, "移交说明", ""}}};
    result.types.emplace(type.key, type); return result;
}
RelationFactSpec Spec(WorldTime begin) {
    RelationFactSpec result; result.type = {100, 1}; result.endpoints = {{1, {2}}, {2, {1}}};
    result.attributes = {{31, PropertyValue(std::string("正式移交"))}}; result.begin = begin; return result;
}
RuleDefinition LongRule(WorldRuntimeProfile profile) {
    RuleDefinition result;
    if (profile == WorldRuntimeProfile::RELATIONS) result.source = Source(11);
    result.evaluator = [](const ActionSnapshot& view) {
        ActionEvaluation value; value.state = view.request.requested_state;
        if (view.request.action_id == 0) {
            value.reservation_mutations = {{{1}, 1, MutationOp::ADD, PropertyValue(i64{-2})}};
            if (view.profile == WorldRuntimeProfile::RELATIONS)
                value.relation_effects = {{RelationEffectKind::CREATE, {}, Spec(view.time)}};
        } else if (view.request.requested_state == ActionState::COMPLETED ||
                   view.request.requested_state == ActionState::CANCELLED) {
            if (view.profile == WorldRuntimeProfile::RELATIONS)
                for (const auto& [id, fact] : view.relations.Get()->facts)
                    if (!fact.closed) value.relation_effects.push_back({RelationEffectKind::CLOSE, id, {}});
        }
        return value;
    };
    return result;
}
RuleDefinition InstantRule(WorldRuntimeProfile profile, u64 version = 1) {
    RuleDefinition result;
    if (profile == WorldRuntimeProfile::RELATIONS) result.source = Source(20, version);
    result.evaluator = [version](const ActionSnapshot& view) {
        ActionEvaluation value; value.state = ActionState::COMPLETED;
        value.mutations = {{{1}, 1, MutationOp::ADD, PropertyValue(version == 1 ? i64{-1} : i64{1})}};
        if (version == 1 && view.profile == WorldRuntimeProfile::RELATIONS)
            value.relation_effects = {{RelationEffectKind::CREATE, {}, Spec(view.time)}};
        return value;
    };
    return result;
}
void Bind(WorldRuntime& runtime) {
    Require(runtime.RegisterRuleSet(11, LongRule(runtime.GetProfile())) == ErrorCode::SUCCESS &&
        runtime.RegisterRuleSet(20, InstantRule(runtime.GetProfile())) == ErrorCode::SUCCESS,
        "安装真实预约与移交规则");
}
std::unique_ptr<WorldRuntime> Empty(WorldRuntimeProfile profile) {
    std::unique_ptr<WorldRuntime> result;
    if (profile == WorldRuntimeProfile::RELATIONS)
        result = std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3, Options());
    else result = std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3);
    Bind(*result); return result;
}
std::unique_ptr<WorldRuntime> Initial(WorldRuntimeProfile profile) {
    auto result = Empty(profile);
    Require(result->CreateEntity({1}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(std::string(160, 'a'))}}).Succeeded() &&
        result->CreateEntity({2}, {{1, PropertyValue(i64{7})}}).Succeeded(), "正式创建实体字段");
    return result;
}
ActionRequest Request(const WorldRuntime& runtime, RuleId id, u64 key = 0,
    ActionState state = ActionState::PROPOSED) {
    ActionRequest result; result.address = runtime.GetAddress(); result.actor = {1}; result.target = {2};
    result.rule_id = id; result.request_id = key; result.requested_state = state; return result;
}
std::unique_ptr<WorldRuntime> Installed(const WorldCheckpoint& checkpoint) {
    auto result = Empty(checkpoint.profile);
    Require(result->RestoreCheckpoint(checkpoint) == ErrorCode::SUCCESS && result->ExportCheckpoint() == checkpoint,
        "实际规则新实例恢复合法完整历史");
    return result;
}
WorldRuntimeInstallation Installation(const WorldCheckpoint& checkpoint) {
    WorldRuntimeInstallation result; result.address = checkpoint.address; result.time_domain = checkpoint.time_domain;
    result.definition_version = checkpoint.definition_version; result.time_domain_version = checkpoint.time_domain_version;
    result.profile = checkpoint.profile;
    if (checkpoint.profile == WorldRuntimeProfile::RELATIONS) result.relations = checkpoint.relations.Get()->options;
    result.rules.emplace(11, LongRule(checkpoint.profile)); result.rules.emplace(20, InstantRule(checkpoint.profile));
    return result;
}
void CheckRejected(const WorldCheckpoint& before, const WorldCheckpoint& invalid, const WorldCheckpoint& legal_future) {
    Require(WorldRuntime::CheckCheckpoint(before) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpoint(legal_future) == ErrorCode::SUCCESS, "正常历史与真实较新候选结构合法");
    Check(WorldRuntime::CheckCheckpoint(invalid) != ErrorCode::SUCCESS, "非法阶段历史公共结构拒绝");
    auto live = Installed(before); const auto live_before = live->ExportCheckpoint();
    const auto restore = live->RestoreCheckpoint(invalid);
    Check(restore != ErrorCode::SUCCESS && live->ExportCheckpoint() == live_before,
        "存活owner恢复非法历史拒绝并保护完整边界");
    auto virgin = Empty(before.profile); const auto virgin_before = virgin->ExportCheckpoint();
    Check(virgin->RestoreCheckpoint(invalid) != ErrorCode::SUCCESS && virgin->ExportCheckpoint() == virgin_before,
        "首次安装不能接受非法生命周期");
    auto clone_owner = Installed(before); const auto boundary = clone_owner->CaptureAdoptionBoundary();
    auto output = Initial(before.profile); const auto output_pointer = output.get(); const auto output_before = output->ExportCheckpoint();
    const auto clone = clone_owner->CloneForCheckpoint(invalid, &output);
    Check(clone != ErrorCode::SUCCESS && output.get() == output_pointer && output->ExportCheckpoint() == output_before &&
        clone_owner->ExportCheckpoint() == boundary.checkpoint, "checkedClone非法历史拒绝保护非空旧输出");
    const auto candidate_before = output->ExportCheckpoint();
    const auto adoption = clone_owner->CommitCandidateIfUnchanged(boundary, *output, nullptr, &invalid);
    Check(adoption != ErrorCode::SUCCESS && clone_owner->ExportCheckpoint() == boundary.checkpoint &&
        output->ExportCheckpoint() == candidate_before, "非法候选或拒绝后的旧候选CAS不能改变正式边界");
    auto factory_output = Initial(before.profile); const auto factory_pointer = factory_output.get();
    const auto factory_before = factory_output->ExportCheckpoint();
    Check(WorldRuntime::CreateFromCheckpoint(invalid, Installation(invalid), &factory_output) != ErrorCode::SUCCESS &&
        factory_output.get() == factory_pointer && factory_output->ExportCheckpoint() == factory_before,
        "实际安装工厂非法历史拒绝保护非空旧实例");
    Check(live->RestoreCheckpoint(legal_future) == ErrorCode::SUCCESS && live->ExportCheckpoint() == legal_future,
        "非法恢复拒绝后同owner接受实际合法历史重试");
    Check(clone_owner->CloneForCheckpoint(legal_future, &output) == ErrorCode::SUCCESS &&
        output->ExportCheckpoint() == legal_future, "非法clone拒绝后同输出接受实际合法历史重试");
    auto retry_owner = Installed(before); const auto retry_boundary = retry_owner->CaptureAdoptionBoundary();
    auto retry_candidate = Installed(legal_future);
    Check(retry_owner->CommitCandidateIfUnchanged(retry_boundary, *retry_candidate, nullptr, &legal_future) == ErrorCode::SUCCESS &&
        retry_owner->ExportCheckpoint() == legal_future && retry_candidate->ExportCheckpoint() == legal_future,
        "独立真实合法候选CAS完整采用且候选保持");
    Check(WorldRuntime::CreateFromCheckpoint(legal_future, Installation(legal_future), &factory_output) == ErrorCode::SUCCESS &&
        factory_output->ExportCheckpoint() == legal_future, "同工厂输出可按实际合法历史重试");
}
void TestWaitingSplice(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-waiting-splice" : "scalar-waiting-splice";
    auto owner = Initial(profile); const auto start = owner->StartLongAction(Request(*owner, 11, 101));
    Require(start.Succeeded() && owner->AdvanceLongAction(start.action_id, ActionState::RUNNING, 1, 102).Succeeded() &&
        owner->AdvanceLongAction(start.action_id, ActionState::WAITING, 2, 103).Succeeded(), "真实Prepared Running Waiting形成");
    const auto before = owner->ExportCheckpoint();
    Check(owner->AdvanceLongAction(start.action_id, ActionState::COMPLETED, 4).error_code == ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT &&
        owner->ExportCheckpoint() == before, "正式入口禁止Waiting直接Completed");
    std::unique_ptr<WorldRuntime> generator;
    Require(owner->CloneForCheckpoint(before, &generator) == ErrorCode::SUCCESS, "合法等待态独立生成器");
    const auto middle = generator->AdvanceLongAction(start.action_id, ActionState::RUNNING, 3);
    Require(middle.Succeeded() && generator->AdvanceLongAction(start.action_id, ActionState::COMPLETED, 4).Succeeded(),
        "真实Waiting Running Completed形成");
    const auto legal = generator->ExportCheckpoint(); auto invalid = legal;
    invalid.actions.at(start.action_id).phases.erase(invalid.actions.at(start.action_id).phases.begin() + 3);
    std::erase_if(invalid.events, [&middle](const auto& event) { return event.revision == middle.revision; });
    Check(legal.entities.at({1}).fields.at(1) == PropertyValue(i64{8}) && legal.active_actions.empty(),
        "合法完成真实消费预约");
    CheckRejected(before, invalid, legal);
    Check(owner->ExportCheckpoint() == before && generator->ExportCheckpoint() == legal,
        "篡改夹具不污染真实来源与合法生成器");
}
WorldCheckpoint MergeSecondAction(const WorldCheckpoint& generated, ActionId first, ActionId second, bool active) {
    auto invalid = generated; auto original = invalid.actions.at(first); auto appended = invalid.actions.at(second);
    auto phase = appended.phases.front();
    if (invalid.profile == WorldRuntimeProfile::RELATIONS) phase.origin.action_id = first;
    auto request = original.request;
    original = appended; original.action_id = first;
    original.phases = generated.actions.at(first).phases; original.phases.push_back(phase);
    if (active) {
        request.action_id = first; request.requested_state = appended.state; request.at_time = appended.request.at_time;
    }
    original.request = request;
    if (invalid.profile == WorldRuntimeProfile::RELATIONS) original.origin.action_id = first;
    invalid.actions.at(first) = original; invalid.actions.erase(second);
    for (auto& event : invalid.events) if (event.action_id == second) {
        event.action_id = first;
        if (invalid.profile == WorldRuntimeProfile::RELATIONS) event.origin.action_id = first;
    }
    if (invalid.profile == WorldRuntimeProfile::RELATIONS)
        for (auto& [id, fact] : invalid.relations.Get()->facts) {
            (void)id;
            if (fact.created.action_id == second) fact.created.action_id = first;
            if (fact.closed && fact.closed->action_id == second) fact.closed->action_id = first;
        }
    if (active) {
        auto value = invalid.active_actions.at(second); invalid.active_actions.erase(second);
        value.action_id = first; value.request = original.request;
        value.started_revision = original.phases.front().revision; value.started_time = original.phases.front().time;
        value.start_origin = original.phases.front().origin;
        invalid.active_actions.emplace(first, value);
    }
    return invalid;
}
void TestInstantMultiplePhases(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-instant-phases" : "scalar-instant-phases";
    auto owner = Initial(profile); const auto first = owner->SubmitAction(Request(*owner, 20, 201));
    Require(first.Succeeded(), "真实即时行动建立移交"); const auto before = owner->ExportCheckpoint();
    std::unique_ptr<WorldRuntime> generator;
    Require(owner->CloneForCheckpoint(before, &generator) == ErrorCode::SUCCESS &&
        generator->RegisterRuleSet(20, InstantRule(profile, 2)) == ErrorCode::SUCCESS,
        "终态规则按实际新实现重绑定");
    const auto second = generator->SubmitAction(Request(*generator, 20));
    Require(second.Succeeded() && second.action_id != first.action_id, "第二即时行动具有独立发行身份");
    const auto legal = generator->ExportCheckpoint(); const auto invalid = MergeSecondAction(legal, first.action_id, second.action_id, false);
    Check(invalid.actions.at(first.action_id).request.action_id == 0 && invalid.actions.at(first.action_id).phases.size() == 2,
        "即时多phase夹具保留即时请求标识");
    CheckRejected(before, invalid, legal);
    Check(owner->ExportCheckpoint() == before && generator->ExportCheckpoint() == legal,
        "即时拼接不改变实际两个行动");
}
void TestTerminalContinuation(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-terminal-continuation" : "scalar-terminal-continuation";
    auto owner = Initial(profile); const auto start = owner->StartLongAction(Request(*owner, 11, 301));
    Require(start.Succeeded() && owner->AdvanceLongAction(start.action_id, ActionState::RUNNING, 1, 302).Succeeded() &&
        owner->AdvanceLongAction(start.action_id, ActionState::COMPLETED, 2, 303).Succeeded(), "真实长行动正式完成");
    const auto before = owner->ExportCheckpoint();
    Check(owner->AdvanceLongAction(start.action_id, ActionState::RUNNING, 3).error_code != ErrorCode::SUCCESS &&
        owner->ExportCheckpoint() == before, "正式终态不能恢复运行");
    std::unique_ptr<WorldRuntime> generator;
    Require(owner->CloneForCheckpoint(before, &generator) == ErrorCode::SUCCESS, "终态合法生成器");
    auto next_request = Request(*generator, 11); next_request.at_time = 3;
    const auto next = generator->StartLongAction(next_request);
    Require(next.Succeeded() && next.action_id != start.action_id, "新预约通过独立真实长行动开始");
    const auto legal = generator->ExportCheckpoint(); const auto invalid = MergeSecondAction(legal, start.action_id, next.action_id, true);
    Check(invalid.actions.at(start.action_id).phases.back().state == ActionState::PREPARED &&
        invalid.actions.at(start.action_id).phases[2].state == ActionState::COMPLETED,
        "终态续行夹具只向结束历史追加新Prepared");
    CheckRejected(before, invalid, legal);
    Check(owner->ExportCheckpoint() == before && generator->ExportCheckpoint() == legal, "结束原行动与新预约保持独立");
}
void TestInvalidLongInitial(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-invalid-initial" : "scalar-invalid-initial";
    auto owner = Initial(profile); const auto before = owner->ExportCheckpoint();
    const auto start = owner->StartLongAction(Request(*owner, 11, 401));
    Require(start.Succeeded(), "真实Prepared首阶段和预约形成"); const auto legal = owner->ExportCheckpoint();
    auto invalid = legal; auto& action = invalid.actions.at(start.action_id);
    action.state = ActionState::COMPLETED; action.request.requested_state = ActionState::COMPLETED;
    action.phases.front().state = ActionState::COMPLETED; invalid.active_actions.clear();
    invalid.receipts.at(401).receipt.state = ActionState::COMPLETED;
    invalid.receipts.at(401).request.requested_state = ActionState::COMPLETED;
    CheckRejected(before, invalid, legal);
    Check(owner->ExportCheckpoint() == legal, "非法首态夹具保护实际Prepared世界");
}
void TestLegalInitialStates(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-three-initial-states" : "scalar-three-initial-states";
    for (const ActionState initial : {ActionState::PREPARED, ActionState::RUNNING, ActionState::WAITING}) {
        for (const bool cancel : {false, true}) {
            auto owner = Initial(profile); const auto start = owner->StartLongAction(Request(*owner, 11, 501, initial));
            Require(start.Succeeded() && start.state == initial && owner->ReadField({1}, 1) == PropertyValue(i64{8}),
                "三种合法首态实际预约");
            const auto first = owner->ExportCheckpoint();
            Check(first.actions.at(start.action_id).phases.front().state == initial &&
                WorldRuntime::CheckCheckpoint(first) == ErrorCode::SUCCESS, "三种合法首态公共结构接受");
            auto installed = Installed(first);
            const auto boundary = owner->CaptureAdoptionBoundary();
            std::unique_ptr<WorldRuntime> candidate;
            Require(owner->CloneForCheckpoint(first, &candidate) == ErrorCode::SUCCESS, "合法初态checkedClone成功");
            if (!cancel && initial != ActionState::RUNNING)
                Require(candidate->AdvanceLongAction(start.action_id, ActionState::RUNNING, 1, 502).Succeeded(),
                    "真实合法进入Running");
            const auto terminal = candidate->AdvanceLongAction(start.action_id,
                cancel ? ActionState::CANCELLED : ActionState::COMPLETED, 2, 503);
            Require(terminal.Succeeded(), "三种初态按正式合法路径结束");
            const auto expected = candidate->ExportCheckpoint();
            Check(expected.active_actions.empty() && candidate->ReadField({1}, 1) == PropertyValue(cancel ? i64{10} : i64{8}) &&
                WorldRuntime::CheckCheckpoint(expected) == ErrorCode::SUCCESS, "合法取消释放及完成消费预约");
            Check(installed->RestoreCheckpoint(expected) == ErrorCode::SUCCESS && installed->ExportCheckpoint() == expected,
                "新实例可恢复同一实际合法结束历史");
            if (profile == WorldRuntimeProfile::SCALAR) {
                Require(installed->RestoreCheckpoint(first) == ErrorCode::SUCCESS && installed->ExportCheckpoint() == first,
                    "标量保留合法旧边界回退");
                if (!cancel && initial != ActionState::RUNNING)
                    Require(installed->AdvanceLongAction(start.action_id, ActionState::RUNNING, 1, 502).Succeeded(),
                        "标量合法回退后原Running请求重放");
                Check(installed->AdvanceLongAction(start.action_id,
                    cancel ? ActionState::CANCELLED : ActionState::COMPLETED, 2, 503) == terminal &&
                    installed->ExportCheckpoint() == expected, "标量合法回退后同键重放产生相同完整结果");
            }
            Check(owner->CommitCandidateIfUnchanged(boundary, *candidate, nullptr, &expected) == ErrorCode::SUCCESS &&
                owner->ExportCheckpoint() == expected && candidate->ExportCheckpoint() == expected, "三初态合法候选CAS共同采用");
            Check(owner->AdvanceLongAction(start.action_id, ActionState::RUNNING, 3).error_code != ErrorCode::SUCCESS &&
                owner->ExportCheckpoint() == expected, "全部正式终态拒绝再次推进");
        }
    }
}
void TestLegalSameBoundaryAdoption(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-same-boundary-adoption" : "scalar-same-boundary-adoption";
    auto owner = Initial(profile); const auto start = owner->StartLongAction(Request(*owner, 11, 601));
    Require(start.Succeeded(), "同边界采用控制先真实建立预约");
    const auto boundary = owner->CaptureAdoptionBoundary(); std::unique_ptr<WorldRuntime> candidate;
    Require(owner->CloneForCheckpoint(boundary.checkpoint, &candidate) == ErrorCode::SUCCESS,
        "同边界完整合法候选生成");
    Check(owner->CommitCandidateIfUnchanged(boundary, *candidate, nullptr, &boundary.checkpoint) == ErrorCode::SUCCESS &&
        owner->ExportCheckpoint() == boundary.checkpoint && candidate->ExportCheckpoint() == boundary.checkpoint,
        "相同合法边界允许CAS并保护候选");
    Check(owner->StartLongAction(Request(*owner, 11, 601)) == start && owner->ExportCheckpoint() == boundary.checkpoint,
        "同边界采用后真实重复请求保持原回执");
    Require(owner->AdvanceLongAction(start.action_id, ActionState::RUNNING, 1, 602).Succeeded() &&
        owner->AdvanceLongAction(start.action_id, ActionState::CANCELLED, 2, 603).Succeeded(),
        "同边界采用保留实际绑定 可继续并取消");
    Check(owner->ReadField({1}, 1) == PropertyValue(i64{10}) &&
        WorldRuntime::CheckCheckpoint(owner->ExportCheckpoint()) == ErrorCode::SUCCESS,
        "合法同边界采用后预约完整释放");
}
void TestInstantRequestState(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-instant-request-state" : "scalar-instant-request-state";
    for (auto state : {ActionState::PREPARED, ActionState::COMPLETED,
        static_cast<ActionState>(0), static_cast<ActionState>(255)}) {
        auto owner = Initial(profile);
        const auto before = owner->ExportCheckpoint();
        auto rejected_request = Request(*owner, 20, 701, state);
        Check(owner->SubmitAction(rejected_request).error_code == ErrorCode::ERR_WORLD_ACTION_INVALID &&
            owner->ExportCheckpoint() == before, "正式即时入口只接受PROPOSED请求，其他状态拒绝并保护源");
        std::unique_ptr<WorldRuntime> generator;
        Require(owner->CloneForCheckpoint(before, &generator) == ErrorCode::SUCCESS,
            "复制真实即时行动生成器");
        const auto receipt = generator->SubmitAction(Request(*generator, 20, 711));
        Require(receipt.Succeeded(), "合法即时行动正式结算");
        const auto legal = generator->ExportCheckpoint();
        auto invalid = legal;
        invalid.actions.at(receipt.action_id).request.requested_state = state;
        invalid.receipts.at(711).request.requested_state = state;
        CheckRejected(before, invalid, legal);
        Check(owner->ExportCheckpoint() == before && generator->ExportCheckpoint() == legal,
            "请求与缓存协调篡改不能影响真实来源和合法生成器");
    }
}
RuleDefinition InstantResultRule(WorldRuntimeProfile profile, ActionState state) {
    RuleDefinition result;
    if (profile == WorldRuntimeProfile::RELATIONS) result.source = Source(30);
    result.evaluator = [state](const ActionSnapshot&) {
        ActionEvaluation value; value.state = state;
        if (state != ActionState::REJECTED && state != ActionState::EXPIRED && state != ActionState::FAILED)
            value.mutations = {{{1}, 1, MutationOp::ADD, PropertyValue(i64{-1})}};
        return value;
    };
    return result;
}
void TestLegalInstantResults(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-instant-results" : "scalar-instant-results";
    for (const ActionState state : {ActionState::PREPARED, ActionState::RUNNING, ActionState::WAITING,
        ActionState::COMPLETED, ActionState::REJECTED, ActionState::CANCELLED, ActionState::INTERRUPTED,
        ActionState::EXPIRED, ActionState::FAILED}) {
        auto owner = Initial(profile);
        Require(owner->RegisterRuleSet(30, InstantResultRule(profile, state)) == ErrorCode::SUCCESS,
            "安装真实即时结果规则");
        const auto receipt = owner->SubmitAction(Request(*owner, 30, 801));
        const bool applied = state != ActionState::REJECTED && state != ActionState::EXPIRED && state != ActionState::FAILED;
        Require(receipt.Succeeded() && receipt.state == state && receipt.effects_applied == applied &&
            owner->ReadField({1}, 1) == PropertyValue(applied ? i64{9} : i64{10}),
            "九种正式即时结果保留实际结算能力");
        const auto legal = owner->ExportCheckpoint();
        Check(legal.actions.at(receipt.action_id).state == state &&
            legal.actions.at(receipt.action_id).phases.size() == 1 &&
            legal.actions.at(receipt.action_id).phases.front().state == state &&
            legal.receipts.at(801).receipt.state == state &&
            WorldRuntime::CheckCheckpoint(legal) == ErrorCode::SUCCESS,
            "已发布即时结果与唯一阶段及缓存一致且完整合法");
        std::unique_ptr<WorldRuntime> clone;
        Check(owner->CloneForCheckpoint(legal, &clone) == ErrorCode::SUCCESS &&
            clone && clone->ExportCheckpoint() == legal,
            "九种实际即时结果支持完整候选恢复");
    }
}
void TestInvalidInstantPublishedResults(WorldRuntimeProfile profile) {
    stage = profile == WorldRuntimeProfile::RELATIONS ? "relations-instant-published-state" : "scalar-instant-published-state";
    for (const ActionState state : {ActionState::PROPOSED, static_cast<ActionState>(0), static_cast<ActionState>(255)}) {
        auto owner = Initial(profile);
        Require(owner->RegisterRuleSet(30, InstantResultRule(profile, state)) == ErrorCode::SUCCESS,
            "安装真实非法即时结果规则");
        const auto before = owner->ExportCheckpoint();
        Check(!owner->SubmitAction(Request(*owner, 30, 811)).Succeeded() && owner->ExportCheckpoint() == before,
            "正式入口拒绝提议态和未知即时结果并保护完整源");
        std::unique_ptr<WorldRuntime> generator;
        Require(owner->CloneForCheckpoint(before, &generator) == ErrorCode::SUCCESS,
            "复制真实已发布即时行动生成器");
        const auto receipt = generator->SubmitAction(Request(*generator, 20, 821));
        Require(receipt.Succeeded(), "合法即时行动正式形成唯一已发布阶段");
        const auto legal = generator->ExportCheckpoint();
        auto invalid = legal;
        invalid.actions.at(receipt.action_id).state = state;
        invalid.actions.at(receipt.action_id).phases.front().state = state;
        invalid.receipts.at(821).receipt.state = state;
        Check(invalid.actions.at(receipt.action_id).request.requested_state == ActionState::PROPOSED &&
            invalid.receipts.at(821).request.requested_state == ActionState::PROPOSED,
            "已发布结果协调篡改保留原始合法提议请求");
        CheckRejected(before, invalid, legal);
        Check(owner->ExportCheckpoint() == before && generator->ExportCheckpoint() == legal,
            "已发布结果协调篡改不污染实际来源和合法生成器");
    }
}
}

int main() {
    for (const WorldRuntimeProfile profile : {WorldRuntimeProfile::RELATIONS, WorldRuntimeProfile::SCALAR}) {
        TestWaitingSplice(profile); TestInstantMultiplePhases(profile); TestTerminalContinuation(profile);
        TestInvalidLongInitial(profile); TestLegalInitialStates(profile); TestLegalSameBoundaryAdoption(profile);
        TestInstantRequestState(profile);
        TestLegalInstantResults(profile); TestInvalidInstantPublishedResults(profile);
    }
    std::printf("world_action_history_validation checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
