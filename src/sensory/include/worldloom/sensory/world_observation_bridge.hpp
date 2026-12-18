#pragma once

#include <worldloom/kernel/world_observation.hpp>
#include <worldloom/sensory/observation_event_pdu.hpp>

#include <cmath>
#include <optional>
#include <string>

namespace worldloom::sensory {

using worldloom::core::ErrorCode;
using worldloom::core::u16;
using worldloom::kernel::WorldObservationChannelMask;
using worldloom::kernel::WorldObservationSource;
using worldloom::kernel::WorldObservationSourceKind;
using worldloom::kernel::WorldTime;

// 多模态 PDU 是已经融合和迟滞处理过的感知结果，因此默认来源为 DERIVED。
// 宿主若明确知道接收时刻，可以补充 received_time；它不能早于观测时刻。
struct WorldObservationBridgeOptions {
    WorldObservationSourceKind source_kind = WorldObservationSourceKind::DERIVED;
    std::optional<WorldTime> received_time;
};

[[nodiscard]] inline ErrorCode WorldObservationBridgeFail(
    ErrorCode code,
    const char* message,
    std::string* error_message
) {
    if (error_message != nullptr) *error_message = message;
    return code;
}

// 把 Layer-S 的固定 PDU 映射到内核的来源语义。该适配器不读取或修改世界
// 状态，也不把 PDU 直接变成 KNOWN；调用方仍需用主体策略决定知识级别。
[[nodiscard]] inline ErrorCode ToWorldObservationSource(
    const ObservationEventPDU& pdu,
    const WorldObservationBridgeOptions& options,
    WorldObservationSource* output,
    std::string* error_message = nullptr
) {
    if (output == nullptr || !pdu.observer_handle.IsValid() ||
        !pdu.observed_target_handle.IsValid() ||
        pdu.observer_handle == pdu.observed_target_handle ||
        options.source_kind == WorldObservationSourceKind::NONE) {
        return WorldObservationBridgeFail(
            ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
            "多模态观察 PDU 的主体、目标或来源类型无效",
            error_message
        );
    }

    const u16 raw_modalities = static_cast<u16>(pdu.active_modalities);
    const u16 known_modalities =
        static_cast<u16>(ModalityMask::MOD_VISION) |
        static_cast<u16>(ModalityMask::MOD_ACOUSTIC) |
        static_cast<u16>(ModalityMask::MOD_OLFACTORY) |
        static_cast<u16>(ModalityMask::MOD_TACTILE);
    if (raw_modalities == 0 || (raw_modalities & ~known_modalities) != 0) {
        return WorldObservationBridgeFail(
            ErrorCode::ERR_SENSORY_MODALITY_MASK_INVALID,
            "多模态观察 PDU 的通道掩码无效",
            error_message
        );
    }
    if (pdu.has_direct_los > 1 || !std::isfinite(pdu.fused_confidence) ||
        pdu.fused_confidence < 0.0f || pdu.fused_confidence > 1.0f ||
        !std::isfinite(pdu.salience_score) || pdu.salience_score < 0.0f ||
        pdu.salience_score > 1.0f || !std::isfinite(pdu.relative_distance) ||
        pdu.relative_distance < 0.0f || !std::isfinite(pdu.relative_bearing_rad)) {
        return WorldObservationBridgeFail(
            ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
            "多模态观察 PDU 的数值范围无效",
            error_message
        );
    }
    for (float value : pdu.observed_pos_3d) {
        if (!std::isfinite(value)) {
            return WorldObservationBridgeFail(
                ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
                "多模态观察 PDU 的位置包含非有限值",
                error_message
            );
        }
    }
    for (float value : pdu.observed_vel_2d) {
        if (!std::isfinite(value)) {
            return WorldObservationBridgeFail(
                ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
                "多模态观察 PDU 的速度包含非有限值",
                error_message
            );
        }
    }

    WorldObservationChannelMask channel_mask = 0;
    if (HasModality(pdu.active_modalities, ModalityMask::MOD_VISION)) {
        channel_mask |= worldloom::kernel::kWorldObservationChannelVisual;
    }
    if (HasModality(pdu.active_modalities, ModalityMask::MOD_ACOUSTIC)) {
        channel_mask |= worldloom::kernel::kWorldObservationChannelAcoustic;
    }
    if (HasModality(pdu.active_modalities, ModalityMask::MOD_OLFACTORY)) {
        channel_mask |= worldloom::kernel::kWorldObservationChannelOlfactory;
    }
    if (HasModality(pdu.active_modalities, ModalityMask::MOD_TACTILE)) {
        channel_mask |= worldloom::kernel::kWorldObservationChannelTactile;
    }

    WorldObservationSource source;
    source.kind = options.source_kind;
    source.channel_mask = channel_mask;
    source.evidence_id = static_cast<worldloom::core::u64>(pdu.evidence_fact_id);
    source.observed_time = static_cast<WorldTime>(pdu.timestamp_tick);
    source.received_time = options.received_time;
    source.confidence = pdu.fused_confidence;
    if (!source.IsValid()) {
        return WorldObservationBridgeFail(
            ErrorCode::ERR_WORLD_OBSERVATION_INVALID,
            "多模态观察 PDU 映射后的来源元数据无效",
            error_message
        );
    }

    *output = source;
    return ErrorCode::SUCCESS;
}

} // namespace worldloom::sensory
