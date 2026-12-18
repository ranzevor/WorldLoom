// 旧标量运行时的纯时间反应回归；主体、目标和资源都来自正式创建入口。
#include <worldloom/kernel/world_runtime.hpp>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace worldloom::kernel;
unsigned checks = 0, failures = 0;
void Check(bool ok, const char* text) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL %s\n", text); }
}
constexpr WorldAddress address{748, 1};
void Test(unsigned rounds, unsigned derived, bool endless) {
    WorldRuntime runtime(address);
    const auto actor = runtime.CreateEntity({}, {{1, PropertyValue(i64{8})}}).identity;
    const auto target = runtime.CreateEntity({}, {{1, PropertyValue(i64{2})}}).identity;
    RuleDefinition rule;
    rule.budget = {rounds, derived};
    rule.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation value;
        value.state = ActionState::COMPLETED;
        value.mutations = {{snapshot.request.actor, 1, MutationOp::ADD, PropertyValue(i64{-1})}};
        value.resulting_time = 2;
        return value;
    };
    rule.reactions = {[endless](const ActionSnapshot& snapshot) {
        ActionEvaluation value;
        value.state = ActionState::COMPLETED;
        if (endless) value.resulting_time = snapshot.time + 1;
        else if (snapshot.time < 5) value.resulting_time = 5;
        return value;
    }};
    Check(runtime.RegisterRuleSet(1, rule) == ErrorCode::SUCCESS, "注册真实规则");
    const auto before = runtime.ExportCheckpoint();
    ActionRequest request{.address = address, .actor = actor, .target = target, .rule_id = 1, .request_id = 91,
        .at_time = std::nullopt};
    const auto receipt = runtime.SubmitAction(request);
    if (endless) {
        Check(receipt.error_code == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED,
            rounds < derived ? "纯时间轮次额度真实拒绝" : "纯时间派生额度真实拒绝");
        Check(runtime.ExportCheckpoint() == before, "纯时间超额保护完整旧检查点和缓存");
    } else {
        Check(receipt.Succeeded(), "有限纯时间反应成功");
        Check(runtime.GetWorldTime() == 5, "runtime纯时间反应采用time5");
        Check(receipt.time == 5, "receipt纯时间反应采用time5");
        Check(receipt.reaction_rounds == 1 && receipt.derived_event_count == 1, "真实推进计一轮一派生");
        const auto record = runtime.GetAction(receipt.action_id);
        Check(record && record->time == 5 && record->phases.back().time == 5, "action和phase实际time5");
        const auto after = runtime.ExportCheckpoint();
        Check(after.events.back().time == 5 && after.events.back().reaction_rounds == 1 &&
            after.events.back().derived_event_count == 1, "event实际time5和反应计数");
        Check(after.entities.at(actor).fields.at(1) == PropertyValue(i64{7}), "主规则ADD只采用一次");
        Check(runtime.SubmitAction(request) == receipt && runtime.ExportCheckpoint() == after, "重试缓存完整回执不再推进");
    }
}
void TestStableAndPast() {
    WorldRuntime runtime(address);
    const auto actor = runtime.CreateEntity({}, {{1, PropertyValue(i64{8})}}).identity;
    const auto target = runtime.CreateEntity({}, {{1, PropertyValue(i64{2})}}).identity;
    RuleDefinition rule;
    rule.evaluator = [](const auto&) { ActionEvaluation result; result.state = ActionState::COMPLETED; result.resulting_time = 2; return result; };
    rule.reactions = {[](const ActionSnapshot&) { ActionEvaluation result; result.state = ActionState::COMPLETED; result.resulting_time = 1; return result; }};
    Check(runtime.RegisterRuleSet(2, rule) == ErrorCode::SUCCESS, "过去纯时间反应规则");
    const auto before = runtime.ExportCheckpoint();
    ActionRequest request{.address = address, .actor = actor, .target = target, .rule_id = 2,
        .at_time = std::nullopt};
    Check(runtime.SubmitAction(request).error_code == ErrorCode::ERR_WORLD_TIME_REGRESSION &&
        runtime.ExportCheckpoint() == before, "空效果也先拒绝过去反应时间");
    rule.reactions = {[](const ActionSnapshot& snapshot) {
        ActionEvaluation result; result.state = ActionState::COMPLETED;
        result.resulting_time = snapshot.time;
        result.mutations = {{snapshot.request.actor, 1, MutationOp::ADD, PropertyValue(i64{0})}};
        return result;
    }};
    Check(runtime.RegisterRuleSet(2, rule) == ErrorCode::SUCCESS, "真实无变化反应规则");
    const auto receipt = runtime.SubmitAction(request);
    Check(receipt.Succeeded() && receipt.time == 2 && !receipt.effects_applied && receipt.reaction_rounds == 0 &&
        receipt.derived_event_count == 0, "ADD0同时间为稳定点不计接受轮次");
}
}
int main() {
    Test(4, 8, false);
    Test(2, 10, true);
    Test(10, 2, true);
    TestStableAndPast();
    std::printf("world_time_reactions checks=%u failures=%u\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
