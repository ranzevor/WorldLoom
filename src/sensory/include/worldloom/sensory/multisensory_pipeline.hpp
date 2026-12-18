#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/handle.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_observation.hpp>
#include <worldloom/sensory/observation_event_pdu.hpp>
#include <worldloom/sensory/vision_frustum.hpp>
#include <worldloom/sensory/raycast_los.hpp>
#include <worldloom/sensory/acoustic_decay.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <unordered_map>
#include <vector>

namespace worldloom::sensory {

using namespace worldloom::core;

namespace ModalityWeights {
    inline constexpr f32 kVision    = 1.00f;
    inline constexpr f32 kTactile   = 1.00f;
    inline constexpr f32 kAcoustic  = 0.80f;
    inline constexpr f32 kOlfactory = 0.50f;
}

enum class TrackingState : u8 {
    UNSEEN          = 0x00,
    ACTIVE_TRACKING = 0x01,
    GHOST_LOST      = 0x02
};

struct MultimodalStimulusInput {
    kernel::PersistentIdentity target{};
    f32 vis_confidence{0.0f};
    f32 acoust_confidence{0.0f};
    f32 olfact_confidence{0.0f};
    f32 tact_confidence{0.0f};
    float3 target_pos{0.0f, 0.0f, 0.0f};
    float3 target_vel{0.0f, 0.0f, 0.0f};
    f32 threat_score{0.0f};
    f32 novelty_score{0.0f};
    bool has_direct_los{false};
    u64 fact_id{0};
};

[[nodiscard]] inline f32 ComputeNoisyORMultimodalFusion(
    f32 c_vis,
    f32 c_acoust,
    f32 c_olfact,
    f32 c_tact
) noexcept {
    c_vis    = std::clamp(std::isfinite(c_vis) ? c_vis : 0.0f, 0.0f, 1.0f);
    c_acoust = std::clamp(std::isfinite(c_acoust) ? c_acoust : 0.0f, 0.0f, 1.0f);
    c_olfact = std::clamp(std::isfinite(c_olfact) ? c_olfact : 0.0f, 0.0f, 1.0f);
    c_tact   = std::clamp(std::isfinite(c_tact) ? c_tact : 0.0f, 0.0f, 1.0f);

    f32 unobserved_prob = 1.0f;
    unobserved_prob *= (1.0f - c_vis * ModalityWeights::kVision);
    unobserved_prob *= (1.0f - c_acoust * ModalityWeights::kAcoustic);
    unobserved_prob *= (1.0f - c_olfact * ModalityWeights::kOlfactory);
    unobserved_prob *= (1.0f - c_tact * ModalityWeights::kTactile);
    return std::clamp(1.0f - unobserved_prob, 0.0f, 1.0f);
}

[[nodiscard]] inline f32 ComputeSalienceScore(
    f32 fused_confidence,
    f32 threat_score,
    f32 novelty_score,
    f32 distance
) noexcept {
    const f32 dist_clamped = std::max(0.0f, std::isfinite(distance) ? distance : 0.0f);
    const f32 proximity_factor = 1.0f / (1.0f + dist_clamped * 0.1f);
    const f32 base_score = 0.50f * std::clamp(threat_score, 0.0f, 1.0f) +
                           0.30f * std::clamp(novelty_score, 0.0f, 1.0f) +
                           0.20f * proximity_factor;
    return std::clamp(fused_confidence * base_score, 0.0f, 1.0f);
}

struct HysteresisConfig {
    f32 activation_threshold{0.35f};
    f32 deactivation_threshold{0.15f};
    f32 ghost_hold_seconds{1.5f};
    f32 ghost_decay_per_sec{1.2f};
};

struct EntityHysteresisRecord {
    kernel::PersistentIdentity target{};
    TrackingState state{TrackingState::UNSEEN};
    f32 ghost_seconds_remaining{0.0f};
    float3 last_known_pos{0.0f, 0.0f, 0.0f};
    float3 last_known_vel{0.0f, 0.0f, 0.0f};
    f32 smoothed_confidence{0.0f};
};

/**
 * @brief Dynamic heap-backed anti-jitter hysteresis tracker keyed by PersistentIdentity.
 */
class HysteresisTracker {
public:
    explicit HysteresisTracker(HysteresisConfig config = {}) noexcept : config_(config) {}

    void Clear() noexcept { records_.clear(); }
    [[nodiscard]] usize ActiveCount() const noexcept { return records_.size(); }

