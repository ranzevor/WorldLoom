#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <cassert>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;

namespace {

constexpr u32 kBatteryField = 1;
constexpr u32 kOnlineField = 2;
constexpr u32 kCounterField = 3;
constexpr RuleId kRepairRule = 1;
constexpr RuleId kCompositeRule = 2;
constexpr RuleId kReactionRule = 3;
constexpr RuleId kLongActionRule = 4;

std::map<u32, PropertyValue> Fields(std::int64_t battery, std::int64_t online) {
    return {
        {kBatteryField, PropertyValue(battery)},
        {kOnlineField, PropertyValue(online)}
    };
}

void TestWorldIdentityAndInitialState() {
    std::cout << "[测试 1] 世界地址、持久身份和初始状态..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 10, .branch_id = 1}, 7, 0);
    const EntityReceipt robot = runtime.CreateEntity(PersistentIdentity{100}, Fields(10, 0));
    const EntityReceipt relay = runtime.CreateEntity(PersistentIdentity{200}, {{kOnlineField, PropertyValue(std::int64_t{0})}});

    assert(robot.Succeeded());
    assert(relay.Succeeded());
    assert(robot.revision == 1);
    assert(relay.revision == 2);
    assert(runtime.HasEntity(PersistentIdentity{100}));
    assert(runtime.GetRevision() == 2);

    const auto battery = runtime.ReadField(PersistentIdentity{100}, kBatteryField);
    assert(battery.has_value());
    assert(battery->Kind() == PropertyValueKind::SIGNED_INTEGER);
    assert(std::get<i64>(battery->StorageValue()) == 10);

    std::cout << "  -> 世界/分支与两个持久对象已建立。" << std::endl;
}

void TestActionCommitAndIdempotency() {
    std::cout << "[测试 2] 规则评估、原子效果和重复请求去重..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 10, .branch_id = 1}, 7, 0);
    const EntityReceipt robot = runtime.CreateEntity(PersistentIdentity{100}, Fields(10, 0));
    const EntityReceipt relay = runtime.CreateEntity(PersistentIdentity{200}, {{kOnlineField, PropertyValue(std::int64_t{0})}});
    assert(robot.Succeeded() && relay.Succeeded());

    const auto register_result = runtime.RegisterRule(kRepairRule, [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        const auto battery = snapshot.ReadField(snapshot.request.actor, kBatteryField);
        const auto online = snapshot.ReadField(snapshot.request.target, kOnlineField);
        if (!battery.has_value() || !online.has_value() ||
            std::get<i64>(battery->StorageValue()) < 2 ||
            std::get<i64>(online->StorageValue()) != 0) {
            evaluation.state = ActionState::REJECTED;
            evaluation.reason = "维修资格或电量不足";
            return evaluation;
        }
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kBatteryField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{-2})
        });
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.target,
            .field_id = kOnlineField,
            .operation = MutationOp::SET,
            .value = PropertyValue(std::int64_t{1})
        });
        evaluation.reason = "中继维修完成";
        return evaluation;
    });
    assert(register_result == ErrorCode::SUCCESS);

    const Revision base_revision = runtime.GetRevision();
    const ActionRequest request{
        .address = runtime.GetAddress(),
        .actor = PersistentIdentity{100},
        .target = PersistentIdentity{200},
        .rule_id = kRepairRule,
        .request_id = 9001,
        .expected_revision = base_revision,
        .at_time = 2,
        .parameters = "standard"
    };
    const ActionReceipt first = runtime.SubmitAction(request);
    assert(first.Succeeded());
    assert(first.state == ActionState::COMPLETED);
    assert(first.effects_applied);
    assert(first.revision == base_revision + 1);
    assert(first.time == 2);

    const ActionReceipt duplicate = runtime.SubmitAction(request);
    assert(duplicate.Succeeded());
    assert(duplicate.action_id == first.action_id);
    assert(duplicate.revision == first.revision);
    assert(runtime.GetRevision() == first.revision);

    const auto battery = runtime.ReadField(PersistentIdentity{100}, kBatteryField);
    const auto online = runtime.ReadField(PersistentIdentity{200}, kOnlineField);
    assert(battery.has_value() && online.has_value());
    assert(std::get<i64>(battery->StorageValue()) == 8);
    assert(std::get<i64>(online->StorageValue()) == 1);

    const auto action = runtime.GetAction(first.action_id);
    assert(action.has_value());
    assert(action->request.request_id == 9001);
    const auto events = runtime.GetEventsAfter(base_revision);
    assert(events.size() == 1);
    assert(events[0].kind == WorldEventKind::ACTION_COMMITTED);
    assert(events[0].mutation_count == 2);

    std::cout << "  -> 维修效果原子采用，重复请求复用同一行动结果。" << std::endl;
}

void TestRequestKeyConflictAndImmediateContract() {
    std::cout << "[测试 3] 请求键冲突和即时行动字段边界..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 11, .branch_id = 1});
    assert(runtime.CreateEntity(
        PersistentIdentity{110},
        {{kCounterField, PropertyValue(std::int64_t{0})}}
    ).Succeeded());
    assert(runtime.RegisterRule(kRepairRule, [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kCounterField,
            .operation = MutationOp::SET,
            .value = PropertyValue(std::int64_t{1})
        });
        return evaluation;
    }) == ErrorCode::SUCCESS);
    assert(runtime.RegisterRule(kLongActionRule, [](const ActionSnapshot&) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::PREPARED;
        return evaluation;
    }) == ErrorCode::SUCCESS);

    const ActionRequest original{
        .address = runtime.GetAddress(),
        .actor = PersistentIdentity{110},
        .rule_id = kRepairRule,
        .request_id = 11001,
        .at_time = std::nullopt,
        .parameters = "original"
    };
    const ActionReceipt committed = runtime.SubmitAction(original);
    assert(committed.Succeeded());
    const Revision after_commit = runtime.GetRevision();

    ActionRequest changed = original;
    changed.parameters = "changed";
    const ActionReceipt collision = runtime.SubmitAction(changed);
    assert(collision.error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT);
    assert(runtime.GetRevision() == after_commit);

    // 同一个请求键不能在即时行动和长行动启动之间交叉复用。
    const ActionReceipt cross_kind = runtime.StartLongAction(ActionRequest{
        .address = runtime.GetAddress(),
        .actor = PersistentIdentity{110},
        .rule_id = kLongActionRule,
        .request_id = original.request_id,
        .at_time = std::nullopt
    });
    assert(cross_kind.error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT);

    ActionRequest invalid_immediate = original;
    invalid_immediate.request_id = 11002;
    invalid_immediate.action_id = 99;
    const ActionReceipt invalid_action_id = runtime.SubmitAction(invalid_immediate);
    assert(invalid_action_id.error_code == ErrorCode::ERR_WORLD_ACTION_INVALID);

    std::cout << "  -> 请求键绑定操作和请求内容；即时入口拒绝外部注入行动身份。" << std::endl;
}

