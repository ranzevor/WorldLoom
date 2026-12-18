// 请求回执必须来自对应的真实行动阶段，恢复不得追加旧发布的虚构请求键。
#include <worldloom/kernel/world_runtime.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{760, 1};
enum class Mode { INSTANT, START, ADVANCE };
unsigned checks = 0, failures = 0;
const char* stage = "initial";

void Check(bool value, const char* reason) {
    ++checks;
    if (!value) {
        ++failures;
        std::fprintf(stderr, "FAIL stage=%s check=%u %s\n", stage, checks, reason);
    }
}
void Require(bool value, const char* reason) {
    Check(value, reason);
    if (!value) std::exit(2);
}

RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {"request-capacity", 1, 6001};
    RelationTypeDefinition type;
    type.key = {100, 1}; type.meaning = "物件归属";
    type.source = {"request-ownership", 1, 6002};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}};
    options.types.emplace(type.key, type);
    return options;
}

struct Fixture {
    std::unique_ptr<WorldRuntime> runtime;
    std::shared_ptr<unsigned> evaluations;
    WorldRuntimeInstallation installation;
};

WorldRuntimeInstallation Installation(bool relation, const std::shared_ptr<unsigned>& evaluations) {
    WorldRuntimeInstallation installation;
    installation.address = kAddress; installation.time_domain = 4;
    installation.definition_version = 2; installation.time_domain_version = 3;
    installation.profile = relation ? WorldRuntimeProfile::RELATIONS : WorldRuntimeProfile::SCALAR;
    if (relation) installation.relations = Options();
    const auto source = [relation](RuleId rule) {
        return relation ? RuleImplementationSource{"request-rule-" + std::to_string(rule), 1, 6000 + rule} :
            RuleImplementationSource{};
    };
    RuleDefinition instant;
    instant.source = source(11);
    instant.evaluator = [evaluations](const ActionSnapshot& view) {
        ++*evaluations;
        ActionEvaluation result; result.state = ActionState::COMPLETED;
        result.mutations = {{view.request.target, 1, MutationOp::ADD, PropertyValue(i64{2})}};
        result.resulting_time = view.time + 1;
        if (view.relations.IsPresent() && view.relations.Get()->facts.empty()) {
            RelationFactSpec spec; spec.type = {100, 1};
            spec.endpoints = {{1, view.request.target}, {2, view.request.actor}};
            spec.begin = *result.resulting_time;
            result.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        }
        return result;
    };
    installation.rules.emplace(11, instant);
    RuleDefinition long_action;
    long_action.source = source(12);
    long_action.evaluator = [evaluations](const ActionSnapshot& view) {
        ++*evaluations;
        ActionEvaluation result;
        result.state = view.request.action_id == 0 && view.request.parameters == "先等候" ?
            ActionState::WAITING : view.request.requested_state;
        result.resulting_time = view.time + 2;
        if (view.request.action_id == 0)
            result.reservation_mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        return result;
    };
    installation.rules.emplace(12, long_action);
    return installation;
}

Fixture Empty(bool relation) {
    Fixture fixture;
    fixture.runtime = relation ? std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3, Options()) :
        std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3);
    fixture.evaluations = std::make_shared<unsigned>(0);
    fixture.installation = Installation(relation, fixture.evaluations);
    Require(fixture.runtime->RegisterRuleSet(11, fixture.installation.rules.at(11)) == ErrorCode::SUCCESS,
            "即时规则实际安装");
    Require(fixture.runtime->RegisterRuleSet(12, fixture.installation.rules.at(12)) == ErrorCode::SUCCESS,
            "预约和推进规则实际安装");
    return fixture;
}

ActionRequest Request(const WorldRuntime& runtime, RuleId rule, u64 key, WorldTime time) {
    ActionRequest request;
    request.address = runtime.GetAddress(); request.actor = {2}; request.target = {1};
    request.rule_id = rule; request.request_id = key; request.at_time = time;
    request.expected_revision = runtime.GetRevision(); request.parameters = "正式运输";
    return request;
}