    [[nodiscard]] TrackingState UpdateTarget(
        kernel::PersistentIdentity target,
        f32 raw_confidence,
        const float3& current_pos,
        const float3& current_vel,
        f32 dt,
        f32& out_smoothed_conf,
        float3& out_perceived_pos
    ) {
        if (!target.IsValid() || !std::isfinite(raw_confidence) || !std::isfinite(dt) || dt < 0.0f) {
            out_smoothed_conf = 0.0f;
            out_perceived_pos = current_pos;
            return TrackingState::UNSEEN;
        }
        raw_confidence = std::clamp(raw_confidence, 0.0f, 1.0f);

        const auto it = records_.find(target.value);
        if (it == records_.end()) {
            if (raw_confidence >= config_.activation_threshold) {
                EntityHysteresisRecord rec{};
                rec.target = target;
                rec.state = TrackingState::ACTIVE_TRACKING;
                rec.ghost_seconds_remaining = config_.ghost_hold_seconds;
                rec.last_known_pos = current_pos;
                rec.last_known_vel = current_vel;
                rec.smoothed_confidence = raw_confidence;
                records_.emplace(target.value, rec);
                out_smoothed_conf = raw_confidence;
                out_perceived_pos = current_pos;
                return TrackingState::ACTIVE_TRACKING;
            }
            out_smoothed_conf = 0.0f;
            out_perceived_pos = current_pos;
            return TrackingState::UNSEEN;
        }

        auto& rec = it->second;
        if (rec.state == TrackingState::ACTIVE_TRACKING) {
            if (raw_confidence >= config_.deactivation_threshold) {
                rec.smoothed_confidence = 0.7f * rec.smoothed_confidence + 0.3f * raw_confidence;
                rec.last_known_pos = current_pos;
                rec.last_known_vel = current_vel;
                rec.ghost_seconds_remaining = config_.ghost_hold_seconds;
                out_smoothed_conf = rec.smoothed_confidence;
                out_perceived_pos = current_pos;
                return TrackingState::ACTIVE_TRACKING;
            }
            rec.state = TrackingState::GHOST_LOST;
            rec.ghost_seconds_remaining = config_.ghost_hold_seconds;
            rec.smoothed_confidence = config_.deactivation_threshold;
            rec.last_known_pos = rec.last_known_pos + rec.last_known_vel * dt;
            out_smoothed_conf = rec.smoothed_confidence;
            out_perceived_pos = rec.last_known_pos;
            return TrackingState::GHOST_LOST;
        }

        if (rec.state == TrackingState::GHOST_LOST) {
            if (raw_confidence >= config_.activation_threshold) {
                rec.state = TrackingState::ACTIVE_TRACKING;
                rec.ghost_seconds_remaining = config_.ghost_hold_seconds;
                rec.smoothed_confidence = raw_confidence;
                rec.last_known_pos = current_pos;
                rec.last_known_vel = current_vel;
                out_smoothed_conf = raw_confidence;
                out_perceived_pos = current_pos;
                return TrackingState::ACTIVE_TRACKING;
            }
            if (rec.ghost_seconds_remaining > dt) {
                rec.ghost_seconds_remaining -= dt;
                rec.last_known_pos = rec.last_known_pos + rec.last_known_vel * dt;
                rec.smoothed_confidence *= std::exp(-config_.ghost_decay_per_sec * dt);
                out_smoothed_conf = rec.smoothed_confidence;
                out_perceived_pos = rec.last_known_pos;
                return TrackingState::GHOST_LOST;
            }
            records_.erase(it);
            out_smoothed_conf = 0.0f;
            out_perceived_pos = current_pos;
            return TrackingState::UNSEEN;
        }

        out_smoothed_conf = 0.0f;
        out_perceived_pos = current_pos;
        return TrackingState::UNSEEN;
    }

private:
    HysteresisConfig config_;
    std::unordered_map<u64, EntityHysteresisRecord> records_;
};

struct WorldObservationRecord {
    kernel::PersistentIdentity observer{};
    kernel::PersistentIdentity target{};
    ModalityMask active_modalities{ModalityMask::MOD_NONE};
    bool has_direct_los{false};
    f32 fused_confidence{0.0f};
    f32 salience_score{0.0f};
    f32 relative_distance{0.0f};
    f32 relative_bearing_rad{0.0f};
    u64 evidence_fact_id{0};
    float3 observed_pos{0.0f, 0.0f, 0.0f};
    float3 observed_vel{0.0f, 0.0f, 0.0f};
    kernel::WorldTime timestamp{0};
};

/**
 * @brief Heap-backed SPSC observation ring buffer with configurable power-of-2 capacity.
 */
template <typename TRingItem = WorldObservationRecord>
class SensoryObservationRing {
public:
    explicit SensoryObservationRing(usize capacity = 8192)
        : capacity_(NextPow2(std::max<usize>(4, capacity))), buffer_(capacity_) {}

