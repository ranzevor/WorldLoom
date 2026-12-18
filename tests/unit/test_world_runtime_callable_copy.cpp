#include <worldloom/kernel/world_runtime.hpp>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <utility>
#include <variant>

namespace {
using namespace worldloom::kernel;

struct CopyControl {
    WorldRuntime* owner = nullptr;
    std::unique_ptr<WorldCheckpoint> checkpoint;
    bool armed = false;
    bool restored = false;
};

struct RestoringEvaluator {
    std::shared_ptr<CopyControl> control;
    explicit RestoringEvaluator(const std::shared_ptr<CopyControl>& value) : control(value) {}
    RestoringEvaluator(const RestoringEvaluator& other) : control(other.control) {
        if (!control->armed) return;
        control->armed = false;
        std::puts("callable-copy: restore-enter");
        std::fflush(stdout);
        control->restored = control->owner->RestoreCheckpoint(*control->checkpoint) == ErrorCode::SUCCESS;
        std::puts("callable-copy: restore-return");
        std::fflush(stdout);
    }
    ActionEvaluation operator()(const ActionSnapshot& view) const {
        ActionEvaluation result;
        result.state = view.request.action_id ? view.request.requested_state :
            (view.request.requested_state == ActionState::PROPOSED ? ActionState::COMPLETED : ActionState::RUNNING);
        result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{1})}};
        return result;
    }
};

void Check(bool value, const char* reason) {
    if (value) return;
    std::fprintf(stderr, "FAIL %s\n", reason);
    std::exit(2);
}

void Run(std::string_view mode) {
    RelationOptions options;
    options.limits.source = {"copy-budget", 1, 501};
    WorldRuntime owner({1050, 1}, 7, 0, 2, 3, options);
    Check(owner.CreateEntity({1}, {{1, PropertyValue(i64{10})}}).error_code == ErrorCode::SUCCESS,
        "创建非空来源");
    auto control = std::make_shared<CopyControl>();
    control->owner = &owner;
    RuleDefinition definition;
    definition.source = {"copy-rule", 1, 502};
    definition.evaluator = RestoringEvaluator(control);
    Check(owner.RegisterRuleSet(1, definition) == ErrorCode::SUCCESS, "安装真实评估器");
    ActionRequest request;
    request.address = owner.GetAddress(); request.actor = {1}; request.rule_id = 1; request.request_id = 100;
    ActionId active = 0;
    if (mode == "advance") {
        const auto started = owner.StartLongAction(request);
        Check(started.Succeeded(), "启动真实活动");
        active = started.action_id;
    }
    const auto before = owner.CaptureAdoptionBoundary();
    control->checkpoint = std::make_unique<WorldCheckpoint>(before.checkpoint);
    control->armed = true;
    const auto result = mode == "submit" ? owner.SubmitAction(request) :
        mode == "start" ? owner.StartLongAction(request) :
        owner.AdvanceLongAction(active, ActionState::WAITING, 1, 101);
    Check(control->restored, "宿主复制构造中正式恢复返回");
    Check(result.error_code == ErrorCode::ERR_WORLD_STALE_REVISION, "复制期间恢复使请求边界陈旧");
    Check(owner.ExportCheckpoint() == before.checkpoint, "陈旧请求保留恢复后的完整状态");
    Check(!owner.MatchesAdoptionBoundary(before), "同状态恢复仍更新绑定代数");
    std::printf("callable-copy: %.*s passed\n", static_cast<int>(mode.size()), mode.data());
}