void TestRejectedActionAndStaleRevision() {
    std::cout << "[测试 4] 拒绝结果、陈旧修订和时间回退..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 20, .branch_id = 4}, 3, 5);
    const EntityReceipt robot = runtime.CreateEntity(PersistentIdentity{300}, {{kBatteryField, PropertyValue(std::int64_t{1})}});
    assert(robot.Succeeded());
    assert(runtime.RegisterRule(kRepairRule, [](const ActionSnapshot&) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::REJECTED;
        evaluation.reason = "测试用规则拒绝行动";
        return evaluation;
    }) == ErrorCode::SUCCESS);

    ActionRequest rejected_request{
        .address = runtime.GetAddress(),
        .actor = PersistentIdentity{300},
        .rule_id = kRepairRule,
        .request_id = 3001,
        .expected_revision = runtime.GetRevision(),
        .at_time = 5
    };
    const Revision before_rejected = runtime.GetRevision();
    const ActionReceipt rejected = runtime.SubmitAction(rejected_request);
    assert(rejected.Succeeded());
    assert(rejected.state == ActionState::REJECTED);
    assert(!rejected.effects_applied);
    assert(rejected.revision == before_rejected + 1);
    assert(runtime.GetWorldTime() == 5);

    ActionRequest stale_request = rejected_request;
    stale_request.request_id = 3002;
    stale_request.expected_revision = before_rejected;
    const ActionReceipt stale = runtime.SubmitAction(stale_request);
    assert(stale.error_code == ErrorCode::ERR_WORLD_STALE_REVISION);

    const ErrorCode regression = runtime.AdvanceTime(4);
    assert(regression == ErrorCode::ERR_WORLD_TIME_REGRESSION);

    const auto battery = runtime.ReadField(PersistentIdentity{300}, kBatteryField);
    assert(battery.has_value());
    assert(std::get<i64>(battery->StorageValue()) == 1);

    std::cout << "  -> 拒绝行动被记录但未写入效果；陈旧修订和时间回退均被拦截。" << std::endl;
}

void TestMutationFailureIsAtomic() {
    std::cout << "[测试 5] 效果冲突时的原子回滚..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 30, .branch_id = 1});
    const EntityReceipt entity = runtime.CreateEntity(PersistentIdentity{400}, {{kBatteryField, PropertyValue(std::int64_t{4})}});
    assert(entity.Succeeded());
    assert(runtime.RegisterRule(kRepairRule, [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations = {
            StateMutation{
                .entity = snapshot.request.actor,
                .field_id = kBatteryField,
                .operation = MutationOp::ADD,
                .value = PropertyValue(std::int64_t{-1})
            },
            StateMutation{
                .entity = PersistentIdentity{9999},
                .field_id = kBatteryField,
                .operation = MutationOp::SET,
                .value = PropertyValue(std::int64_t{1})
            }
        };
        return evaluation;
    }) == ErrorCode::SUCCESS);

    const ActionReceipt receipt = runtime.SubmitAction(ActionRequest{
        .address = runtime.GetAddress(),
        .actor = PersistentIdentity{400},
        .rule_id = kRepairRule,
        .expected_revision = runtime.GetRevision(),
        .at_time = std::nullopt
    });
    assert(receipt.error_code == ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND);
    assert(runtime.GetRevision() == entity.revision);
    const auto battery = runtime.ReadField(PersistentIdentity{400}, kBatteryField);
    assert(battery.has_value());
    assert(std::get<i64>(battery->StorageValue()) == 4);

    std::cout << "  -> 第二个无效效果不会留下第一个效果的部分写入。" << std::endl;
}

void TestRuleCompositionAndConflict() {
    std::cout << "[测试 6] 同轮规则组合与冲突裁定..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 40, .branch_id = 1});
    const EntityReceipt entity = runtime.CreateEntity(
        PersistentIdentity{500},
        {{kBatteryField, PropertyValue(std::int64_t{10})}}
    );
    assert(entity.Succeeded());

    RuleDefinition compatible;
    compatible.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kBatteryField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{-1})
        });
        return evaluation;
    };
    compatible.companions.push_back([](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kBatteryField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{-2})
        });
        return evaluation;
    });
    compatible.composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
    assert(runtime.RegisterRuleSet(kCompositeRule, std::move(compatible)) == ErrorCode::SUCCESS);

    const ActionReceipt combined = runtime.SubmitAction(ActionRequest{
        .address = runtime.GetAddress(),
        .actor = PersistentIdentity{500},
        .rule_id = kCompositeRule,
        .expected_revision = runtime.GetRevision(),
        .at_time = std::nullopt
    });
    assert(combined.Succeeded());
    const auto after_combined = runtime.ReadField(PersistentIdentity{500}, kBatteryField);
    assert(after_combined.has_value());
    assert(std::get<i64>(after_combined->StorageValue()) == 7);

    WorldRuntime conflict_runtime(WorldAddress{.world_id = 41, .branch_id = 1});
    assert(conflict_runtime.CreateEntity(PersistentIdentity{501}, {{kOnlineField, PropertyValue(std::int64_t{0})}}).Succeeded());
    RuleDefinition conflict;
    conflict.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kOnlineField,
            .operation = MutationOp::SET,
            .value = PropertyValue(std::int64_t{1})
        });
        return evaluation;
    };
    conflict.companions.push_back([](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kOnlineField,
            .operation = MutationOp::SET,
            .value = PropertyValue(std::int64_t{2})
        });
        return evaluation;
    });
    conflict.composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
    assert(conflict_runtime.RegisterRuleSet(kCompositeRule, std::move(conflict)) == ErrorCode::SUCCESS);
    const Revision before_conflict = conflict_runtime.GetRevision();
    const ActionReceipt conflict_receipt = conflict_runtime.SubmitAction(ActionRequest{
        .address = conflict_runtime.GetAddress(),
        .actor = PersistentIdentity{501},
        .rule_id = kCompositeRule,
        .expected_revision = before_conflict,
        .at_time = std::nullopt
    });
    assert(conflict_receipt.error_code == ErrorCode::ERR_WORLD_RULE_CONFLICT);
    assert(conflict_runtime.GetRevision() == before_conflict);
    const auto unchanged = conflict_runtime.ReadField(PersistentIdentity{501}, kOnlineField);
    assert(unchanged.has_value());
    assert(std::get<i64>(unchanged->StorageValue()) == 0);

    std::cout << "  -> 可兼容的 ADD 效果合并，不同 SET 效果整体返回冲突。" << std::endl;
}