    [[nodiscard]] bool Push(const TRingItem& item) noexcept {
        const usize current_tail = tail_.load(std::memory_order_relaxed);
        const usize next_tail = (current_tail + 1) & (capacity_ - 1);
        if (next_tail == head_.load(std::memory_order_acquire)) return false;
        buffer_[current_tail] = item;
        tail_.store(next_tail, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool Pop(TRingItem& out_item) noexcept {
        const usize current_head = head_.load(std::memory_order_relaxed);
        if (current_head == tail_.load(std::memory_order_acquire)) return false;
        out_item = buffer_[current_head];
        head_.store((current_head + 1) & (capacity_ - 1), std::memory_order_release);
        return true;
    }

    [[nodiscard]] usize Size() const noexcept {
        const usize h = head_.load(std::memory_order_relaxed);
        const usize t = tail_.load(std::memory_order_relaxed);
        return t >= h ? (t - h) : (capacity_ - (h - t));
    }

    [[nodiscard]] bool IsEmpty() const noexcept {
        return head_.load(std::memory_order_relaxed) == tail_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool IsFull() const noexcept {
        const usize t = tail_.load(std::memory_order_relaxed);
        return ((t + 1) & (capacity_ - 1)) == head_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] usize Capacity() const noexcept { return capacity_ - 1; }

    void Clear() noexcept {
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
    }

private:
    static constexpr usize NextPow2(usize v) noexcept {
        usize p = 1;
        while (p < v) p <<= 1;
        return p;
    }

    usize capacity_;
    std::vector<TRingItem> buffer_;
    alignas(64) std::atomic<usize> head_{0};
    alignas(64) std::atomic<usize> tail_{0};
};

class MultisensoryPipelineProcessor {
public:
    explicit MultisensoryPipelineProcessor(usize max_top_n = 16) noexcept : max_top_n_(max_top_n) {}

    [[nodiscard]] usize ProcessAgentPerceptions(
        kernel::PersistentIdentity observer,
        const float3& observer_pos,
        f32 observer_facing_rad,
        std::span<const MultimodalStimulusInput> raw_stimuli,
        HysteresisTracker& tracker,
        SensoryObservationRing<WorldObservationRecord>& out_queue,
        f32 dt,
        kernel::WorldTime current_time
    ) const {
        if (raw_stimuli.empty() || !observer.IsValid()) return 0;

        std::vector<WorldObservationRecord> candidates;
        candidates.reserve(raw_stimuli.size());

        for (const auto& stim : raw_stimuli) {
            if (!stim.target.IsValid() || stim.target == observer) continue;

            const f32 fused_conf = ComputeNoisyORMultimodalFusion(
                stim.vis_confidence, stim.acoust_confidence, stim.olfact_confidence, stim.tact_confidence);

            f32 smoothed_conf = 0.0f;
            float3 perceived_pos = stim.target_pos;
            const TrackingState track_state = tracker.UpdateTarget(
                stim.target, fused_conf, stim.target_pos, stim.target_vel, dt, smoothed_conf, perceived_pos);
            if (track_state == TrackingState::UNSEEN) continue;

            const float3 diff = perceived_pos - observer_pos;
            const f32 dist = Length(diff);
            const f32 angle = std::atan2(diff.y, diff.x);
            f32 bearing = std::abs(angle - observer_facing_rad);
            if (bearing > 3.14159265f) bearing = 6.2831853f - bearing;

            const f32 salience = ComputeSalienceScore(
                smoothed_conf, stim.threat_score, stim.novelty_score, dist);

            ModalityMask mods = ModalityMask::MOD_NONE;
            if (stim.vis_confidence > 0.01f) mods |= ModalityMask::MOD_VISION;
            if (stim.acoust_confidence > 0.01f) mods |= ModalityMask::MOD_ACOUSTIC;
            if (stim.olfact_confidence > 0.01f) mods |= ModalityMask::MOD_OLFACTORY;
            if (stim.tact_confidence > 0.01f) mods |= ModalityMask::MOD_TACTILE;

            candidates.push_back(WorldObservationRecord{
                .observer = observer,
                .target = stim.target,
                .active_modalities = mods,
                .has_direct_los = stim.has_direct_los && (track_state == TrackingState::ACTIVE_TRACKING),
                .fused_confidence = smoothed_conf,
                .salience_score = salience,
                .relative_distance = dist,
                .relative_bearing_rad = bearing,
                .evidence_fact_id = stim.fact_id,
                .observed_pos = perceived_pos,
                .observed_vel = stim.target_vel,
                .timestamp = current_time
            });
        }

        if (candidates.empty()) return 0;
        const usize top_n = max_top_n_ == 0 ? candidates.size() : std::min(max_top_n_, candidates.size());
        std::partial_sort(candidates.begin(), candidates.begin() + top_n, candidates.end(),
            [](const WorldObservationRecord& a, const WorldObservationRecord& b) {
                return a.salience_score > b.salience_score;
            });

        usize pushed = 0;
        for (usize i = 0; i < top_n; ++i) {
            if (out_queue.Push(candidates[i])) ++pushed;
        }
        return pushed;
    }

private:
    usize max_top_n_{16};
};

} // namespace worldloom::sensory
