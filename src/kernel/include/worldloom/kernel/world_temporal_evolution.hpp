#pragma once

#include <worldloom/kernel/world_runtime.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace worldloom::kernel {

// 世界定义选择相关边界；域单位和待办由模型拥有，不从墙钟或修订推算。
// 回调只在独立候选中使用正式行动入口；外部副作用不在此隔离边界内。
struct WorldTemporalEvolutionModel {
    using NextBoundary = std::function<ErrorCode(
        const WorldRuntime&, WorldTime, std::optional<WorldTime>*, std::string*)>;
    using Stage = std::function<ErrorCode(WorldRuntime&, WorldTime, std::string*)>;
    NextBoundary next_boundary;
    Stage process_due;
    Stage complete_actions;
};

class WorldTemporalEvolution;

// 拥有完整候选及来源令牌。公开视图只读，令牌借用来源实例身份；提交时来源
// 必须仍存活。Prepare 失败保留旧句柄，Commit 失败保护来源及候选。
class WorldTemporalEvolutionCandidate {
    struct State {
        explicit State(const WorldAdoptionBoundary& initial) : boundary(initial) {}
        WorldAdoptionBoundary boundary;
        std::unique_ptr<WorldRuntime> runtime;
        WorldTime target = 0;
        u32 boundaries = 0;
    };
    friend class WorldTemporalEvolution;
public:
    [[nodiscard]] bool IsPrepared() const noexcept { return state_ != nullptr; }
    [[nodiscard]] u32 BoundaryCount() const noexcept { return state_ ? state_->boundaries : 0; }
    [[nodiscard]] WorldTime TargetTime() const noexcept { return state_ ? state_->target : 0; }
    [[nodiscard]] const WorldRuntime* Runtime() const noexcept { return state_ ? state_->runtime.get() : nullptr; }
private:
    std::shared_ptr<State> state_;
};

// 单时间域、单所有者的区间结算。每个相关边界严格执行到期/资源→行动完成；
// 全部成功后比较并采用完整候选。预算不足不发布前缀；预算统计相关边界，
// 每个回调内部仍须满足模型自己的工作额度。复杂度由边界数及规则工作量决定。
// 来源必须是已结算边界，相关时刻属于 (来源时刻, 目标时刻]；同时间只读确认。
class WorldTemporalEvolution {
public:
    [[nodiscard]] static ErrorCode Prepare(
        const WorldRuntime& source, WorldTime target, u32 max_boundaries,
        const WorldTemporalEvolutionModel& model, WorldTemporalEvolutionCandidate* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr || !model.next_boundary) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        try {
            const auto initial = source.CaptureAdoptionBoundary();
            if (target < initial.checkpoint.time) return ErrorCode::ERR_WORLD_TIME_REGRESSION;
            auto prepared = std::make_shared<WorldTemporalEvolutionCandidate::State>(initial);
            prepared->target = target;
            auto code = source.CloneForCheckpoint(initial.checkpoint, &prepared->runtime, error_message);
            if (code != ErrorCode::SUCCESS) return code;
            auto& candidate = *prepared->runtime;
            for (;;) {
                const auto previous = candidate.GetWorldTime();
                std::optional<WorldTime> next;
                code = model.next_boundary(candidate, target, &next, error_message);
                if (code != ErrorCode::SUCCESS) return code;
                if (previous == target) {
                    if (next) return ErrorCode::ERR_WORLD_ACTION_INVALID;
                    break;
                }
                if (!next) {
                    code = candidate.AdvanceTime(target);
                    if (code != ErrorCode::SUCCESS) return code;
                    break;
                }
                if (*next <= previous || *next > target) {
                    SetError(error_message, "时间模型返回了不前进或超过目标的边界");
                    return ErrorCode::ERR_WORLD_ACTION_INVALID;
                }
                if (prepared->boundaries == max_boundaries) {
                    SetError(error_message, "区间推进的相关边界预算不足，未采用任何前缀");
                    return ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED;
                }
                code = candidate.AdvanceTime(*next);
                if (code != ErrorCode::SUCCESS) return code;
                if (model.process_due) code = model.process_due(candidate, *next, error_message);
                if (code != ErrorCode::SUCCESS) return code;
                if (candidate.GetWorldTime() != *next) return ErrorCode::ERR_WORLD_ACTION_INVALID;
                if (model.complete_actions) code = model.complete_actions(candidate, *next, error_message);
                if (code != ErrorCode::SUCCESS) return code;
                if (candidate.GetWorldTime() != *next) return ErrorCode::ERR_WORLD_ACTION_INVALID;
                ++prepared->boundaries;
            }
            code = WorldRuntime::CheckCheckpoint(candidate.ExportCheckpoint(), error_message);
            if (code != ErrorCode::SUCCESS) return code;
            output->state_.swap(prepared);
            return ErrorCode::SUCCESS;
        } catch (const std::bad_alloc&) {
            SetError(error_message, "区间推进候选准备失败，来源和既有候选保持不变");
            return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        } catch (...) {
            SetError(error_message, "时间模型阶段抛出异常，来源和既有候选保持不变");
            return ErrorCode::ERR_WORLD_ACTION_INVALID;
        }
    }

    [[nodiscard]] static ErrorCode Commit(
        WorldRuntime& source, const WorldTemporalEvolutionCandidate& candidate,
        std::string* error_message = nullptr
    ) {
        if (!candidate.state_) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        try {
            const auto& state = *candidate.state_;
            // 同时刻是只读确认，不增加事件、修订或规则绑定代数。
            if (state.target == state.boundary.checkpoint.time) {
                return source.MatchesAdoptionBoundary(state.boundary)
                    ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_STALE_REVISION;
            }
            return source.CommitCandidateIfUnchanged(state.boundary, *state.runtime, error_message);
        } catch (...) {
            SetError(error_message, "区间推进比较提交失败，未采用候选");
            return ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        }
    }

    [[nodiscard]] static ErrorCode Advance(
        WorldRuntime& source, WorldTime target, u32 max_boundaries,
        const WorldTemporalEvolutionModel& model, std::string* error_message = nullptr
    ) {
        WorldTemporalEvolutionCandidate candidate;
        const auto code = Prepare(source, target, max_boundaries, model, &candidate, error_message);
        return code == ErrorCode::SUCCESS ? Commit(source, candidate, error_message) : code;
    }

private:
    static void SetError(std::string* output, const char* message) noexcept {
        try { if (output != nullptr) *output = message; } catch (...) {}
    }
};

} // namespace worldloom::kernel