Fixture Initial(bool relation, Mode mode) {
    auto fixture = Empty(relation);
    for (u64 id = 1; id <= 4; ++id)
        Require(fixture.runtime->CreateEntity({id}, {{1, PropertyValue(i64{id == 4 ? 40 : 10})}}).Succeeded(),
                "来源实体正式创建");
    Require(fixture.runtime->SubmitAction(Request(*fixture.runtime, 11, 201, 2)).Succeeded(),
            "真实即时行动发布并缓存");
    if (mode != Mode::INSTANT) {
        const auto started = fixture.runtime->StartLongAction(Request(*fixture.runtime, 12, 301, 4));
        Require(started.Succeeded(), "真实长行动启动并缓存");
        if (mode == Mode::ADVANCE)
            Require(fixture.runtime->AdvanceLongAction(started.action_id, ActionState::RUNNING, 7, 302).Succeeded(),
                    "真实长行动推进并缓存");
    }
    const auto checkpoint = fixture.runtime->ExportCheckpoint();
    Require(WorldRuntime::CheckCheckpoint(checkpoint) == ErrorCode::SUCCESS,
            "真实来源全部请求回执结构有效");
    if (relation) Require(!checkpoint.relations.Get()->facts.empty(), "来源包含真实正式关系事实");
    return fixture;
}

u64 Key(Mode mode) { return mode == Mode::INSTANT ? 201 : mode == Mode::START ? 301 : 302; }

ActionReceipt Replay(WorldRuntime& runtime, const CachedRequestReceipt& cached) {
    if (cached.kind == RequestKind::SUBMIT_ACTION) return runtime.SubmitAction(cached.request);
    if (cached.kind == RequestKind::START_LONG_ACTION) return runtime.StartLongAction(cached.request);
    return runtime.AdvanceLongAction(cached.request.action_id, cached.request.requested_state,
                                     cached.request.at_time, cached.request.request_id);
}

void Mutate(CachedRequestReceipt& cached, const WorldCheckpoint& source, Mode mode, unsigned change) {
    if (change == 0) cached.request.target = {4};
    if (change == 1) cached.request.parameters = "另一项运输";
    if (change == 2) {
        if (mode == Mode::INSTANT) {
            cached.kind = RequestKind::START_LONG_ACTION;
            cached.request.requested_state = ActionState::PREPARED;
        } else if (mode == Mode::START) {
            cached.kind = RequestKind::SUBMIT_ACTION;
            cached.request.requested_state = ActionState::PROPOSED;
        } else {
            const u64 key = cached.request.request_id;
            cached.kind = RequestKind::START_LONG_ACTION;
            cached.request = source.receipts.at(301).request;
            cached.request.request_id = key;
        }
    }
    if (change == 3)
        cached.request.requested_state = mode == Mode::INSTANT ? ActionState::RUNNING :
            mode == Mode::START ? ActionState::COMPLETED : ActionState::WAITING;
}

void TestCanonicalRequests() {
    for (const bool relation : {false, true}) {
        stage = relation ? "relation-canonical-requests" : "scalar-canonical-requests";
        auto source = Initial(relation, Mode::ADVANCE);
        const auto before = source.runtime->ExportCheckpoint();
        const auto evaluations = *source.evaluations;
        for (const u64 key : {u64{201}, u64{301}, u64{302}}) {
            Check(Replay(*source.runtime, before.receipts.at(key)) == before.receipts.at(key).receipt &&
                  source.runtime->ExportCheckpoint() == before && *source.evaluations == evaluations,
                  "即时启动推进重放只返回对应的真实原阶段");
        }
        Check(before.receipts.at(201).request.at_time == 2 && before.receipts.at(201).receipt.time == 3 &&
              before.receipts.at(301).request.at_time == 4 && before.receipts.at(301).receipt.time == 6 &&
              before.receipts.at(302).request.at_time == 7 && before.receipts.at(302).receipt.time == 9,
              "请求时刻与实际结算时刻允许不同");
        Check(before.actions.at(before.receipts.at(301).receipt.action_id).request.request_id == 302 &&
              before.receipts.at(301).request.request_id == 301,
              "旧启动缓存不依赖行动顶层最新请求键");
        auto restored = Empty(relation);
        Require(restored.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS,
                "双模式真实完整缓存恢复");
        for (const u64 key : {u64{201}, u64{301}, u64{302}})
            Check(Replay(*restored.runtime, before.receipts.at(key)) == before.receipts.at(key).receipt &&
                  restored.runtime->ExportCheckpoint() == before && *restored.evaluations == 0,
                  "恢复后的真实原请求无重复效果");
        std::unique_ptr<WorldRuntime> future;
        Require(source.runtime->CloneForCheckpoint(before, &future) == ErrorCode::SUCCESS,
                "复制真实原请求历史");
        Require(future->AdvanceTime(20) == ErrorCode::SUCCESS, "候选正式发布新时刻");
        auto request = Request(*future, 11, 603, 21); request.target = {4}; request.parameters = "新物件运输";
        const auto fresh = future->SubmitAction(request);
        Require(fresh.Succeeded(), "新请求真实形成新行动发布");
        const auto expected = future->ExportCheckpoint();
        Check(expected.actions.at(fresh.action_id).request == request &&
              expected.receipts.at(603).request == request && expected.entities.at({4}).fields.at(1) == PropertyValue(i64{42}),
              "新键真实请求行动回执与效果一致");
        const auto boundary = source.runtime->CaptureAdoptionBoundary();
        Check(source.runtime->CommitCandidateIfUnchanged(boundary, *future) == ErrorCode::SUCCESS &&
              source.runtime->ExportCheckpoint() == expected && future->ExportCheckpoint() == expected,
              "来自新发布的真实新缓存完整采用");
    }
}

