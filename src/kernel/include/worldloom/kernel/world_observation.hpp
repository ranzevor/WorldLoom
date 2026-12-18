#pragma once

#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace worldloom::kernel {

inline constexpr std::size_t kWorldObservationMaxFields = 512;

// UNKNOWN 隐藏字段值，UNAVAILABLE 表示目标或字段在该快照中不可提供。
enum class WorldObservationKnowledge : u8 {
    KNOWN = 1,
    UNKNOWN = 2,
    UNAVAILABLE = 3
};

// 感知通道使用可扩展位掩码。低位登记常见通道，高位留给世界包自定义
// 的魔法、神识、契约或其他规则；通道不是世界真值，也不暗示精确度。
using WorldObservationChannelMask = u64;

inline constexpr WorldObservationChannelMask kWorldObservationChannelVisual = 1ull << 0;
inline constexpr WorldObservationChannelMask kWorldObservationChannelAcoustic = 1ull << 1;
inline constexpr WorldObservationChannelMask kWorldObservationChannelOlfactory = 1ull << 2;
inline constexpr WorldObservationChannelMask kWorldObservationChannelTactile = 1ull << 3;
inline constexpr WorldObservationChannelMask kWorldObservationChannelInstrument = 1ull << 4;
inline constexpr WorldObservationChannelMask kWorldObservationChannelExtrasensory = 1ull << 5;
inline constexpr WorldObservationChannelMask kWorldObservationChannelContract = 1ull << 6;
inline constexpr WorldObservationChannelMask kWorldObservationChannelReported = 1ull << 7;

// 来源类型说明“信息如何进入本次观察”，不说明其是否正确。
enum class WorldObservationSourceKind : u8 {
    NONE = 0,
    DIRECT = 1,
    DERIVED = 2,
    REPORTED = 3
};

struct WorldObservationSource {
    WorldObservationSourceKind kind = WorldObservationSourceKind::NONE;
    WorldObservationChannelMask channel_mask = 0;
    u64 evidence_id = 0;
    std::optional<WorldTime> observed_time;
    std::optional<WorldTime> received_time;
    std::optional<float> confidence;

    [[nodiscard]] bool IsPresent() const noexcept {
        return kind != WorldObservationSourceKind::NONE;
    }

    // 来源元数据只接受有限置信度、合法时间顺序和登记过的来源类型。
    // 空来源表示宿主没有提供来源证据，不会凭空生成来源信息。
    [[nodiscard]] bool IsValid() const noexcept {
        const u8 kind_value = static_cast<u8>(kind);
        if (kind_value > static_cast<u8>(WorldObservationSourceKind::REPORTED)) {
            return false;
        }
        if (kind == WorldObservationSourceKind::NONE) {
            return channel_mask == 0 && evidence_id == 0 &&
                   !observed_time.has_value() && !received_time.has_value() &&
                   !confidence.has_value();
        }
        if (channel_mask == 0) return false;
        if (observed_time.has_value() && received_time.has_value() &&
            observed_time.value() > received_time.value()) {
            return false;
        }
        if (confidence.has_value() &&
            (!std::isfinite(confidence.value()) || confidence.value() < 0.0f ||
             confidence.value() > 1.0f)) {
            return false;
        }
        return true;
    }

    [[nodiscard]] bool operator==(const WorldObservationSource&) const noexcept = default;
};

struct WorldObservationResolution {
    WorldObservationKnowledge knowledge = WorldObservationKnowledge::UNKNOWN;
    WorldObservationSource source{};
};

struct WorldObservationFieldRequest {
    PersistentIdentity entity{};
    u32 field_id = 0;

    [[nodiscard]] bool operator==(const WorldObservationFieldRequest&) const noexcept = default;
};

struct WorldObservationRequest {
    WorldAddress address{};
    PersistentIdentity observer{};
    std::vector<WorldObservationFieldRequest> fields;
};

struct WorldObservationField {
    PersistentIdentity entity{};
    u32 field_id = 0;
    WorldObservationKnowledge knowledge = WorldObservationKnowledge::UNKNOWN;
    // UNKNOWN/UNAVAILABLE 时保持空值，避免把被过滤内容带入视图。
    PropertyValue value{};
    // 来源可以存在于 UNKNOWN 结果中，但不会使被过滤的值变得可见。
    WorldObservationSource source{};
};

struct WorldObservationView {
    WorldAddress address{};
    PersistentIdentity observer{};
    Revision revision = 0;
    WorldTime time = 0;
    std::vector<WorldObservationField> fields;
};

using WorldObservationPolicy = std::function<WorldObservationKnowledge(
    const WorldSnapshot& snapshot,
    const WorldObservationRequest& request,
    const WorldObservationFieldRequest& field
)>;

// 来源感知策略同时返回知识级别和来源元数据。KNOWN 结果必须提供有效来源，
// UNKNOWN/UNAVAILABLE 可以保留来源，也可以明确表示没有来源。
using WorldObservationSourcePolicy = std::function<WorldObservationResolution(
    const WorldSnapshot& snapshot,
    const WorldObservationRequest& request,
    const WorldObservationFieldRequest& field
)>;

// 把权威快照投影成单一观察者可见的字段集合。它不修改世界，也不把未知
// 信息猜测成空值或否定；具体的感知模型由宿主以 policy 提供。
class WorldObservationProjector {
public:
    [[nodiscard]] static ErrorCode Project(
        const WorldRuntime& runtime,
        const WorldObservationRequest& request,
        const WorldObservationPolicy& policy,
        WorldObservationView* output,
        std::string* error_message = nullptr
    ) {
        return Project(runtime.Snapshot(), request, policy, output, error_message);
    }

