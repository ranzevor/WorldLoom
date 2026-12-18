#pragma once

#include <worldloom/kernel/world_observation.hpp>
#include <worldloom/kernel/definition_catalog.hpp>
#include <worldloom/core/value.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace worldloom::kernel {

// 当前结果投影只接受已经由 WorldRuntime 采用的行动记录。预测、作者提案和
// 假设分支需要独立的来源标记，不能借这个入口伪装成世界中已经发生的事实。
enum class WorldPresentationTruth : u8 {
    COMMITTED = 1
};

struct WorldPresentationRequest {
    WorldAddress address{};
    PersistentIdentity observer{};
    ActionId action_id = 0;
};

struct WorldPresentationActionDetail {
    RuleId rule_id = 0;
    PersistentIdentity actor{};
    PersistentIdentity target{};
    ActionState state = ActionState::FAILED;
    bool effects_applied = false;
    std::string reason;
    bool world_origin = false;
};

struct WorldPresentationFeedback {
    WorldAddress address{};
    PersistentIdentity observer{};
    ActionId action_id = 0;
    WorldObservationKnowledge knowledge = WorldObservationKnowledge::UNAVAILABLE;
    WorldPresentationTruth truth = WorldPresentationTruth::COMMITTED;
    Revision revision = 0;
    WorldTime time = 0;
    std::optional<WorldPresentationActionDetail> detail;
};

using WorldPresentationPolicy = std::function<WorldObservationKnowledge(
    const ActionRecord& record,
    const WorldPresentationRequest& request
)>;

// 将已采用行动记录投影为主体可接收的反馈。该过程只读，不播放宿主表现，
// 不发放奖励，也不改变行动记录或世界状态。
class WorldPresentationProjector {
public:
    [[nodiscard]] static ErrorCode Project(
        const WorldRuntime& runtime,
        const WorldPresentationRequest& request,
        const WorldPresentationPolicy& policy,
        WorldPresentationFeedback* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr || !request.address.IsValid() ||
            !request.observer.IsValid() || request.action_id == 0) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_INVALID,
                "表现反馈运行时请求无效",
                error_message
            );
        }
        const auto record = runtime.GetAction(request.action_id);
        if (!record.has_value()) {
            return Fail(
                ErrorCode::ERR_WORLD_ACTION_NOT_FOUND,
                "表现反馈对应的行动不存在",
                error_message
            );
        }
        return Project(*record, request, policy, output, error_message);
    }

    [[nodiscard]] static ErrorCode Project(
        const ActionRecord& record,
        const WorldPresentationRequest& request,
        const WorldPresentationPolicy& policy,
        WorldPresentationFeedback* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr || !request.address.IsValid() ||
            !request.observer.IsValid() || request.action_id == 0 ||
            !IsValidRecord(record)) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_INVALID,
                "表现反馈请求或行动记录无效",
                error_message
            );
        }
        if (record.request.address != request.address) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_ADDRESS_MISMATCH,
                "表现反馈请求与行动记录不属于同一世界分支",
                error_message
            );
        }
        if (record.action_id != request.action_id) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_INVALID,
                "表现反馈请求与行动身份不一致",
                error_message
            );
        }
        if (!policy) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_POLICY_REJECTED,
                "表现反馈缺少明确的主体策略",
                error_message
            );
        }

        try {
            const WorldObservationKnowledge knowledge = policy(record, request);
            const u8 knowledge_value = static_cast<u8>(knowledge);
            if (knowledge_value < static_cast<u8>(WorldObservationKnowledge::KNOWN) ||
                knowledge_value > static_cast<u8>(WorldObservationKnowledge::UNAVAILABLE)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PRESENTATION_POLICY_REJECTED,
                    "表现反馈策略返回未知结果",
                    error_message
                );
            }

            WorldPresentationFeedback feedback;
            feedback.address = request.address;
            feedback.observer = request.observer;
            feedback.action_id = request.action_id;
            feedback.knowledge = knowledge;
            feedback.truth = WorldPresentationTruth::COMMITTED;
            if (knowledge == WorldObservationKnowledge::KNOWN) {
                feedback.revision = record.revision;
                feedback.time = record.time;
                feedback.detail = WorldPresentationActionDetail{
                    .rule_id = record.request.rule_id,
                    .actor = record.request.actor,
                    .target = record.request.target,
                    .state = record.state,
                    .effects_applied = record.effects_applied,
                    .reason = record.reason,
                    .world_origin = record.request.WorldOrigin()
                };
            }
            *output = std::move(feedback);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_POLICY_REJECTED,
                "表现反馈策略执行失败",
                error_message
            );
        }
    }