void TestStartRequestedAndActualStates() {
    for (const bool relation : {false, true}) {
        stage = relation ? "relation-start-actual-state" : "scalar-start-actual-state";
        for (const ActionState requested : {ActionState::PREPARED, ActionState::RUNNING, ActionState::WAITING}) {
            auto source = Initial(relation, Mode::INSTANT);
            auto request = Request(*source.runtime, 12, 301, 4);
            request.requested_state = requested; request.parameters = "先等候";
            const auto receipt = source.runtime->StartLongAction(request);
            Require(receipt.Succeeded() && receipt.state == ActionState::WAITING,
                    "启动规则正式选择允许的实际等候阶段");
            const auto before = source.runtime->ExportCheckpoint();
            Check(before.receipts.at(301).request.requested_state == requested &&
                  before.actions.at(receipt.action_id).phases.front().state == ActionState::WAITING,
                  "启动请求阶段与实际规则阶段分别保留");
            auto restored = Empty(relation);
            Require(restored.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS,
                    "实际启动状态不同的完整边界恢复");
            Check(restored.runtime->StartLongAction(request) == receipt && restored.runtime->ExportCheckpoint() == before &&
                  *restored.evaluations == 0, "恢复重放保留原启动请求和实际结果");
        }
    }
}

void TestSelfConsistentRequestFields() {
    for (const bool relation : {false, true}) {
        for (const Mode mode : {Mode::INSTANT, Mode::START, Mode::ADVANCE}) {
            for (unsigned change = 0; change < 4; ++change) {
                stage = relation ? "relation-cache-request-fields" : "scalar-cache-request-fields";
                auto source = Initial(relation, mode);
                const auto before = source.runtime->ExportCheckpoint();
                const auto original = before.receipts.at(Key(mode));
                auto malformed = before;
                Mutate(malformed.receipts.at(Key(mode)), before, mode, change);
                const auto saved_input = malformed;
                Check(WorldRuntime::CheckCheckpoint(malformed) != ErrorCode::SUCCESS,
                      "单个请求种类目标参数或阶段不符必须拒绝");
                auto candidate = Empty(relation);
                const auto old_output = candidate.runtime->ExportCheckpoint();
                const auto restored = candidate.runtime->RestoreCheckpoint(malformed);
                Check(restored != ErrorCode::SUCCESS, "新实例恢复拒绝不对应真实阶段的请求");
                Check(candidate.runtime->ExportCheckpoint() == old_output && *candidate.evaluations == 0,
                      "恢复拒绝保护旧输出并且不执行规则");
                if (restored != ErrorCode::SUCCESS)
                    Require(candidate.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS,
                            "同对象拒绝后恢复真实请求历史");
                const auto replay_before = candidate.runtime->ExportCheckpoint();
                Check(Replay(*candidate.runtime, original) == original.receipt &&
                      candidate.runtime->ExportCheckpoint() == replay_before && *candidate.evaluations == 0,
                      "真实原请求仍可对应原阶段重试");
                Check(source.runtime->ExportCheckpoint() == before && malformed == saved_input,
                      "请求校验恢复和重放保护来源及输入");
            }
        }
    }
}