void TestReactionBudgetAndAtomicFailure() {
    std::cout << "[测试 7] 反应轮次、派生事件预算和原子失败..." << std::endl;

    WorldRuntime stable_runtime(WorldAddress{.world_id = 42, .branch_id = 1});
    assert(stable_runtime.CreateEntity(PersistentIdentity{600}, {{kCounterField, PropertyValue(std::int64_t{0})}}).Succeeded());
    RuleDefinition stable;
    stable.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kCounterField,
            .operation = MutationOp::SET,
            .value = PropertyValue(std::int64_t{1})
        });
        return evaluation;
    };
    stable.reactions.push_back([](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        const auto counter = snapshot.ReadField(snapshot.request.actor, kCounterField);
        if (counter.has_value() && std::get<i64>(counter->StorageValue()) < 3) {
            evaluation.mutations.push_back(StateMutation{
                .entity = snapshot.request.actor,
                .field_id = kCounterField,
                .operation = MutationOp::ADD,
                .value = PropertyValue(std::int64_t{1})
            });
        }
        return evaluation;
    });
    stable.budget = RuleBudget{.max_reaction_rounds = 4, .max_derived_events = 8};
    assert(stable_runtime.RegisterRuleSet(kReactionRule, std::move(stable)) == ErrorCode::SUCCESS);
    const ActionReceipt stable_receipt = stable_runtime.SubmitAction(ActionRequest{
        .address = stable_runtime.GetAddress(),
        .actor = PersistentIdentity{600},
        .rule_id = kReactionRule,
        .expected_revision = stable_runtime.GetRevision(),
        .at_time = std::nullopt
    });
    assert(stable_receipt.Succeeded());
    assert(stable_receipt.reaction_rounds == 2);
    assert(stable_receipt.derived_event_count == 2);
    const auto stable_counter = stable_runtime.ReadField(PersistentIdentity{600}, kCounterField);
    assert(stable_counter.has_value());
    assert(std::get<i64>(stable_counter->StorageValue()) == 3);

    WorldRuntime budget_runtime(WorldAddress{.world_id = 43, .branch_id = 1});
    assert(budget_runtime.CreateEntity(PersistentIdentity{601}, {{kCounterField, PropertyValue(std::int64_t{0})}}).Succeeded());
    RuleDefinition looping;
    looping.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kCounterField,
            .operation = MutationOp::SET,
            .value = PropertyValue(std::int64_t{1})
        });
        return evaluation;
    };
    looping.reactions.push_back([](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kCounterField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{1})
        });
        return evaluation;
    });
    looping.budget = RuleBudget{.max_reaction_rounds = 2, .max_derived_events = 8};
    assert(budget_runtime.RegisterRuleSet(kReactionRule, std::move(looping)) == ErrorCode::SUCCESS);
    const Revision before_budget = budget_runtime.GetRevision();
    const ActionReceipt budget_receipt = budget_runtime.SubmitAction(ActionRequest{
        .address = budget_runtime.GetAddress(),
        .actor = PersistentIdentity{601},
        .rule_id = kReactionRule,
        .expected_revision = before_budget,
        .at_time = std::nullopt
    });
    assert(budget_receipt.error_code == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED);
    assert(budget_runtime.GetRevision() == before_budget);
    const auto budget_counter = budget_runtime.ReadField(PersistentIdentity{601}, kCounterField);
    assert(budget_counter.has_value());
    assert(std::get<i64>(budget_counter->StorageValue()) == 0);

    std::cout << "  -> 反应达到稳定点时完整采用；超预算时不发布候选状态。" << std::endl;
}