private:
    [[nodiscard]] static bool IsValidRecord(const ActionRecord& record) noexcept {
        if (record.action_id == 0 || !record.request.address.IsValid() ||
            (!record.request.actor.IsValid() && !record.request.WorldOrigin()) || record.request.rule_id == 0 ||
            record.revision == 0) {
            return false;
        }
        const u8 state = static_cast<u8>(record.state);
        return state >= static_cast<u8>(ActionState::PROPOSED) &&
               state <= static_cast<u8>(ActionState::FAILED);
    }

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
        if (error_message != nullptr) *error_message = message;
        return code;
    }
};

// 只记录已经交付过的完整反馈，避免宿主重试读取同一行动时重复播放一次性
// 内容。窗口有界，过期记录被淘汰；它不负责播放、奖励或跨进程确认。
class WorldPresentationFeedbackDeduplicator {
public:
    inline static constexpr std::size_t kMaxRememberedFeedback = 1024;

    [[nodiscard]] ErrorCode Accept(
        const WorldPresentationFeedback& feedback,
        bool* should_deliver,
        std::string* error_message = nullptr
    ) {
        if (should_deliver == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_INVALID,
                "表现反馈去重输出不能为空",
                error_message
            );
        }
        *should_deliver = false;
        if (!IsValidFeedback(feedback)) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_INVALID,
                "表现反馈去重输入无效",
                error_message
            );
        }

        try {
            const auto duplicate = std::find_if(
                delivered_.begin(),
                delivered_.end(),
                [&feedback](const WorldPresentationFeedback& previous) {
                    return SameFeedback(previous, feedback);
                }
            );
            if (duplicate != delivered_.end()) return ErrorCode::SUCCESS;

            // Prepare every allocating operation before adopting an eviction.
            auto candidate = delivered_;
            if (candidate.size() >= kMaxRememberedFeedback) candidate.erase(candidate.begin());
            candidate.push_back(feedback);
            delivered_.swap(candidate);
            *should_deliver = true;
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PRESENTATION_INVALID,
                "表现反馈去重记录分配失败",
                error_message
            );
        }
    }

    void Clear() noexcept { delivered_.clear(); }

    [[nodiscard]] std::size_t Size() const noexcept { return delivered_.size(); }

private:
    [[nodiscard]] static bool IsValidFeedback(
        const WorldPresentationFeedback& feedback
    ) noexcept {
        if (!feedback.address.IsValid() || !feedback.observer.IsValid() ||
            feedback.action_id == 0 ||
            feedback.truth != WorldPresentationTruth::COMMITTED) {
            return false;
        }
        const u8 knowledge = static_cast<u8>(feedback.knowledge);
        if (knowledge < static_cast<u8>(WorldObservationKnowledge::KNOWN) ||
            knowledge > static_cast<u8>(WorldObservationKnowledge::UNAVAILABLE)) {
            return false;
        }
        if (feedback.knowledge == WorldObservationKnowledge::KNOWN) {
            if (feedback.revision == 0 || !feedback.detail.has_value()) return false;
            const WorldPresentationActionDetail& detail = *feedback.detail;
            const u8 state = static_cast<u8>(detail.state);
            return detail.rule_id != 0 && (detail.world_origin ?
                   !detail.actor.IsValid() && !detail.target.IsValid() : detail.actor.IsValid()) &&
                   state >= static_cast<u8>(ActionState::PROPOSED) &&
                   state <= static_cast<u8>(ActionState::FAILED);
        }
        return feedback.revision == 0 && feedback.time == 0 &&
               !feedback.detail.has_value();
    }

    [[nodiscard]] static bool SameFeedback(
        const WorldPresentationFeedback& left,
        const WorldPresentationFeedback& right
    ) {
        if (left.address != right.address || left.observer != right.observer ||
            left.action_id != right.action_id || left.knowledge != right.knowledge ||
            left.truth != right.truth || left.revision != right.revision ||
            left.time != right.time || left.detail.has_value() != right.detail.has_value()) {
            return false;
        }
        if (!left.detail.has_value()) return true;
        const WorldPresentationActionDetail& left_detail = *left.detail;
        const WorldPresentationActionDetail& right_detail = *right.detail;
        return left_detail.rule_id == right_detail.rule_id &&
               left_detail.world_origin == right_detail.world_origin &&
               left_detail.actor == right_detail.actor &&
               left_detail.target == right_detail.target &&
               left_detail.state == right_detail.state &&
               left_detail.effects_applied == right_detail.effects_applied &&
               left_detail.reason == right_detail.reason;
    }

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
        if (error_message != nullptr) *error_message = message;
        return code;
    }

    std::vector<WorldPresentationFeedback> delivered_;
};