void RunBinding(std::string_view mode) {
    RelationOptions options;
    options.limits.source = {"binding-copy-budget", 1, 601};
    WorldRuntime owner({1051, 1}, 7, 0, 2, 3, options);
    Check(owner.CreateEntity({1}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(i64{20})}}).Succeeded(),
        "创建非空绑定来源");
    auto control = std::make_shared<CopyControl>();
    control->owner = &owner;
    RuleDefinition definition;
    definition.source = {"binding-copy-rule", 1, 602};
    definition.evaluator = RestoringEvaluator(control);
    Check(owner.RegisterRuleSet(1, definition) == ErrorCode::SUCCESS, "安装原实际绑定");
    const auto before = owner.CaptureAdoptionBoundary();
    control->checkpoint = std::make_unique<WorldCheckpoint>(before.checkpoint);
    RuleEvaluator added = [](const ActionSnapshot& view) {
        ActionEvaluation effect;
        effect.state = ActionState::COMPLETED;
        const auto& fields = view.entities.at(view.request.actor).fields;
        if (fields.at(2) == PropertyValue(i64{20}))
            effect.mutations = {{view.request.actor, 2, MutationOp::ADD, PropertyValue(i64{9})}};
        return effect;
    };
    control->armed = true;
    const auto code = mode == "register" ? owner.RegisterRuleSet(2, definition) :
        mode == "companion" ? owner.AddRuleCompanion(1, added) : owner.AddRuleReaction(1, added);
    Check(control->restored, "绑定复制中正式恢复返回");
    Check(code == ErrorCode::ERR_WORLD_STALE_REVISION, "复制中的恢复使原绑定边界陈旧");
    const auto after = owner.CaptureAdoptionBoundary();
    Check(after.checkpoint == before.checkpoint && after.owner == before.owner &&
        after.binding_generation == before.binding_generation + 1,
        "绑定拒绝保留恢复后完整状态及新代数");
    Check(!owner.HasRule(2), "陈旧注册不留下新默认");
    ActionRequest request;
    request.address = owner.GetAddress(); request.actor = {1}; request.rule_id = 1; request.request_id = 200;
    const auto receipt = owner.SubmitAction(request);
    Check(receipt.Succeeded() && receipt.rule_source == definition.source &&
        owner.ReadField({1}, 1) == PropertyValue(i64{11}) && owner.ReadField({1}, 2) == PropertyValue(i64{20}),
        "陈旧追加不改变原实际主规则及伴随反应效果");
    std::printf("binding-callable-copy: %.*s passed\n", static_cast<int>(mode.size()), mode.data());
}
struct RetirementControl {
    WorldRuntime* owner = nullptr;
    std::unique_ptr<WorldCheckpoint> checkpoint;
    const char* mode = nullptr;
    std::size_t live_targets = 0;
    std::size_t restore_calls = 0;
    bool armed = false;
    bool restored = false;
    bool restore_threw = false;
};

struct RetiringEvaluator {
    std::shared_ptr<RetirementControl> control;
    explicit RetiringEvaluator(const std::shared_ptr<RetirementControl>& value) : control(value) {
        ++control->live_targets;
    }
    RetiringEvaluator(const RetiringEvaluator& other) : control(other.control) {
        ++control->live_targets;
    }
    ~RetiringEvaluator() noexcept {
        --control->live_targets;
        if (!control->armed) return;
        control->armed = false;
        ++control->restore_calls;
        std::printf("callable-retirement: %s restore-enter\n", control->mode);
        std::fflush(stdout);
        try {
            control->restored = control->owner->RestoreCheckpoint(*control->checkpoint) == ErrorCode::SUCCESS;
        } catch (...) {
            control->restore_threw = true;
        }
        std::printf("callable-retirement: %s restore-return success=%d threw=%d\n", control->mode,
            control->restored ? 1 : 0, control->restore_threw ? 1 : 0);
        std::fflush(stdout);
    }
    ActionEvaluation operator()(const ActionSnapshot& view) const {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{1})}};
        return result;
    }
};

i64 ReadRetirementField(const WorldCheckpoint& state, u32 id) {
    return std::get<i64>(state.entities.at(PersistentIdentity{1}).fields.at(id).StorageValue());
}