void TestLongActionReservationLifecycle() {
    std::cout << "[测试 8] 长行动阶段、资源预约和清理..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 44, .branch_id = 1});
    assert(runtime.CreateEntity(
        PersistentIdentity{700},
        {{kBatteryField, PropertyValue(std::int64_t{10})},
         {kOnlineField, PropertyValue(std::int64_t{0})}}
    ).Succeeded());
    assert(runtime.RegisterRule(kLongActionRule, [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        switch (snapshot.request.requested_state) {
            case ActionState::PREPARED:
                evaluation.state = ActionState::PREPARED;
                evaluation.mutations.push_back(StateMutation{
                    .entity = snapshot.request.actor,
                    .field_id = kBatteryField,
                    .operation = MutationOp::ADD,
                    .value = PropertyValue(std::int64_t{-2})
                });
                evaluation.reservation_mutations.push_back(StateMutation{
                    .entity = snapshot.request.actor,
                    .field_id = kBatteryField,
                    .operation = MutationOp::ADD,
                    .value = PropertyValue(std::int64_t{-3})
                });
                evaluation.reason = "长行动已准备并预约电量";
                break;
            case ActionState::RUNNING:
                evaluation.state = ActionState::RUNNING;
                evaluation.reason = "长行动继续进行";
                break;
            case ActionState::COMPLETED:
                evaluation.state = ActionState::COMPLETED;
                evaluation.mutations.push_back(StateMutation{
                    .entity = snapshot.request.actor,
                    .field_id = kOnlineField,
                    .operation = MutationOp::SET,
                    .value = PropertyValue(std::int64_t{1})
                });
                evaluation.reason = "长行动完成并接通设备";
                break;
            default:
                evaluation.state = snapshot.request.requested_state;
                break;
        }
        return evaluation;
    }) == ErrorCode::SUCCESS);

    const ActionRequest start_request{
        .address = runtime.GetAddress(),
        .actor = PersistentIdentity{700},
        .rule_id = kLongActionRule,
        .request_id = 7001,
        .expected_revision = runtime.GetRevision(),
        .at_time = std::nullopt
    };
    const ActionReceipt started = runtime.StartLongAction(start_request);
    assert(started.Succeeded());
    assert(started.state == ActionState::PREPARED);
    assert(runtime.GetActiveLongAction(started.action_id).has_value());
    const auto after_start = runtime.ReadField(PersistentIdentity{700}, kBatteryField);
    assert(after_start.has_value());
    assert(std::get<i64>(after_start->StorageValue()) == 5);

    const ActionReceipt duplicate_start = runtime.StartLongAction(start_request);
    assert(duplicate_start.action_id == started.action_id);
    assert(duplicate_start.revision == started.revision);
    assert(runtime.GetRevision() == started.revision);

    const ActionReceipt running = runtime.AdvanceLongAction(
        started.action_id,
        ActionState::RUNNING,
        WorldTime{1},
        7002
    );
    assert(running.Succeeded());
    assert(running.state == ActionState::RUNNING);
    assert(runtime.GetActiveLongAction(started.action_id)->state == ActionState::RUNNING);

    const ActionReceipt duplicate_running = runtime.AdvanceLongAction(
        started.action_id,
        ActionState::RUNNING,
        WorldTime{1},
        7002
    );
    assert(duplicate_running.revision == running.revision);
    assert(runtime.GetRevision() == running.revision);

    const ActionReceipt conflicting_running = runtime.AdvanceLongAction(
        started.action_id,
        ActionState::WAITING,
        WorldTime{1},
        7002
    );
    assert(conflicting_running.error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT);
    assert(runtime.GetRevision() == running.revision);

    const ActionReceipt completed = runtime.AdvanceLongAction(
        started.action_id,
        ActionState::COMPLETED,
        WorldTime{2},
        7003
    );
    assert(completed.Succeeded());
    assert(completed.state == ActionState::COMPLETED);
    assert(!runtime.GetActiveLongAction(started.action_id).has_value());
    const auto completed_battery = runtime.ReadField(PersistentIdentity{700}, kBatteryField);
    const auto completed_online = runtime.ReadField(PersistentIdentity{700}, kOnlineField);
    assert(completed_battery.has_value() && completed_online.has_value());
    assert(std::get<i64>(completed_battery->StorageValue()) == 5);
    assert(std::get<i64>(completed_online->StorageValue()) == 1);
    const auto completed_action = runtime.GetAction(started.action_id);
    assert(completed_action.has_value());
    assert(completed_action->phases.size() == 3);
    assert(completed_action->phases[0].state == ActionState::PREPARED);
    assert(completed_action->phases[1].state == ActionState::RUNNING);
    assert(completed_action->phases[2].state == ActionState::COMPLETED);

    WorldRuntime cancelled_runtime(WorldAddress{.world_id = 45, .branch_id = 1});
    assert(cancelled_runtime.CreateEntity(PersistentIdentity{701}, {{kBatteryField, PropertyValue(std::int64_t{10})}}).Succeeded());
    assert(cancelled_runtime.RegisterRule(kLongActionRule, [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        if (snapshot.request.requested_state == ActionState::PREPARED) {
            evaluation.state = ActionState::PREPARED;
            evaluation.reservation_mutations.push_back(StateMutation{
                .entity = snapshot.request.actor,
                .field_id = kBatteryField,
                .operation = MutationOp::ADD,
                .value = PropertyValue(std::int64_t{-3})
            });
        } else {
            evaluation.state = snapshot.request.requested_state;
        }
        return evaluation;
    }) == ErrorCode::SUCCESS);
    const ActionReceipt cancelled_start = cancelled_runtime.StartLongAction(ActionRequest{
        .address = cancelled_runtime.GetAddress(),
        .actor = PersistentIdentity{701},
        .rule_id = kLongActionRule,
        .at_time = std::nullopt
    });
    assert(cancelled_start.Succeeded());
    const ActionReceipt cancelled = cancelled_runtime.AdvanceLongAction(
        cancelled_start.action_id,
        ActionState::CANCELLED,
        WorldTime{1}
    );
    assert(cancelled.Succeeded());
    const auto after_cancel = cancelled_runtime.ReadField(PersistentIdentity{701}, kBatteryField);
    assert(after_cancel.has_value());
    assert(std::get<i64>(after_cancel->StorageValue()) == 10);

    WorldRuntime invalid_runtime(WorldAddress{.world_id = 46, .branch_id = 1});
    assert(invalid_runtime.CreateEntity(PersistentIdentity{702}, {{kBatteryField, PropertyValue(std::int64_t{10})}}).Succeeded());
    assert(invalid_runtime.RegisterRule(kLongActionRule, [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::PREPARED;
        evaluation.reservation_mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kBatteryField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{1})
        });
        return evaluation;
    }) == ErrorCode::SUCCESS);
    const Revision before_invalid = invalid_runtime.GetRevision();
    const ActionReceipt invalid_reservation = invalid_runtime.StartLongAction(ActionRequest{
        .address = invalid_runtime.GetAddress(),
        .actor = PersistentIdentity{702},
        .rule_id = kLongActionRule,
        .at_time = std::nullopt
    });
    assert(invalid_reservation.error_code == ErrorCode::ERR_WORLD_RESERVATION_CONFLICT);
    assert(invalid_runtime.GetRevision() == before_invalid);
    const auto invalid_battery = invalid_runtime.ReadField(PersistentIdentity{702}, kBatteryField);
    assert(invalid_battery.has_value());
    assert(std::get<i64>(invalid_battery->StorageValue()) == 10);

    std::cout << "  -> 完成会消费预约，中断/取消会释放未使用预约，重复阶段请求不重复推进修订。" << std::endl;
}