void TestOldPhaseCannotAcquireNewRequest() {
    for (const bool relation : {false, true}) {
        for (const Mode mode : {Mode::INSTANT, Mode::START, Mode::ADVANCE}) {
            for (unsigned change = 0; change < 4; ++change) {
                stage = relation ? "relation-new-key-old-phase" : "scalar-new-key-old-phase";
                auto source = Initial(relation, mode);
                const auto before = source.runtime->ExportCheckpoint();
                std::unique_ptr<WorldRuntime> future;
                Require(source.runtime->CloneForCheckpoint(before, &future) == ErrorCode::SUCCESS,
                        "复制真实原发布");
                Require(future->AdvanceTime(20) == ErrorCode::SUCCESS,
                        "未来只有真实时间发布");
                auto malformed = future->ExportCheckpoint();
                auto added = before.receipts.at(Key(mode));
                added.request.request_id = 601;
                Mutate(added, before, mode, change);
                malformed.receipts.emplace(601, added);
                const auto saved_input = malformed;
                Require(malformed.receipts.at(Key(mode)) == before.receipts.at(Key(mode)) &&
                        malformed.actions == before.actions, "旧键与真实行动阶段保持原样");
                Check(WorldRuntime::CheckCheckpoint(malformed) != ErrorCode::SUCCESS,
                      "新键不能复制旧阶段回执声明另一请求");
                auto candidate = Empty(relation);
                const auto old_candidate = candidate.runtime->ExportCheckpoint();
                const auto imported = candidate.runtime->RestoreCheckpoint(malformed);
                Check(imported != ErrorCode::SUCCESS && candidate.runtime->ExportCheckpoint() == old_candidate,
                      "独立新实例拒绝新键借用旧行动");
                auto cas_owner = Empty(relation);
                Require(cas_owner.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS,
                        "建立比较采用的已知原发布");
                const auto boundary = cas_owner.runtime->CaptureAdoptionBoundary();
                Check(cas_owner.runtime->CommitCandidateIfUnchanged(boundary, *candidate.runtime) != ErrorCode::SUCCESS &&
                      cas_owner.runtime->ExportCheckpoint() == before,
                      "比较采用拒绝虚构缓存或未发布原请求");
                if (imported != ErrorCode::SUCCESS)
                    Require(candidate.runtime->RestoreCheckpoint(future->ExportCheckpoint()) == ErrorCode::SUCCESS,
                            "拒绝后恢复真实未来边界");
                const auto replay_before = candidate.runtime->ExportCheckpoint();
                const auto replay = Replay(*candidate.runtime, added);
                auto expected_error = ErrorCode::ERR_WORLD_STALE_REVISION;
                if (added.kind == RequestKind::ADVANCE_LONG_ACTION)
                    expected_error = added.request.requested_state == ActionState::RUNNING ?
                        ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT : ErrorCode::ERR_WORLD_TIME_REGRESSION;
                else if (added.kind == RequestKind::SUBMIT_ACTION && added.request.requested_state != ActionState::PROPOSED)
                    expected_error = ErrorCode::ERR_WORLD_ACTION_INVALID;
                Check(replay.error_code == expected_error && candidate.runtime->ExportCheckpoint() == replay_before &&
                      *candidate.evaluations == 0 && candidate.runtime->ExportCheckpoint().receipts.count(601) == 0,
                      "旧阶段、时间或修订的新请求明确拒绝且不借用原阶段");
                auto restore_owner = Empty(relation);
                Require(restore_owner.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS,
                        "建立已知原发布的恢复目标");
                Check(restore_owner.runtime->RestoreCheckpoint(malformed) != ErrorCode::SUCCESS &&
                      restore_owner.runtime->ExportCheckpoint() == before, "正式恢复拒绝旧发布的新缓存声明");
                std::unique_ptr<WorldRuntime> output;
                Require(source.runtime->CloneForCheckpoint(before, &output) == ErrorCode::SUCCESS,
                        "建立非空旧克隆输出");
                const auto* old_pointer = output.get(); const auto old_output = output->ExportCheckpoint();
                Check(source.runtime->CloneForCheckpoint(malformed, &output) != ErrorCode::SUCCESS &&
                      output.get() == old_pointer && output->ExportCheckpoint() == old_output,
                      "克隆拒绝保护非空旧输出");
                Check(source.runtime->ExportCheckpoint() == before && malformed == saved_input,
                      "全部入口保护真实来源及独立恶例输入");
            }
        }
    }
}