    [[nodiscard]] static ErrorCode Project(
        const WorldSnapshot& snapshot,
        const WorldObservationRequest& request,
        const WorldObservationPolicy& policy,
        WorldObservationView* output,
        std::string* error_message = nullptr
    ) {
        WorldObservationSourcePolicy source_policy;
        if (policy) {
            source_policy = [&policy](const WorldSnapshot& current_snapshot,
                                      const WorldObservationRequest& current_request,
                                      const WorldObservationFieldRequest& field) {
                return WorldObservationResolution{
                    .knowledge = policy(current_snapshot, current_request, field),
                    .source = {}
                };
            };
        }
        return ProjectResolved(
            snapshot,
            request,
            source_policy,
            false,
            output,
            error_message
        );
    }

    // 来源感知入口保持旧 Project 的校验和失败不污染语义，并额外要求
    // KNOWN 结果携带来源。它仍然只读快照，不写入记忆、信念或世界状态。
    [[nodiscard]] static ErrorCode ProjectWithSource(
        const WorldRuntime& runtime,
        const WorldObservationRequest& request,
        const WorldObservationSourcePolicy& policy,
        WorldObservationView* output,
        std::string* error_message = nullptr
    ) {
        return ProjectWithSource(runtime.Snapshot(), request, policy, output, error_message);
    }

    [[nodiscard]] static ErrorCode ProjectWithSource(
        const WorldSnapshot& snapshot,
        const WorldObservationRequest& request,
        const WorldObservationSourcePolicy& policy,
        WorldObservationView* output,
        std::string* error_message = nullptr
    ) {
        return ProjectResolved(
            snapshot,
            request,
            policy,
            true,
            output,
            error_message
        );
    }

private:
    [[nodiscard]] static ErrorCode ProjectResolved(
        const WorldSnapshot& snapshot,
        const WorldObservationRequest& request,
        const WorldObservationSourcePolicy& policy,
        bool require_source_for_known,
        WorldObservationView* output,
        std::string* error_message
    ) {
        if (output == nullptr || !request.address.IsValid() ||
            !request.observer.IsValid() || request.fields.size() > kWorldObservationMaxFields) {
            return Fail(
                ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
                "世界观察请求标识或字段数量无效",
                error_message
            );
        }
        if (!snapshot.address.IsValid() || snapshot.address != request.address) {
            return Fail(
                ErrorCode::ERR_WORLD_OBSERVATION_ADDRESS_MISMATCH,
                "世界观察请求与快照不属于同一世界分支",
                error_message
            );
        }
        if (!policy) {
            return Fail(
                ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED,
                "世界观察缺少明确的感知策略",
                error_message
            );
        }
        for (std::size_t index = 0; index < request.fields.size(); ++index) {
            const WorldObservationFieldRequest& field = request.fields[index];
            if (!field.entity.IsValid() || field.field_id == 0) {
                return Fail(
                    ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
                    "世界观察字段标识无效",
                    error_message
                );
            }
            for (std::size_t previous = 0; previous < index; ++previous) {
                if (request.fields[previous] == field) {
                    return Fail(
                        ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
                        "世界观察请求包含重复字段",
                        error_message
                    );
                }
            }
        }

        try {
            WorldObservationView view;
            view.address = snapshot.address;
            view.observer = request.observer;
            view.revision = snapshot.revision;
            view.time = snapshot.time;
            view.fields.reserve(request.fields.size());
            for (const WorldObservationFieldRequest& field : request.fields) {
                WorldObservationResolution resolution;
                try {
                    resolution = policy(snapshot, request, field);
                } catch (...) {
                    return Fail(
                        ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED,
                        "世界观察策略执行失败",
                        error_message
                    );
                }
                const WorldObservationKnowledge knowledge = resolution.knowledge;
                const u8 knowledge_value = static_cast<u8>(knowledge);
                if (knowledge_value < static_cast<u8>(WorldObservationKnowledge::KNOWN) ||
                    knowledge_value > static_cast<u8>(WorldObservationKnowledge::UNAVAILABLE)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED,
                        "世界观察策略返回未知结果",
                        error_message
                    );
                }
                if (!resolution.source.IsValid()) {
                    return Fail(
                        ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED,
                        "观察结果来源元数据无效",
                        error_message
                    );
                }

                WorldObservationField result;
                result.entity = field.entity;
                result.field_id = field.field_id;
                result.knowledge = knowledge;
                result.source = resolution.source;
                if (knowledge == WorldObservationKnowledge::KNOWN) {
                    const auto entity = snapshot.entities.find(field.entity);
                    if (entity == snapshot.entities.end()) {
                        result.knowledge = WorldObservationKnowledge::UNAVAILABLE;
                    } else {
                        const auto value = entity->second.fields.find(field.field_id);
                        if (value == entity->second.fields.end()) {
                            result.knowledge = WorldObservationKnowledge::UNAVAILABLE;
                        } else {
                            if (require_source_for_known && !resolution.source.IsPresent()) {
                                return Fail(
                                    ErrorCode::ERR_WORLD_OBSERVATION_POLICY_REJECTED,
                                    "已知观察结果缺少有效来源元数据",
                                    error_message
                                );
                            }
                            result.value = value->second;
                        }
                    }
                }
                view.fields.push_back(std::move(result));
            }
            *output = std::move(view);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
                "世界观察视图分配失败",
                error_message
            );
        }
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

} // namespace worldloom::kernel
