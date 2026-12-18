// 原标量路径的预约/反应顺序回归；暂视图与正式采用必须表示同一计算结果。
#include <worldloom/kernel/world_runtime.hpp>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using namespace worldloom::kernel;
unsigned checks = 0, failures = 0;
void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL %s\n", reason); }
}
void Test(i64 primary_add, ActionState terminal) {
    constexpr WorldAddress address{750, 1};
    WorldRuntime runtime(address);
    const auto actor = runtime.CreateEntity({}, {{1, PropertyValue(i64{10})}}).identity;
    const auto target = runtime.CreateEntity({}, {{1, PropertyValue(i64{20})}}).identity;
    std::vector<i64> observed;
    RuleDefinition rule;
    rule.evaluator = [primary_add](const ActionSnapshot& view) {
        ActionEvaluation result; result.state = view.request.requested_state;
        if (view.request.action_id == 0) {
            if (primary_add != 0) result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(primary_add)}};
            result.reservation_mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{-2})}};
        }
        return result;
    };
    rule.reactions = {[&observed, primary_add](const ActionSnapshot& view) {
        ActionEvaluation result; result.state = view.request.requested_state;
        if (view.request.action_id != 0) return result;
        const auto available = std::get<i64>(view.ReadField(view.request.actor, 1)->StorageValue());
        observed.push_back(available);
        if (available == 8 + primary_add)
            result.mutations = {{view.request.actor, 1, MutationOp::SET, PropertyValue(i64{100})}};
        return result;
    }};
    Check(runtime.RegisterRuleSet(1, rule) == ErrorCode::SUCCESS, "安装真实主/预约/反应规则");
    const ActionRequest request{.address = address, .actor = actor, .target = target, .rule_id = 1, .request_id = 171,
        .at_time = std::nullopt};
    const auto start = runtime.StartLongAction(request);
    Check(start.Succeeded() && start.state == ActionState::PREPARED && start.reaction_rounds == 1 && start.derived_event_count == 1,
        "启动和反应真实采用");
    Check(observed == std::vector<i64>{8 + primary_add, 100}, "第一反应看到主加预约后值 下一轮真实稳定100");
    Check(runtime.ReadField(actor, 1) == PropertyValue(i64{100}), "正式字段与反应最后稳定候选100一致");
    const auto prepared = runtime.ExportCheckpoint();
    Check(prepared.active_actions.at(start.action_id).reservations ==
        std::vector<StateMutation>{{actor, 1, MutationOp::ADD, PropertyValue(i64{-2})}}, "实际预约保留恰一扣费");
    Check(prepared.events.back().mutation_count == static_cast<u32>(primary_add == 0 ? 2 : 3), "主/预约/反应原效果计数");
    Check(runtime.StartLongAction(request) == start && runtime.ExportCheckpoint() == prepared && observed.size() == 2,
        "重复启动缓存真实结果不再次运行反应");
    if (terminal == ActionState::COMPLETED)
        Check(runtime.AdvanceLongAction(start.action_id, ActionState::RUNNING).Succeeded(), "完成前进入Running");
    const auto end = runtime.AdvanceLongAction(start.action_id, terminal);
    Check(end.Succeeded() && runtime.ExportCheckpoint().active_actions.empty(), "终态清理活动预约");
    Check(runtime.ReadField(actor, 1) == PropertyValue(i64{terminal == ActionState::COMPLETED ? 100 : 102}),
        "完成消费预约 取消只在已采用100上释放一次");
    Check(WorldRuntime::CheckCheckpoint(runtime.ExportCheckpoint()) == ErrorCode::SUCCESS, "正式标量历史完整");
}
}
int main() {
    Test(0, ActionState::CANCELLED); Test(3, ActionState::COMPLETED);
    std::printf("world_reaction_order checks=%u failures=%u\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
