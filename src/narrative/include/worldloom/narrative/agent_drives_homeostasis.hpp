#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace worldloom::narrative {

using namespace worldloom::core;

/**
 * @brief Stateless parameterized sigmoidal drive urgency activation kernel.
 */
[[nodiscard]] inline f32 ComputeSigmoidalUrgency(
    f32 drive_val,
    f32 weight,
    f32 center = 70.0f,
    f32 slope = 0.15f
) noexcept {
    if (!std::isfinite(drive_val) || !std::isfinite(weight) ||
        !std::isfinite(center) || !std::isfinite(slope)) {
        return 0.0f;
    }
    const f32 sig = 1.0f / (1.0f + std::exp(-slope * (drive_val - center)));
    return sig * weight;
}

struct DriveChannelDef {
    u32 drive_id = 0;
    u32 goal_id = 0;
    u32 world_field_id = 0;
    std::string label;
    f32 min_val = 0.0f;
    f32 max_val = 100.0f;
    f32 base_growth_rate = 0.0f;
    f32 base_decay_rate = 0.0f;
    f32 sigmoid_center = 70.0f;
    f32 sigmoid_slope = 0.15f;
    f32 weight = 1.0f;
    f32 preemption_threshold = 101.0f;
    u32 preemption_tier = 0; // Lower tier number wins preemption ties
};

struct AgentDrivesState {
    std::map<u32, f32> values;
    u32 current_goal_id = 0;
    f32 current_urgency = 0.0f;
    bool is_preempted = false;
    kernel::WorldTime last_updated_time = 0;
};

/**
 * @brief Schema-configurable homeostasis & utility/preemption goal arbitrator
 *        integrated directly with WorldSnapshot & WorldRuntime::StateMutation.
 */
class ConfigurableDrivesModel {
public:
    void ClearChannels() noexcept { channels_.clear(); }

    void AddChannel(DriveChannelDef def) {
        if (def.drive_id == 0) return;
        channels_[def.drive_id] = std::move(def);
    }

    [[nodiscard]] const std::map<u32, DriveChannelDef>& Channels() const noexcept {
        return channels_;
    }

    void StepHomeostasis(
        AgentDrivesState& state,
        const std::map<u32, f32>& stimuli,
        f64 dt_seconds,
        kernel::WorldTime now
    ) const noexcept {
        if (!std::isfinite(dt_seconds) || dt_seconds <= 0.0) return;
        for (const auto& [id, ch] : channels_) {
            f32 cur = ch.min_val;
            if (const auto it = state.values.find(id); it != state.values.end() && std::isfinite(it->second)) {
                cur = it->second;
            }
            f32 stim = 0.0f;
            if (const auto sit = stimuli.find(id); sit != stimuli.end() && std::isfinite(sit->second)) {
                stim = sit->second;
            }
            const f64 dv = (static_cast<f64>(ch.base_growth_rate) -
                            static_cast<f64>(ch.base_decay_rate) * static_cast<f64>(cur) +
                            static_cast<f64>(stim)) * dt_seconds;
            state.values[id] = std::clamp(static_cast<f32>(cur + dv), ch.min_val, ch.max_val);
        }
        state.last_updated_time = now;
    }

    [[nodiscard]] u32 ArbitrateTopGoal(
        AgentDrivesState& state,
        u32 idle_goal_id = 0,
        f32 min_urgency = 0.20f
    ) const noexcept {
        state.is_preempted = false;
        const DriveChannelDef* best_preempt = nullptr;
        for (const auto& [id, ch] : channels_) {
            const auto vit = state.values.find(id);
            const f32 val = (vit != state.values.end() && std::isfinite(vit->second))
                ? std::clamp(vit->second, ch.min_val, ch.max_val) : ch.min_val;
            if (val >= ch.preemption_threshold) {
                if (!best_preempt || ch.preemption_tier < best_preempt->preemption_tier) {
                    best_preempt = &ch;
                }
            }
        }
        if (best_preempt) {
            state.is_preempted = true;
            state.current_goal_id = best_preempt->goal_id;
            state.current_urgency = ComputeSigmoidalUrgency(
                state.values[best_preempt->drive_id], best_preempt->weight,
                best_preempt->sigmoid_center, best_preempt->sigmoid_slope);
            return state.current_goal_id;
        }

        u32 best_goal = idle_goal_id;
        f32 best_urgency = min_urgency;
        bool matched = false;
        for (const auto& [id, ch] : channels_) {
            const auto vit = state.values.find(id);
            const f32 val = (vit != state.values.end() && std::isfinite(vit->second))
                ? std::clamp(vit->second, ch.min_val, ch.max_val) : ch.min_val;
            const f32 urg = ComputeSigmoidalUrgency(val, ch.weight, ch.sigmoid_center, ch.sigmoid_slope);
            if (urg >= best_urgency && (!matched || urg > best_urgency)) {
                best_urgency = urg;
                best_goal = ch.goal_id;
                matched = true;
            }
        }
        state.current_goal_id = matched ? best_goal : idle_goal_id;
        state.current_urgency = matched ? best_urgency : 0.0f;
        return state.current_goal_id;
    }

    [[nodiscard]] AgentDrivesState ReadFromSnapshot(
        const kernel::WorldSnapshot& snap,
        kernel::PersistentIdentity entity
    ) const {
        AgentDrivesState state;
        state.last_updated_time = snap.time;
        for (const auto& [id, ch] : channels_) {
            if (ch.world_field_id == 0) continue;
            if (const auto val = snap.ReadField(entity, ch.world_field_id)) {
                if (const auto* r = std::get_if<f64>(&val->StorageValue())) {
                    if (std::isfinite(*r)) {
                        state.values[id] = std::clamp(static_cast<f32>(*r), ch.min_val, ch.max_val);
                    }
                }
            }
        }
        return state;
    }

    [[nodiscard]] std::vector<kernel::StateMutation> EmitMutations(
        kernel::PersistentIdentity entity,
        const AgentDrivesState& state,
        u32 goal_field_id = 0
    ) const {
        std::vector<kernel::StateMutation> out;
        if (!entity.IsValid()) return out;
        for (const auto& [id, ch] : channels_) {
            if (ch.world_field_id == 0) continue;
            const auto vit = state.values.find(id);
            if (vit == state.values.end() || !std::isfinite(vit->second)) continue;
            out.push_back(kernel::StateMutation{
                entity, ch.world_field_id, kernel::MutationOp::SET,
                kernel::PropertyValue(static_cast<f64>(vit->second))
            });
        }
        if (goal_field_id != 0) {
            out.push_back(kernel::StateMutation{
                entity, goal_field_id, kernel::MutationOp::SET,
                kernel::PropertyValue(static_cast<u64>(state.current_goal_id))
            });
        }
        return out;
    }

private:
    std::map<u32, DriveChannelDef> channels_;
};

} // namespace worldloom::narrative