struct FuturePublication {
    std::unique_ptr<WorldRuntime> runtime;
    WorldCheckpoint startup_before;
    WorldCheckpoint phase_before;
    ActionId action_id = 0;
    u64 cache_key = 801;
};

FuturePublication PublishFuture(Fixture& source, Mode mode, bool optional_revision = false) {
    FuturePublication future;
    Require(source.runtime->CloneForCheckpoint(source.runtime->ExportCheckpoint(), &future.runtime) == ErrorCode::SUCCESS,
            "从旧前缀复制真实发布候选");
    Require(future.runtime->AdvanceTime(20) == ErrorCode::SUCCESS, "新行动前正式发布时间边界");
    future.startup_before = future.runtime->ExportCheckpoint();
    future.phase_before = future.startup_before;
    auto request = Request(*future.runtime, mode == Mode::INSTANT ? 11 : 12, 801, optional_revision ? 20 : 21);
    request.target = {4}; request.parameters = "新物件运输";
    if (optional_revision) request.expected_revision = 0;
    const auto first = mode == Mode::INSTANT ? future.runtime->SubmitAction(request) : future.runtime->StartLongAction(request);
    Require(first.Succeeded(), "新行动从真实接纳边界发布");
    future.action_id = first.action_id;
    if (mode == Mode::ADVANCE) {
        Require(future.runtime->AdvanceTime(30) == ErrorCode::SUCCESS, "推进前正式发布更晚时间边界");
        future.phase_before = future.runtime->ExportCheckpoint();
        Require(future.runtime->AdvanceLongAction(first.action_id, ActionState::RUNNING,
                optional_revision ? 30 : 31, 802).Succeeded(), "新阶段在全局时间边界后实际发布");
        future.cache_key = 802;
    }
    Require(WorldRuntime::CheckCheckpoint(future.runtime->ExportCheckpoint()) == ErrorCode::SUCCESS,
            "真实未来发布通过公共一致性检查");
    return future;
}