void TestCheckpointRoundTripAndValidation() {
    std::cout << "[测试 9] 检查点导出、恢复和重复恢复边界..." << std::endl;

    const WorldAddress address{.world_id = 47, .branch_id = 2};
    auto register_long_rule = [](WorldRuntime& runtime) {
        return runtime.RegisterRule(kLongActionRule, [](const ActionSnapshot& snapshot) {
            ActionEvaluation evaluation;
            switch (snapshot.request.requested_state) {
                case ActionState::PREPARED:
                    evaluation.state = ActionState::PREPARED;
                    evaluation.reservation_mutations.push_back(StateMutation{
                        .entity = snapshot.request.actor,
                        .field_id = kBatteryField,
                        .operation = MutationOp::ADD,
                        .value = PropertyValue(std::int64_t{-3})
                    });
                    break;
                case ActionState::RUNNING:
                    evaluation.state = ActionState::RUNNING;
                    break;
                case ActionState::COMPLETED:
                    evaluation.state = ActionState::COMPLETED;
                    evaluation.mutations.push_back(StateMutation{
                        .entity = snapshot.request.actor,
                        .field_id = kOnlineField,
                        .operation = MutationOp::SET,
                        .value = PropertyValue(std::int64_t{1})
                    });
                    break;
                default:
                    evaluation.state = snapshot.request.requested_state;
                    break;
            }
            return evaluation;
        });
    };

    WorldRuntime source(address, 9, 0);
    assert(source.CreateEntity(
        PersistentIdentity{900},
        {{kBatteryField, PropertyValue(std::int64_t{10})},
         {kOnlineField, PropertyValue(std::int64_t{0})}}
    ).Succeeded());
    assert(register_long_rule(source) == ErrorCode::SUCCESS);
    const ActionReceipt started = source.StartLongAction(ActionRequest{
        .address = address,
        .actor = PersistentIdentity{900},
        .rule_id = kLongActionRule,
        .request_id = 9001,
        .at_time = std::nullopt
    });
    assert(started.Succeeded());
    const ActionReceipt running = source.AdvanceLongAction(
        started.action_id,
        ActionState::RUNNING,
        WorldTime{4},
        9002
    );
    assert(running.Succeeded());
    const WorldCheckpoint checkpoint = source.ExportCheckpoint();
    assert(checkpoint.schema_version == kWorldCheckpointSchemaVersion);
    assert(checkpoint.definition_version == source.GetDefinitionVersion());
    assert(checkpoint.time_domain_version == source.GetTimeDomainVersion());
    assert(checkpoint.revision == source.GetRevision());
    assert(checkpoint.time == source.GetWorldTime());
    assert(checkpoint.active_actions.size() == 1);
    assert(checkpoint.actions.at(started.action_id).phases.size() == 2);
    assert(checkpoint.events.size() == 3);

    std::stringstream persisted_stream;
    std::vector<u8> encoded;
    const CheckpointPersistReceipt persisted = WorldPersistenceStore::SaveToStream(
        source,
        persisted_stream,
        &encoded
    );
    assert(persisted.Succeeded());
    assert(persisted.encoded && persisted.persisted);
    assert(persisted.revision == checkpoint.revision);
    assert(persisted.bytes == encoded.size());
    assert(static_cast<std::size_t>(persisted_stream.str().size()) == encoded.size());

    const CheckpointPersistReceipt write_failed = WorldPersistenceStore::Save(
        source,
        [](std::span<const u8>) {
            return ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED;
        }
    );
    assert(write_failed.encoded);
    assert(!write_failed.persisted);
    assert(write_failed.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);

    WorldRuntime restored(address, 9, 100);
    assert(register_long_rule(restored) == ErrorCode::SUCCESS);
    assert(WorldPersistenceStore::Restore(
        restored,
        std::span<const u8>(encoded.data(), encoded.size())
    ) == ErrorCode::SUCCESS);
    assert(restored.GetRevision() == source.GetRevision());
    assert(restored.GetWorldTime() == source.GetWorldTime());
    const auto restored_battery = restored.ReadField(PersistentIdentity{900}, kBatteryField);
    assert(restored_battery.has_value());
    assert(std::get<i64>(restored_battery->StorageValue()) == 7);
    const auto restored_active = restored.GetActiveLongAction(started.action_id);
    assert(restored_active.has_value());
    assert(restored_active->state == ActionState::RUNNING);

    const Revision restored_revision = restored.GetRevision();
    const ActionReceipt duplicate_running = restored.AdvanceLongAction(
        started.action_id,
        ActionState::RUNNING,
        WorldTime{4},
        9002
    );
    assert(duplicate_running.Succeeded());
    assert(duplicate_running.revision == running.revision);
    assert(restored.GetRevision() == restored_revision);

    assert(WorldPersistenceStore::Restore(
        restored,
        std::span<const u8>(encoded.data(), encoded.size())
    ) == ErrorCode::SUCCESS);
    assert(restored.GetRevision() == restored_revision);
    assert(restored.GetActiveLongAction(started.action_id)->state == ActionState::RUNNING);

    WorldCheckpoint decoded_checkpoint;
    assert(WorldCheckpointCodec::Decode(
        std::span<const u8>(encoded.data(), encoded.size()),
        &decoded_checkpoint
    ) == ErrorCode::SUCCESS);
    assert(decoded_checkpoint.definition_version == source.GetDefinitionVersion());
    assert(decoded_checkpoint.time_domain_version == source.GetTimeDomainVersion());

    WorldRuntime custom_version_source(address, 9, 0, 17, 23);
    const WorldCheckpoint custom_version_checkpoint = custom_version_source.ExportCheckpoint();
    std::vector<u8> custom_version_encoded;
    assert(WorldCheckpointCodec::Encode(
        custom_version_checkpoint,
        &custom_version_encoded
    ) == ErrorCode::SUCCESS);
    WorldCheckpoint custom_version_decoded;
    assert(WorldCheckpointCodec::Decode(
        std::span<const u8>(custom_version_encoded.data(), custom_version_encoded.size()),
        &custom_version_decoded
    ) == ErrorCode::SUCCESS);
    assert(custom_version_decoded.definition_version == 17);
    assert(custom_version_decoded.time_domain_version == 23);
    WorldRuntime custom_version_target(address, 9, 0, 17, 23);
    assert(custom_version_target.RestoreCheckpoint(custom_version_decoded) ==
           ErrorCode::SUCCESS);
    WorldRuntime mismatched_custom_target(address, 9, 0, 17, 24);
    assert(mismatched_custom_target.RestoreCheckpoint(custom_version_decoded) ==
           ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);

    WorldCheckpoint wrong_definition_version = checkpoint;
    wrong_definition_version.definition_version += 1;
    const Revision before_wrong_definition = restored.GetRevision();
    assert(restored.RestoreCheckpoint(wrong_definition_version) ==
           ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    assert(restored.GetRevision() == before_wrong_definition);

    WorldCheckpoint wrong_time_domain_version = checkpoint;
    wrong_time_domain_version.time_domain_version += 1;
    assert(restored.RestoreCheckpoint(wrong_time_domain_version) ==
           ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    assert(restored.GetRevision() == before_wrong_definition);

    WorldRuntime stream_restored(address, 9, 0);
    assert(register_long_rule(stream_restored) == ErrorCode::SUCCESS);
    persisted_stream.seekg(0);
    assert(WorldPersistenceStore::RestoreFromStream(stream_restored, persisted_stream) ==
           ErrorCode::SUCCESS);
    assert(stream_restored.GetRevision() == checkpoint.revision);

    const std::string checkpoint_file = "worldloom_world_runtime_checkpoint.bin";
    std::remove(checkpoint_file.c_str());
    std::vector<u8> file_encoded;
    const CheckpointPersistReceipt file_saved = WorldPersistenceStore::SaveToFile(
        source,
        checkpoint_file,
        &file_encoded
    );
    assert(file_saved.Succeeded());
    WorldRuntime file_restored(address, 9, 0);
    assert(register_long_rule(file_restored) == ErrorCode::SUCCESS);
    assert(WorldPersistenceStore::RestoreFromFile(file_restored, checkpoint_file) ==
           ErrorCode::SUCCESS);
    assert(file_restored.GetRevision() == checkpoint.revision);
    assert(!std::filesystem::exists(checkpoint_file + ".tmp"));

    const EntityReceipt replacement_entity = source.CreateEntity(
        PersistentIdentity{901},
        {{kBatteryField, PropertyValue(std::int64_t{4})}}
    );
    assert(replacement_entity.Succeeded());
    const CheckpointPersistReceipt replaced = WorldPersistenceStore::SaveToFile(
        source,
        checkpoint_file
    );
    assert(replaced.Succeeded());
    assert(replaced.revision == source.GetRevision());
    assert(!std::filesystem::exists(checkpoint_file + ".tmp"));
    WorldRuntime replaced_file_restored(address, 9, 0);
    assert(register_long_rule(replaced_file_restored) == ErrorCode::SUCCESS);
    assert(WorldPersistenceStore::RestoreFromFile(
        replaced_file_restored,
        checkpoint_file
    ) == ErrorCode::SUCCESS);
    assert(replaced_file_restored.GetRevision() == source.GetRevision());
    assert(replaced_file_restored.HasEntity(PersistentIdentity{901}));

    const EntityReceipt replacement_failure_entity = source.CreateEntity(
        PersistentIdentity{903},
        {{kBatteryField, PropertyValue(std::int64_t{6})}}
    );
    assert(replacement_failure_entity.Succeeded());
    const Revision revision_before_failed_replace = replaced.revision;
    const CheckpointPersistReceipt replacement_failed = WorldPersistenceStore::SaveToFile(
        source,
        checkpoint_file,
        nullptr,
        [](const std::string&, const std::string&) {
            return false;
        }
    );
    assert(replacement_failed.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
    assert(replacement_failed.encoded);
    assert(!replacement_failed.persisted);
    assert(!std::filesystem::exists(checkpoint_file + ".tmp"));
    WorldRuntime preserved_file_restored(address, 9, 0);
    assert(register_long_rule(preserved_file_restored) == ErrorCode::SUCCESS);
    assert(WorldPersistenceStore::RestoreFromFile(
        preserved_file_restored,
        checkpoint_file
    ) == ErrorCode::SUCCESS);
    assert(preserved_file_restored.GetRevision() == revision_before_failed_replace);
    assert(preserved_file_restored.HasEntity(PersistentIdentity{901}));
    assert(!preserved_file_restored.HasEntity(PersistentIdentity{903}));

    const CheckpointPersistReceipt replacement_exception = WorldPersistenceStore::SaveToFile(
        source,
        checkpoint_file,
        nullptr,
        [](const std::string&, const std::string&) -> bool {
            throw std::runtime_error("模拟替换异常");
        }
    );
    assert(replacement_exception.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
    assert(replacement_exception.encoded);
    assert(!replacement_exception.persisted);
    assert(!std::filesystem::exists(checkpoint_file + ".tmp"));

    const WorldAddress preview_branch_address{.world_id = 47, .branch_id = 3};
    WorldCheckpoint preview_branch_checkpoint;
    assert(source.ExportCheckpointForBranch(
        preview_branch_address,
        &preview_branch_checkpoint
    ) == ErrorCode::SUCCESS);
    assert(preview_branch_checkpoint.address == preview_branch_address);
    assert(preview_branch_checkpoint.actions.at(started.action_id).request.address ==
           preview_branch_address);
    assert(preview_branch_checkpoint.active_actions.at(started.action_id).request.address ==
           preview_branch_address);
    for (const WorldEvent& event : preview_branch_checkpoint.events) {
        assert(event.address == preview_branch_address);
    }
    WorldRuntime preview_branch(preview_branch_address, 9, 0);
    assert(register_long_rule(preview_branch) == ErrorCode::SUCCESS);
    assert(preview_branch.RestoreCheckpoint(preview_branch_checkpoint) ==
           ErrorCode::SUCCESS);
    const Revision source_revision_before_branch_change = source.GetRevision();
    assert(preview_branch.CreateEntity(
        PersistentIdentity{902},
        {{kBatteryField, PropertyValue(std::int64_t{2})}}
    ).Succeeded());
    assert(preview_branch.HasEntity(PersistentIdentity{902}));
    assert(!source.HasEntity(PersistentIdentity{902}));
    assert(source.GetRevision() == source_revision_before_branch_change);

    WorldCheckpoint invalid_branch_checkpoint;
    assert(source.ExportCheckpointForBranch(
        WorldAddress{.world_id = 49, .branch_id = 2},
        &invalid_branch_checkpoint
    ) == ErrorCode::ERR_WORLD_INVALID_ID);
    std::remove(checkpoint_file.c_str());

    const CheckpointPersistReceipt unwritable = WorldPersistenceStore::SaveToFile(
        source,
        "missing_directory_for_worldloom_checkpoint/worldloom_world_runtime_checkpoint.bin",
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(unwritable.error_code == ErrorCode::ERR_WORLD_CHECKPOINT_WRITE_FAILED);
    assert(!unwritable.persisted);

    const std::string journal_file = "worldloom_world_runtime.journal.bin";
    std::remove(journal_file.c_str());
    const CheckpointPersistReceipt journal_file_first = WorldEventJournal::SaveToFile(
        source,
        journal_file
    );
    assert(journal_file_first.Succeeded());

    std::vector<u8> journal;
    const CheckpointPersistReceipt journal_first = WorldEventJournal::Save(source, &journal);
    assert(journal_first.Succeeded());
    const ActionReceipt completed = source.AdvanceLongAction(
        started.action_id,
        ActionState::COMPLETED,
        WorldTime{5},
        9003
    );
    assert(completed.Succeeded());
    const CheckpointPersistReceipt journal_file_second = WorldEventJournal::SaveToFile(
        source,
        journal_file
    );
    assert(journal_file_second.Succeeded());
    const CheckpointPersistReceipt journal_second = WorldEventJournal::Save(source, &journal);
    assert(journal_second.Succeeded());

    WorldRuntime replayed(address, 9, 0);
    assert(register_long_rule(replayed) == ErrorCode::SUCCESS);
    bool truncated_tail = false;
    assert(WorldEventJournal::ReplayLatest(
        replayed,
        std::span<const u8>(journal.data(), journal.size()),
        &truncated_tail
    ) == ErrorCode::SUCCESS);
    assert(!truncated_tail);
    assert(replayed.GetRevision() == source.GetRevision());
    const auto replayed_online = replayed.ReadField(PersistentIdentity{900}, kOnlineField);
    assert(replayed_online.has_value());
    assert(std::get<i64>(replayed_online->StorageValue()) == 1);

    std::vector<u8> journal_with_tail = journal;
    journal_with_tail.push_back(0xA5u);
    WorldRuntime replayed_with_tail(address, 9, 0);
    assert(register_long_rule(replayed_with_tail) == ErrorCode::SUCCESS);
    truncated_tail = false;
    assert(WorldEventJournal::ReplayLatest(
        replayed_with_tail,
        std::span<const u8>(journal_with_tail.data(), journal_with_tail.size()),
        &truncated_tail
    ) == ErrorCode::SUCCESS);
    assert(truncated_tail);
    assert(replayed_with_tail.GetRevision() == source.GetRevision());

    std::vector<u8> corrupted_journal = journal;
    corrupted_journal.back() ^= 0x01u;
    WorldRuntime corrupted_target(address, 9, 0);
    assert(register_long_rule(corrupted_target) == ErrorCode::SUCCESS);
    assert(WorldEventJournal::ReplayLatest(
        corrupted_target,
        std::span<const u8>(corrupted_journal.data(), corrupted_journal.size())
    ) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID);
    assert(corrupted_target.GetRevision() == 0);

    std::vector<u8> reversed_journal = journal;
    const auto original_journal = reversed_journal;
    assert(checkpoint.revision < source.GetRevision());
    assert(WorldEventJournal::Append(
        checkpoint.revision,
        std::span<const u8>(encoded.data(), encoded.size()),
        &reversed_journal
    ) == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID);
    assert(reversed_journal == original_journal);

    std::vector<u8> earlier_frame;
    assert(WorldEventJournal::Append(
        checkpoint.revision,
        std::span<const u8>(encoded.data(), encoded.size()),
        &earlier_frame
    ) == ErrorCode::SUCCESS);
    reversed_journal.insert(reversed_journal.end(), earlier_frame.begin(), earlier_frame.end());
    const WorldJournalReadResult reversed_result = WorldEventJournal::ReadLatest(
        std::span<const u8>(reversed_journal.data(), reversed_journal.size())
    );
    assert(reversed_result.error_code == ErrorCode::ERR_WORLD_EVENT_LOG_INVALID);
    assert(reversed_result.payload.empty() && reversed_result.revision == 0 && !reversed_result.truncated_tail);
    assert(journal == original_journal);

    const std::string journal_bytes(
        reinterpret_cast<const char*>(journal.data()),
        journal.size()
    );
    std::stringstream journal_stream(journal_bytes);
    WorldRuntime stream_replayed(address, 9, 0);
    assert(register_long_rule(stream_replayed) == ErrorCode::SUCCESS);
    assert(WorldEventJournal::ReplayLatestFromStream(stream_replayed, journal_stream) ==
           ErrorCode::SUCCESS);
    assert(stream_replayed.GetRevision() == source.GetRevision());

    WorldRuntime file_replayed(address, 9, 0);
    assert(register_long_rule(file_replayed) == ErrorCode::SUCCESS);
    truncated_tail = false;
    assert(WorldEventJournal::ReplayLatestFromFile(
        file_replayed,
        journal_file,
        &truncated_tail
    ) == ErrorCode::SUCCESS);
    assert(!truncated_tail);
    assert(file_replayed.GetRevision() == source.GetRevision());
    std::remove(journal_file.c_str());

    WorldRuntime empty_log_target(address, 9, 0);
    assert(register_long_rule(empty_log_target) == ErrorCode::SUCCESS);
    assert(WorldEventJournal::ReplayLatest(
        empty_log_target,
        std::span<const u8>()
    ) == ErrorCode::ERR_WORLD_EVENT_LOG_TRUNCATED);
    assert(empty_log_target.GetRevision() == 0);

    WorldCheckpoint bad_version = checkpoint;
    bad_version.schema_version = kWorldCheckpointSchemaVersion + 1;
    assert(restored.RestoreCheckpoint(bad_version) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    assert(restored.GetRevision() == restored_revision);

    WorldCheckpoint bad_event = checkpoint;
    bad_event.events.front().address.branch_id = 999;
    std::string restore_error;
    assert(restored.RestoreCheckpoint(bad_event, &restore_error) ==
           ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    assert(!restore_error.empty());
    assert(restored.GetRevision() == restored_revision);

    std::vector<u8> corrupted = encoded;
    corrupted.back() ^= 0x01u;
    assert(WorldPersistenceStore::Restore(
        restored,
        std::span<const u8>(corrupted.data(), corrupted.size())
    ) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    assert(restored.GetRevision() == restored_revision);

    std::vector<u8> truncated = encoded;
    truncated.pop_back();
    assert(WorldPersistenceStore::Restore(
        restored,
        std::span<const u8>(truncated.data(), truncated.size())
    ) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    assert(restored.GetRevision() == restored_revision);

    WorldRuntime wrong_target(WorldAddress{.world_id = 48, .branch_id = 2}, 9, 0);
    assert(wrong_target.RestoreCheckpoint(checkpoint) == ErrorCode::ERR_WORLD_INVALID_ID);

    std::cout << "  -> 活动阶段、预约、事件序列、检查点日志和幂等回执可恢复；损坏或版本/地址错误不会改动目标状态。" << std::endl;
}

void TestExplicitCheckpointMigration() {
    std::cout << "[测试 10] 显式检查点迁移和失败不污染目标..." << std::endl;

    const WorldAddress address{.world_id = 50, .branch_id = 1};
    WorldRuntime source(address, 4, 2, 7, 11);
    assert(source.CreateEntity(
               PersistentIdentity{500},
               {{kCounterField, PropertyValue(std::int64_t{4})}}
           ).Succeeded());
    const WorldCheckpoint old_checkpoint = source.ExportCheckpoint();

    WorldRuntime target(address, 4, 0, 8, 12);
    assert(target.RestoreCheckpoint(old_checkpoint) ==
           ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
    const Revision empty_target_revision = target.GetRevision();
    WorldCheckpointMigration empty_migration;
    std::string error;
    assert(target.RestoreCheckpointWithMigration(
               old_checkpoint,
               empty_migration,
               &error
           ) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    assert(target.GetRevision() == empty_target_revision);

    bool migration_called = false;
    const WorldCheckpointMigration migration =
        [&migration_called](
            const WorldCheckpoint& input,
            WorldCheckpoint* output,
            std::string*
        ) {
            migration_called = true;
            if (output == nullptr) return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
            *output = input;
            output->definition_version = 8;
            output->time_domain_version = 12;
            auto entity_it = output->entities.find(PersistentIdentity{500});
            if (entity_it == output->entities.end()) {
                return ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND;
            }
            entity_it->second.fields[kCounterField] = PropertyValue(std::int64_t{5});
            return ErrorCode::SUCCESS;
        };
    assert(target.RestoreCheckpointWithMigration(old_checkpoint, migration, &error) ==
           ErrorCode::SUCCESS);
    assert(migration_called);
    const auto migrated_value = target.ReadField(PersistentIdentity{500}, kCounterField);
    const auto source_value = source.ReadField(PersistentIdentity{500}, kCounterField);
    assert(migrated_value.has_value() && source_value.has_value());
    assert(std::get<i64>(migrated_value->StorageValue()) == 5);
    assert(std::get<i64>(source_value->StorageValue()) == 4);
    assert(target.GetRevision() == old_checkpoint.revision);

    const Revision migrated_revision = target.GetRevision();
    const WorldCheckpointMigration failed_migration =
        [](const WorldCheckpoint&, WorldCheckpoint*, std::string* message) {
            if (message != nullptr) *message = "迁移策略拒绝该旧定义";
            return ErrorCode::ERR_WORLD_DEFINITION_INVALID;
        };
    assert(target.RestoreCheckpointWithMigration(
               old_checkpoint,
               failed_migration,
               &error
           ) == ErrorCode::ERR_WORLD_DEFINITION_INVALID);
    assert(target.GetRevision() == migrated_revision);
    assert(std::get<i64>(target.ReadField(
               PersistentIdentity{500},
               kCounterField
           )->StorageValue()) == 5);

    const WorldCheckpointMigration malformed_migration =
        [](const WorldCheckpoint& input, WorldCheckpoint* output, std::string*) {
            *output = input;
            output->definition_version = 8;
            output->time_domain_version = 12;
            output->address.world_id = 999;
            return ErrorCode::SUCCESS;
        };
    assert(target.RestoreCheckpointWithMigration(
               old_checkpoint,
               malformed_migration,
               &error
           ) == ErrorCode::ERR_WORLD_INVALID_ID);
    assert(target.GetRevision() == migrated_revision);
    std::cout << "  -> 只有显式迁移回调才能跨定义/时间域版本恢复；迁移拒绝或输出非法时目标保持不变。" << std::endl;
}

} // namespace

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom DS3 世界运行时基础契约测试" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestWorldIdentityAndInitialState();
    TestActionCommitAndIdempotency();
    TestRequestKeyConflictAndImmediateContract();
    TestRejectedActionAndStaleRevision();
    TestMutationFailureIsAtomic();
    TestRuleCompositionAndConflict();
    TestReactionBudgetAndAtomicFailure();
    TestLongActionReservationLifecycle();
    TestCheckpointRoundTripAndValidation();
    TestExplicitCheckpointMigration();

    std::cout << "=================================================" << std::endl;
    std::cout << "  DS3 世界运行时基础契约测试通过" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