// ============================================================================
// 通用表现清单与渲染器绑定契约 (DS3-PRES-01..06 / DS3-DEC-11)
// 任何 WorldLoom 世界均通过此契约声明其所需表现适配器类型、能力需求、输入映射
// 与领域资源载荷，宿主客户端按清单挂载表现器而非靠世界名硬编码分流。
// ============================================================================

inline constexpr std::string_view kWorldPresentationManifestFormat = "worldloom.presentation-manifest/1";

struct WorldPresentationInputBinding {
    std::string action{};
    std::string trigger{};
    std::string rule_alias{};
    std::string description{};
    RuleId rule_id = 0;

    [[nodiscard]] core::Value ToValue() const {
        core::Value::Object obj{
            {"action", core::Value(action)},
            {"trigger", core::Value(trigger)},
            {"rule_alias", core::Value(rule_alias)},
            {"description", core::Value(description)},
        };
        if (rule_id != 0) {
            obj.emplace_back("rule_id", core::Value(core::Decimal{std::to_string(rule_id)}));
        }
        return core::Value(std::move(obj));
    }
};

struct WorldPresentationRendererBinding {
    std::string format{kWorldPresentationManifestFormat};
    std::string catalog_id{};
    std::string renderer_kind{};
    VersionRef world_definition{};
    std::int32_t dimensions{0};
    std::array<std::int32_t, 3> chunk_size{0, 0, 0};
    std::array<std::int32_t, 2> world_bounds{0, 0};
    std::vector<std::string> required_capabilities{};
    std::vector<WorldPresentationInputBinding> input_bindings{};
    core::Value payload{core::Value::Object{}};

    [[nodiscard]] bool IsValid() const noexcept {
        if (format != kWorldPresentationManifestFormat ||
            renderer_kind.empty() ||
            world_definition.content_id.empty()) {
            return false;
        }
        if (dimensions == 0) {
            return true;
        }
        return (dimensions == 2 || dimensions == 3) &&
               chunk_size[0] > 0 && chunk_size[1] > 0 && chunk_size[2] > 0;
    }

    [[nodiscard]] core::Value ToValue() const {
        using core::Value;
        Value::Array caps;
        for (const auto& c : required_capabilities) caps.emplace_back(c);
        Value::Array binds;
        for (const auto& b : input_bindings) binds.push_back(b.ToValue());
        Value::Object obj{
            {"format", Value(format)},
            {"catalog_id", Value(catalog_id)},
            {"renderer_kind", Value(renderer_kind)},
            {"world_definition", definition_detail::ToValue(world_definition)},
            {"dimensions", Value(core::Decimal{std::to_string(dimensions)})},
            {"required_capabilities", Value(std::move(caps))},
            {"input_bindings", Value(std::move(binds))},
        };
        if (dimensions > 0) {
            obj.emplace_back("chunk_size", Value(Value::Array{
                Value(core::Decimal{std::to_string(chunk_size[0])}),
                Value(core::Decimal{std::to_string(chunk_size[1])}),
                Value(core::Decimal{std::to_string(chunk_size[2])}),
            }));
            obj.emplace_back("world_bounds", Value(Value::Array{
                Value(core::Decimal{std::to_string(world_bounds[0])}),
                Value(core::Decimal{std::to_string(world_bounds[1])}),
            }));
        }
        if (const auto* pobj = std::get_if<Value::Object>(&payload.data)) {
            for (const auto& [k, v] : *pobj) {
                obj.emplace_back(k, v);
            }
        }
        return Value(std::move(obj));
    }
};

} // namespace worldloom::kernel
