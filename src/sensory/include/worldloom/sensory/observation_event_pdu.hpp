#pragma once

#include <worldloom/core/handle.hpp>
#include <worldloom/core/types.hpp>

#include <cstdint>

namespace worldloom::sensory {

using namespace worldloom::core;

// 固定观测包使用与多模态处理相同的低四位；更高位由后续协议/世界包登记。
enum class ModalityMask : uint16_t {
    MOD_NONE      = 0x0000,
    MOD_VISION    = 0x0001,
    MOD_ACOUSTIC  = 0x0002,
    MOD_OLFACTORY = 0x0004,
    MOD_TACTILE   = 0x0008
};

[[nodiscard]] constexpr inline ModalityMask operator|(ModalityMask left, ModalityMask right) noexcept {
    return static_cast<ModalityMask>(static_cast<uint16_t>(left) | static_cast<uint16_t>(right));
}

[[nodiscard]] constexpr inline ModalityMask operator&(ModalityMask left, ModalityMask right) noexcept {
    return static_cast<ModalityMask>(static_cast<uint16_t>(left) & static_cast<uint16_t>(right));
}

constexpr inline ModalityMask& operator|=(ModalityMask& left, ModalityMask right) noexcept {
    left = left | right;
    return left;
}

constexpr inline ModalityMask& operator&=(ModalityMask& left, ModalityMask right) noexcept {
    left = left & right;
    return left;
}

[[nodiscard]] constexpr inline bool HasModality(ModalityMask mask, ModalityMask flag) noexcept {
    return (static_cast<uint16_t>(mask) & static_cast<uint16_t>(flag)) != 0;
}

#pragma pack(push, 1)
// 64 字节多模态感知观测包。它只承载感知结果，不承载主体知识或世界真值。
struct alignas(64) ObservationEventPDU {
    EntityHandle observer_handle;
    EntityHandle observed_target_handle;
    ModalityMask active_modalities{ModalityMask::MOD_NONE};
    uint8_t has_direct_los{0};
    uint8_t apparent_state_flags{0};
    float fused_confidence{0.0f};
    float salience_score{0.0f};
    float relative_distance{0.0f};
    float relative_bearing_rad{0.0f};
    uint32_t evidence_fact_id{0};
    float observed_pos_3d[3]{0.0f, 0.0f, 0.0f};
    float observed_vel_2d[2]{0.0f, 0.0f};
    uint32_t timestamp_tick{0};
};
#pragma pack(pop)

static_assert(sizeof(ObservationEventPDU) == 64, "ObservationEventPDU must be exactly 64 bytes");
static_assert(alignof(ObservationEventPDU) == 64, "ObservationEventPDU must align to 64 bytes");
static_assert(TriviallyCopyablePOD<ObservationEventPDU>, "ObservationEventPDU must be POD");

} // namespace worldloom::sensory