void CheckMetadataRejection(Fixture& source, const WorldCheckpoint& before,
                            const WorldCheckpoint& invalid, const WorldCheckpoint& good) {
    const bool relation = before.profile == WorldRuntimeProfile::RELATIONS;
    const auto check = WorldRuntime::CheckCheckpoint(invalid);
    Check(check != ErrorCode::SUCCESS, "协调请求元数据不能绕过历史接纳前置条件");
    auto fresh = Empty(relation);
    const auto old_fresh = fresh.runtime->ExportCheckpoint();
    const auto imported = fresh.runtime->RestoreCheckpoint(invalid);
    Check(imported != ErrorCode::SUCCESS && fresh.runtime->ExportCheckpoint() == old_fresh && *fresh.evaluations == 0,
          "首次恢复拒绝无法实际接纳的协调请求并保护完整输出");
    auto live = Empty(relation);
    Require(live.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS, "建立只含旧前缀的存活恢复目标");
    const auto live_restore = live.runtime->RestoreCheckpoint(invalid);
    Check(live_restore != ErrorCode::SUCCESS && live.runtime->ExportCheckpoint() == before && *live.evaluations == 0,
          "新行动不在旧前缀时仍拒绝非法请求元数据");
    std::unique_ptr<WorldRuntime> clone;
    Require(source.runtime->CloneForCheckpoint(before, &clone) == ErrorCode::SUCCESS, "建立非空旧克隆实例");
    const auto* old_clone = clone.get(); const auto old_clone_point = clone->ExportCheckpoint();
    const auto cloned = source.runtime->CloneForCheckpoint(invalid, &clone);
    Check(cloned != ErrorCode::SUCCESS && clone.get() == old_clone && clone->ExportCheckpoint() == old_clone_point,
          "检查克隆拒绝协调请求并保护旧实例");
    auto cas_owner = Empty(relation);
    Require(cas_owner.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS, "建立旧前缀比较采用目标");
    const auto boundary = cas_owner.runtime->CaptureAdoptionBoundary();
    const auto candidate_before = fresh.runtime->ExportCheckpoint();
    const auto adopted = cas_owner.runtime->CommitCandidateIfUnchanged(boundary, *fresh.runtime, nullptr, &invalid);
    Check(adopted != ErrorCode::SUCCESS && cas_owner.runtime->ExportCheckpoint() == before &&
          fresh.runtime->ExportCheckpoint() == candidate_before,
          "非法候选或未准备候选的比较采用不能改变正式状态");
    auto factory = Empty(relation);
    Require(factory.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS, "建立工厂非空旧输出");
    const auto* old_factory = factory.runtime.get();
    const auto created = WorldRuntime::CreateFromCheckpoint(invalid, factory.installation, &factory.runtime);
    Check(created != ErrorCode::SUCCESS && factory.runtime.get() == old_factory &&
          factory.runtime->ExportCheckpoint() == before && *factory.evaluations == 0,
          "实际安装工厂拒绝未满足历史接纳条件的请求");
    std::printf("request metadata profile=%s check=%u fresh=%u live=%u clone=%u cas=%u factory=%u\n",
                relation ? "relations" : "scalar", static_cast<unsigned>(check), static_cast<unsigned>(imported),
                static_cast<unsigned>(live_restore), static_cast<unsigned>(cloned), static_cast<unsigned>(adopted),
                static_cast<unsigned>(created));
    if (imported != ErrorCode::SUCCESS)
        Check(fresh.runtime->RestoreCheckpoint(good) == ErrorCode::SUCCESS && fresh.runtime->ExportCheckpoint() == good,
              "首次恢复拒绝后接受真实未来发布");
    if (live_restore != ErrorCode::SUCCESS)
        Check(live.runtime->RestoreCheckpoint(good) == ErrorCode::SUCCESS && live.runtime->ExportCheckpoint() == good,
              "存活恢复拒绝后接受真实未来发布");
    Check(source.runtime->CloneForCheckpoint(good, &clone) == ErrorCode::SUCCESS && clone->ExportCheckpoint() == good,
          "同克隆输出可接受真实未来发布");
    Check(WorldRuntime::CreateFromCheckpoint(good, factory.installation, &factory.runtime) == ErrorCode::SUCCESS &&
          factory.runtime->ExportCheckpoint() == good && *factory.evaluations == 0,
          "同工厂输出可接受真实未来发布且不重新评估规则");
    auto good_owner = Empty(relation);
    Require(good_owner.runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS, "建立合法未来采用对照目标");
    const auto good_boundary = good_owner.runtime->CaptureAdoptionBoundary();
    Check(good_owner.runtime->CommitCandidateIfUnchanged(good_boundary, *clone, nullptr, &good) == ErrorCode::SUCCESS &&
          good_owner.runtime->ExportCheckpoint() == good && clone->ExportCheckpoint() == good,
          "真实未来候选仍能完整比较采用");
}

