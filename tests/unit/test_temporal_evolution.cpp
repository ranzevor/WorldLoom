#include <worldloom/kernel/world_temporal_evolution.hpp>

#include <iostream>
#include <limits>
#include <stdexcept>

using namespace worldloom::core;
using namespace worldloom::kernel;
namespace {
int checks = 0, failures = 0;
void Check(bool passed, const char* reason) {
    ++checks; if (!passed) { ++failures; std::cerr << "FAIL " << reason << '\n'; }
}
i64 Read(const WorldRuntime& runtime, u32 field) {
    return std::get<i64>(runtime.ReadField({7}, field)->StorageValue());
}
std::unique_ptr<WorldRuntime> Initial() {
    auto runtime = std::make_unique<WorldRuntime>(WorldAddress{101, 1}, 4, 0, 2, 3);
    Check(runtime->CreateEntity({7}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(i64{0})}}).Succeeded(), "非空初态");
    Check(runtime->RegisterRule(201, [](const ActionSnapshot&) {
        ActionEvaluation result; result.state = ActionState::COMPLETED;
        result.mutations.push_back({{7}, 1, MutationOp::ADD, PropertyValue(i64{1})}); return result;
    }) == ErrorCode::SUCCESS, "实际资源规则");
    Check(runtime->RegisterRule(202, [](const ActionSnapshot& snapshot) {
        ActionEvaluation result; result.state = ActionState::COMPLETED;
        result.mutations.push_back({{7}, 2, MutationOp::SET, *snapshot.ReadField({7}, 1)}); return result;
    }) == ErrorCode::SUCCESS, "完成规则读取更新后的资源");
    return runtime;
}
ErrorCode Apply(WorldRuntime& runtime, RuleId rule) {
    ActionRequest request; request.address = runtime.GetAddress(); request.actor = {7}; request.rule_id = rule;
    const auto receipt = runtime.SubmitAction(request);
    return receipt.Succeeded() ? ErrorCode::SUCCESS : receipt.error_code;
}
WorldTemporalEvolutionModel Model() {
    return {
        [](const WorldRuntime& runtime, WorldTime target, std::optional<WorldTime>* next, std::string*) {
            if (runtime.GetWorldTime() < target) *next = runtime.GetWorldTime() + 1; else next->reset();
            return ErrorCode::SUCCESS;
        },
        [](WorldRuntime& runtime, WorldTime, std::string*) { return Apply(runtime, 201); },
        [](WorldRuntime& runtime, WorldTime time, std::string*) {
            return time == 2 ? Apply(runtime, 202) : ErrorCode::SUCCESS;
        }
    };
}
}
int main() {
    const auto model = Model();
    auto source = Initial(); const auto before = source->ExportCheckpoint();
    WorldTemporalEvolutionCandidate candidate;
    Check(WorldTemporalEvolution::Prepare(*source, 2, 2, model, &candidate) == ErrorCode::SUCCESS, "准备区间");
    Check(source->ExportCheckpoint() == before && candidate.IsPrepared(), "准备隔离来源");
    Check(candidate.TargetTime() == 2 && candidate.BoundaryCount() == 2, "相关边界预算计数");
    Check(Read(*candidate.Runtime(), 1) == 12 && Read(*candidate.Runtime(), 2) == 12, "完成阶段读到本边界资源");
    Check(WorldTemporalEvolution::Commit(*source, candidate) == ErrorCode::SUCCESS, "正式采用完整候选");
    const auto adopted = source->ExportCheckpoint();
    Check(adopted.time == 2 && adopted.events.size() == 6 && adopted.actions.size() == 3, "历史包含时间、资源和完成");
    Check(adopted.events[3].kind == WorldEventKind::TIME_ADVANCED && adopted.events[4].rule_id == 201 &&
          adopted.events[5].rule_id == 202, "同边界固定阶段顺序");
    Check(WorldTemporalEvolution::Commit(*source, candidate) == ErrorCode::ERR_WORLD_STALE_REVISION &&
          source->ExportCheckpoint() == adopted, "旧候选不能重复采用");
    const auto unchanged_boundary = source->CaptureAdoptionBoundary();
    Check(WorldTemporalEvolution::Advance(*source, 2, 0, model) == ErrorCode::SUCCESS &&
          source->MatchesAdoptionBoundary(unchanged_boundary), "同时间确认不改变绑定代数");
    Check(WorldTemporalEvolution::Advance(*source, 1, 10, model) == ErrorCode::ERR_WORLD_TIME_REGRESSION &&
          source->ExportCheckpoint() == adopted, "时间回退保护旧状态");
    auto stepped = Initial();
    Check(WorldTemporalEvolution::Advance(*stepped, 1, 1, model) == ErrorCode::SUCCESS && Read(*stepped, 1) == 11, "第一边界");
    Check(WorldTemporalEvolution::Advance(*stepped, 2, 1, model) == ErrorCode::SUCCESS &&
          stepped->ExportCheckpoint() == adopted, "逐步与直接推进完整检查点一致");

    auto rejected = Initial(); const auto reject_before = rejected->ExportCheckpoint();
    const auto prior = candidate.Runtime(); const auto prior_checkpoint = prior->ExportCheckpoint();
    Check(WorldTemporalEvolution::Prepare(*rejected, 2, 1, model, &candidate) == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED,
          "区间预算不足明确拒绝");
    Check(rejected->ExportCheckpoint() == reject_before && candidate.Runtime() == prior &&
          prior->ExportCheckpoint() == prior_checkpoint, "失败保护来源和已交付候选");
    auto fail_late = model;
    fail_late.complete_actions = [](WorldRuntime&, WorldTime time, std::string*) {
        return time == 2 ? ErrorCode::ERR_WORLD_RULE_CONFLICT : ErrorCode::SUCCESS;
    };
    Check(WorldTemporalEvolution::Advance(*rejected, 2, 2, fail_late) == ErrorCode::ERR_WORLD_RULE_CONFLICT &&
          rejected->ExportCheckpoint() == reject_before, "后阶段拒绝不发布资源前缀");
    fail_late.complete_actions = [](WorldRuntime&, WorldTime, std::string*) -> ErrorCode { throw std::runtime_error("阶段异常"); };
    Check(WorldTemporalEvolution::Advance(*rejected, 2, 2, fail_late) != ErrorCode::SUCCESS &&
          rejected->ExportCheckpoint() == reject_before, "回调异常不污染来源");
    auto invalid = model;
    invalid.next_boundary = [](const WorldRuntime& runtime, WorldTime, std::optional<WorldTime>* next, std::string*) {
        *next = runtime.GetWorldTime(); return ErrorCode::SUCCESS;
    };
    Check(WorldTemporalEvolution::Advance(*rejected, 2, 2, invalid) == ErrorCode::ERR_WORLD_ACTION_INVALID &&
          rejected->ExportCheckpoint() == reject_before, "不前进的模型不会死循环");
    invalid.next_boundary = [](const WorldRuntime&, WorldTime target, std::optional<WorldTime>* next, std::string*) {
        *next = target + 1; return ErrorCode::SUCCESS;
    };
    Check(WorldTemporalEvolution::Advance(*rejected, 2, 2, invalid) == ErrorCode::ERR_WORLD_ACTION_INVALID, "边界不能越过目标");
    Check(WorldTemporalEvolution::Prepare(*rejected, 2, 2, model, &candidate) == ErrorCode::SUCCESS, "陈旧状态候选准备");
    Check(rejected->CreateEntity({8}, {{1, PropertyValue(i64{99})}}).Succeeded(), "真实改变来源");
    const auto changed = rejected->ExportCheckpoint();
    Check(WorldTemporalEvolution::Commit(*rejected, candidate) == ErrorCode::ERR_WORLD_STALE_REVISION &&
          rejected->ExportCheckpoint() == changed, "完整来源比较拒绝陈旧状态");
    Check(WorldTemporalEvolution::Prepare(*rejected, 2, 2, model, &candidate) == ErrorCode::SUCCESS, "绑定候选准备");
    Check(rejected->RegisterRule(203, [](const ActionSnapshot&) { return ActionEvaluation{}; }) == ErrorCode::SUCCESS, "只改变真实绑定");
    Check(WorldTemporalEvolution::Commit(*rejected, candidate) == ErrorCode::ERR_WORLD_STALE_REVISION &&
          rejected->ExportCheckpoint() == changed, "相同修订也能拒绝陈旧绑定");
    WorldTemporalEvolutionCandidate empty;
    Check(WorldTemporalEvolution::Commit(*rejected, empty) == ErrorCode::ERR_WORLD_ACTION_INVALID, "未准备句柄拒绝");
    Check(WorldTemporalEvolution::Prepare(*rejected, 2, 2, {}, &empty) == ErrorCode::ERR_WORLD_ACTION_INVALID, "缺少时间模型拒绝");
    auto idle = Initial();
    WorldTemporalEvolutionModel no_due;
    no_due.next_boundary = [](const WorldRuntime&, WorldTime, std::optional<WorldTime>* next, std::string*) {
        next->reset(); return ErrorCode::SUCCESS;
    };
    Check(WorldTemporalEvolution::Advance(*idle, std::numeric_limits<WorldTime>::max(), 0, no_due) == ErrorCode::SUCCESS &&
          idle->GetWorldTime() == std::numeric_limits<WorldTime>::max() && Read(*idle, 1) == 10, "无相关边界的 i64 最大时间跳转");
    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures == 0 ? 0 : 1;
}