void RunRetirement(std::string_view mode) {
    RelationOptions options;
    options.limits.source = {"retirement-budget", 1, 701};
    WorldRuntime owner({1051, 1}, 7, 0, 2, 3, options);
    Check(owner.CreateEntity({1}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(i64{100})},
        {3, PropertyValue(i64{0})}}).Succeeded(), "创建非空正式字段");
    auto control = std::make_shared<RetirementControl>();
    control->owner = &owner;
    control->mode = mode == "register" ? "register" : mode == "companion" ? "companion" : "reaction";
    {
        RuleDefinition original;
        original.source = {"retirement-rule", 1, 702};
        original.evaluator = RetiringEvaluator(control);
        Check(owner.RegisterRuleSet(1, original) == ErrorCode::SUCCESS, "安装真实旧评估器");
    }
    Check(control->live_targets == 1, "销毁旧调用源全部外部回调副本，只有owner目标保留");
    const auto before = owner.CaptureAdoptionBoundary();
    control->checkpoint = std::make_unique<WorldCheckpoint>(before.checkpoint);
    control->armed = true;
    ErrorCode code = ErrorCode::ERR_WORLD_ACTION_INVALID;
    if (mode == "register") {
        RuleDefinition replacement;
        replacement.source = {"retirement-rule", 2, 703};
        replacement.evaluator = [](const ActionSnapshot& view) {
            ActionEvaluation result;
            result.state = ActionState::COMPLETED;
            result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{10})}};
            return result;
        };
        code = owner.RegisterRuleSet(1, replacement);
    } else if (mode == "companion") {
        code = owner.AddRuleCompanion(1, [](const ActionSnapshot& view) {
            ActionEvaluation result;
            result.state = ActionState::COMPLETED;
            result.mutations = {{view.request.actor, 2, MutationOp::ADD, PropertyValue(i64{5})}};
            return result;
        });
    } else {
        code = owner.AddRuleReaction(1, [](const ActionSnapshot& view) {
            ActionEvaluation result;
            result.state = ActionState::COMPLETED;
            const auto current = view.ReadField(view.request.actor, 3);
            if (current && std::get<i64>(current->StorageValue()) == 0)
                result.mutations = {{view.request.actor, 3, MutationOp::SET, PropertyValue(i64{7})}};
            return result;
        });
    }
    Check(code == ErrorCode::SUCCESS, "先发布规则后退休旧目标，正式注册成功");
    Check(control->restore_calls == 1 && control->restored && !control->restore_threw && !control->armed,
        "旧条目最后目标析构中正式恢复恰一次并返回");
    Check(control->live_targets == (mode == "register" ? 0u : 1u), "退休后只保留新规则需要的目标");
    const auto installed = owner.CaptureAdoptionBoundary();
    Check(installed.checkpoint == before.checkpoint && installed.binding_generation == before.binding_generation + 2,
        "完整状态保持且规则绑定与同状态恢复分别增加代数");
    Check(!owner.MatchesAdoptionBoundary(before) && owner.MatchesAdoptionBoundary(installed),
        "旧边界陈旧而新边界有效");
    ActionRequest request;
    request.address = owner.GetAddress();
    request.actor = {1};
    request.rule_id = 1;
    request.request_id = 100;
    request.expected_revision = installed.checkpoint.revision;
    const auto receipt = owner.SubmitAction(request);
    const auto after = owner.ExportCheckpoint();
    Check(receipt.Succeeded() && receipt.state == ActionState::COMPLETED && receipt.effects_applied,
        "正式新规则、伴随或反应实际完成发布");
    Check(ReadRetirementField(after, 1) == (mode == "register" ? 20 : 11) &&
        ReadRetirementField(after, 2) == (mode == "companion" ? 105 : 100) &&
        ReadRetirementField(after, 3) == (mode == "reaction" ? 7 : 0), "逐项核非空字段真实效果");
    Check(after.revision == installed.checkpoint.revision + 1 && after.actions.size() == 1 &&
        after.active_actions.empty() && after.receipts.size() == 1 &&
        receipt.rule_source.version == (mode == "register" ? 2u : 1u), "完整发布、来源和幂等回执形成");
    Check(owner.SubmitAction(request) == receipt && owner.ExportCheckpoint() == after,
        "真实缓存重放不重复效果");
    std::printf("callable-retirement: %s passed\n", control->mode);
}