void TestCoordinatedPreconditions() {
    for (const bool relation : {false, true}) {
        for (const Mode mode : {Mode::INSTANT, Mode::START, Mode::ADVANCE}) {
            for (unsigned change = 0; change < 2; ++change) {
                stage = relation ? (change == 0 ? "relation-coordinated-revision" : "relation-coordinated-time") :
                    (change == 0 ? "scalar-coordinated-revision" : "scalar-coordinated-time");
                auto source = Initial(relation, Mode::INSTANT);
                const auto before = source.runtime->ExportCheckpoint();
                auto future = PublishFuture(source, mode);
                const auto good = future.runtime->ExportCheckpoint();
                const auto& action = good.actions.at(future.action_id);
                Require(before.actions.count(future.action_id) == 0 && before.receipts.count(801) == 0 &&
                        before.receipts.count(802) == 0, "存活来源旧前缀不包含新行动及请求");
                const auto event = std::find_if(good.events.begin(), good.events.end(), [&](const auto& value) {
                    return value.revision == good.receipts.at(future.cache_key).receipt.revision;
                });
                Require(event != good.events.end() && event != good.events.begin() &&
                        (event - 1)->kind == WorldEventKind::TIME_ADVANCED &&
                        (event - 1)->time == (mode == Mode::ADVANCE ? 30 : 20),
                        "目标实际阶段紧随正式全局时间发布");
                auto invalid = good;
                auto& changed_action = invalid.actions.at(future.action_id);
                auto& changed_cache = invalid.receipts.at(change == 0 ? 801 : future.cache_key);
                if (change == 0) {
                    const auto wrong_revision = action.phases.front().revision;
                    changed_action.request.expected_revision = wrong_revision;
                    changed_cache.request.expected_revision = wrong_revision;
                    if (auto active = invalid.active_actions.find(future.action_id); active != invalid.active_actions.end())
                        active->second.request.expected_revision = wrong_revision;
                    Require(wrong_revision != 0 && wrong_revision != action.phases.front().revision - 1 &&
                            changed_action.request.expected_revision == changed_cache.request.expected_revision,
                            "行动与启动缓存协调保留同一个非零错误修订");
                    if (mode == Mode::ADVANCE)
                        Require(invalid.receipts.at(802).request.expected_revision == 0,
                                "推进缓存仍保留正式最小请求键");
                } else {
                    const auto wrong_time = (event - 1)->time - 1;
                    changed_action.request.at_time = wrong_time;
                    changed_cache.request.at_time = wrong_time;
                    if (auto active = invalid.active_actions.find(future.action_id); active != invalid.active_actions.end())
                        active->second.request.at_time = wrong_time;
                    Require(wrong_time < (event - 1)->time && wrong_time <= action.phases.back().time &&
                            changed_action.request.at_time == changed_cache.request.at_time &&
                            (mode != Mode::ADVANCE || wrong_time >= action.phases.front().time),
                            "请求时刻协调修改且仅违反全局接纳时间边界");
                }
                const auto saved_input = invalid;
                std::unique_ptr<WorldRuntime> control;
                const auto& control_point = change == 0 ? future.startup_before : future.phase_before;
                Require(source.runtime->CloneForCheckpoint(control_point, &control) == ErrorCode::SUCCESS,
                        "还原对应阶段发布前的真实接纳环境");
                const auto evaluations = *source.evaluations;
                const auto refused = Replay(*control, changed_cache);
                Check(refused.error_code == (change == 0 ? ErrorCode::ERR_WORLD_STALE_REVISION :
                      ErrorCode::ERR_WORLD_TIME_REGRESSION) && control->ExportCheckpoint() == control_point &&
                      *source.evaluations == evaluations,
                      "正式行动入口拒绝相同元数据且不评估或发布");
                CheckMetadataRejection(source, before, invalid, good);
                Check(source.runtime->ExportCheckpoint() == before && future.runtime->ExportCheckpoint() == good &&
                      invalid == saved_input && *source.evaluations == evaluations,
                      "协调元数据全部入口保护来源、实际未来和独立恶例输入");
            }
        }
    }
}

void TestOptionalPreconditionControls() {
    for (const bool relation : {false, true}) {
        stage = relation ? "relation-optional-preconditions" : "scalar-optional-preconditions";
        for (const Mode mode : {Mode::INSTANT, Mode::START, Mode::ADVANCE}) {
            auto source = Initial(relation, Mode::INSTANT);
            auto future = PublishFuture(source, mode, true);
            const auto good = future.runtime->ExportCheckpoint();
            Check(good.actions.at(future.action_id).request.expected_revision == 0 &&
                  good.receipts.at(future.cache_key).request.at_time == (mode == Mode::ADVANCE ? 30 : 20),
                  "可选修订零与全局边界相等时刻来自实际接纳");
            auto installed = Empty(relation);
            Check(WorldRuntime::CreateFromCheckpoint(good, installed.installation, &installed.runtime) == ErrorCode::SUCCESS &&
                  installed.runtime->ExportCheckpoint() == good, "实际工厂保留可选修订与边界时刻的合法历史");
            Check(Replay(*installed.runtime, good.receipts.at(future.cache_key)) == good.receipts.at(future.cache_key).receipt &&
                  installed.runtime->ExportCheckpoint() == good && *installed.evaluations == 0,
                  "合法边界请求恢复后可重放且不重复规则效果");
        }
    }
}
}

int main() {
    TestCanonicalRequests();
    TestStartRequestedAndActualStates();
    TestSelfConsistentRequestFields();
    TestOldPhaseCannotAcquireNewRequest();
    TestCoordinatedPreconditions();
    TestOptionalPreconditionControls();
    std::printf("world request history checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