struct RestoringAddedEvaluator : RestoringEvaluator {
    explicit RestoringAddedEvaluator(const std::shared_ptr<CopyControl>& value) : RestoringEvaluator(value) {}
    ActionEvaluation operator()(const ActionSnapshot& view) const {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        if (view.ReadField(view.request.actor, 2) == PropertyValue(i64{20}))
            result.mutations = {{view.request.actor, 2, MutationOp::ADD, PropertyValue(i64{9})}};
        return result;
    }
};

void RunAddedCopy(std::string_view mode) {
    RelationOptions options;
    options.limits.source = {"added-copy-budget", 1, 801};
    WorldRuntime owner({1052, 1}, 7, 0, 2, 3, options);
    Check(owner.CreateEntity({1}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(i64{20})}}).Succeeded(),
        "创建非空追加来源");
    RuleDefinition original;
    original.source = {"added-copy-rule", 1, 802};
    original.evaluator = [](const ActionSnapshot& view) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{1})}};
        return result;
    };
    Check(owner.RegisterRuleSet(1, original) == ErrorCode::SUCCESS, "安装真实原主规则");
    auto control = std::make_shared<CopyControl>();
    control->owner = &owner;
    RuleEvaluator added = RestoringAddedEvaluator(control);
    const auto before = owner.CaptureAdoptionBoundary();
    control->checkpoint = std::make_unique<WorldCheckpoint>(before.checkpoint);
    control->armed = true;
    // 移入参数不复制目标；仅在正式追加候选中复制，不能提前触发恢复。
    const auto code = mode == "companion" ? owner.AddRuleCompanion(1, std::move(added)) :
        owner.AddRuleReaction(1, std::move(added));
    Check(control->restored && code == ErrorCode::ERR_WORLD_STALE_REVISION,
        "传入目标复制中正式恢复返回并拒绝陈旧追加");
    const auto after = owner.CaptureAdoptionBoundary();
    Check(after.checkpoint == before.checkpoint && after.owner == before.owner &&
        after.binding_generation == before.binding_generation + 1, "追加拒绝保护完整恢复状态及确切代数");
    ActionRequest request;
    request.address = owner.GetAddress(); request.actor = {1}; request.rule_id = 1; request.request_id = 300;
    const auto receipt = owner.SubmitAction(request);
    Check(receipt.Succeeded() && receipt.rule_source == original.source &&
        owner.ReadField({1}, 1) == PropertyValue(i64{11}) && owner.ReadField({1}, 2) == PropertyValue(i64{20}),
        "陈旧追加不留下传入伴随或反应的实际效果");
    std::printf("added-callable-copy: %.*s passed\n", static_cast<int>(mode.size()), mode.data());
}

}

int main(int argc, char** argv) {
    if (argc == 1) {
        Run("submit"); Run("start"); Run("advance");
        RunBinding("register"); RunBinding("companion"); RunBinding("reaction");
        RunAddedCopy("companion"); RunAddedCopy("reaction");
        RunRetirement("register"); RunRetirement("companion"); RunRetirement("reaction");
    } else if (argc == 2) {
        const std::string_view mode(argv[1]);
        if (mode == "submit" || mode == "start" || mode == "advance") Run(mode);
        else if (mode == "register" || mode == "companion" || mode == "reaction") RunBinding(mode);
        else if (mode == "input-companion" || mode == "input-reaction") RunAddedCopy(mode.substr(6));
        else if (mode == "retire-register" || mode == "retire-companion" || mode == "retire-reaction")
            RunRetirement(mode.substr(7));
        else { std::fputs("invalid callable-copy mode\n", stderr); return 2; }
    } else { std::fputs("invalid callable-copy mode\n", stderr); return 2; }
    return 0;
}
