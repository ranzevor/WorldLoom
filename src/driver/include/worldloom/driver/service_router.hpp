#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/driver/driver_abi.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

namespace CapabilityKeys {
    inline constexpr std::string_view kPhysicsCcd        = "physics.ccd";
    inline constexpr std::string_view kVoxelPhysics      = "physics.voxel_swept";
    inline constexpr std::string_view kCellularFire      = "simulation.cellular_fire";
    inline constexpr std::string_view kHydrologyFlow     = "simulation.hydrology_swe";
    inline constexpr std::string_view kVoxelFluid        = "simulation.voxel_fluid";
    inline constexpr std::string_view kDynamicNavmesh    = "navigation.navmesh";
    inline constexpr std::string_view kVoxelPathfinding  = "navigation.voxel_astar";
    inline constexpr std::string_view kBoidsFlocking     = "simulation.boids_flocking";
    inline constexpr std::string_view kAtmosphereWeather = "simulation.atmosphere_weather";
}

enum class CapabilityFlags : u16 {
    FLAG_NONE    = 0x0000,
    FLAG_BUILTIN = 0x0001,
    FLAG_MODDED  = 0x0002,
    FLAG_READS_ONLY_ACTIVE_ENTITIES = 0x0004
};

struct CapabilityCandidateEntry {
    std::shared_ptr<IWorldDriver> driver;
    u32 priority = 0;
    u16 flags = static_cast<u16>(CapabilityFlags::FLAG_BUILTIN);
};

struct CapabilitySlot {
    std::string capability_key;
    u16 flags = 0;
    std::vector<CapabilityCandidateEntry> candidates;

    [[nodiscard]] std::shared_ptr<IWorldDriver> ActiveDriver() const noexcept {
        return candidates.empty() ? nullptr : candidates.front().driver;
    }

    [[nodiscard]] u32 HighestPriority() const noexcept {
        return candidates.empty() ? 0 : candidates.front().priority;
    }
};

/**
 * @brief Dynamic priority-arbitrated capability router with unlimited capability keys
 *        and shared_ptr driver lifetime management.
 */
class WorldCapabilityRouter {
public:
    WorldCapabilityRouter() = default;

    [[nodiscard]] ErrorCode RegisterDriver(
        std::string capability_key,
        std::shared_ptr<IWorldDriver> driver,
        u32 priority,
        u16 flags = static_cast<u16>(CapabilityFlags::FLAG_BUILTIN)
    ) {
        if (!driver || capability_key.empty()) {
            return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
        }
        auto& slot = slots_[capability_key];
        slot.capability_key = std::move(capability_key);
        slot.flags |= flags;
        for (const auto& existing : slot.candidates) {
            if (existing.driver.get() == driver.get()) {
                return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
            }
        }
        slot.candidates.push_back(CapabilityCandidateEntry{std::move(driver), priority, flags});
        std::stable_sort(slot.candidates.begin(), slot.candidates.end(),
            [](const CapabilityCandidateEntry& a, const CapabilityCandidateEntry& b) {
                return a.priority > b.priority;
            });
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode TriggerFallback(
        std::string_view capability_key,
        const IWorldDriver* failed_driver
    ) noexcept {
        const auto it = slots_.find(capability_key);
        if (it == slots_.end()) return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
        auto& candidates = it->second.candidates;
        if (candidates.size() <= 1) return ErrorCode::ERR_CAPABILITY_FALLBACK_FAILED;

        const auto pos = std::find_if(candidates.begin(), candidates.end(),
            [failed_driver](const CapabilityCandidateEntry& entry) {
                return entry.driver.get() == failed_driver;
            });
        if (pos == candidates.end()) return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
        candidates.erase(pos);
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode UnregisterDriver(
        std::string_view capability_key,
        const IWorldDriver* driver
    ) noexcept {
        const auto it = slots_.find(capability_key);
        if (it == slots_.end()) return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
        auto& candidates = it->second.candidates;
        const auto pos = std::find_if(candidates.begin(), candidates.end(),
            [driver](const CapabilityCandidateEntry& entry) {
                return entry.driver.get() == driver;
            });
        if (pos == candidates.end()) return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
        candidates.erase(pos);
        if (candidates.empty()) slots_.erase(it);
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode DispatchCapability(
        std::string_view capability_key,
        const WorldDriverContext& ctx,
        WorldPatchBatch& out_batch,
        bool auto_fallback = false
    ) {
        for (;;) {
            const auto it = slots_.find(capability_key);
            if (it == slots_.end() || it->second.candidates.empty()) {
                return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;
            }
            const auto active = it->second.ActiveDriver();
            if (!active) return ErrorCode::ERR_ROUTER_CAPABILITY_NOT_FOUND;

            WorldPatchBatch candidate_batch;
            const ErrorCode rc = active->Step(ctx, candidate_batch);
            if (rc == ErrorCode::SUCCESS) {
                for (const auto& p : candidate_batch.Patches()) {
                    if (!out_batch.Push(p)) return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
                }
                for (const auto& rel : candidate_batch.RelationEffects()) {
                    out_batch.PushRelationEffect(rel);
                }
                return ErrorCode::SUCCESS;
            }
            if (!auto_fallback || it->second.candidates.size() <= 1) {
                return rc;
            }
            static_cast<void>(TriggerFallback(capability_key, active.get()));
        }
    }

    [[nodiscard]] ErrorCode ExecutePipeline(
        std::span<const std::string_view> capabilities,
        const WorldDriverContext& ctx,
        WorldPatchBatch& out_batch,
        bool auto_fallback = false
    ) {
        WorldPatchBatch staged;
        for (const auto cap : capabilities) {
            const ErrorCode rc = DispatchCapability(cap, ctx, staged, auto_fallback);
            if (rc != ErrorCode::SUCCESS) return rc;
        }
        for (const auto& p : staged.Patches()) {
            if (!out_batch.Push(p)) return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
        }
        for (const auto& rel : staged.RelationEffects()) {
            out_batch.PushRelationEffect(rel);
        }
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] const CapabilitySlot* FindSlot(std::string_view capability_key) const noexcept {
        const auto it = slots_.find(capability_key);
        return it == slots_.end() ? nullptr : &it->second;
    }

    [[nodiscard]] usize Count() const noexcept { return slots_.size(); }
    [[nodiscard]] bool ReadsOnlyActiveEntities() const noexcept {
        for (const auto& [key, slot] : slots_) {
            (void)key;
            for (const auto& candidate : slot.candidates) {
                if (!(candidate.flags & static_cast<u16>(CapabilityFlags::FLAG_READS_ONLY_ACTIVE_ENTITIES))) return false;
            }
        }
        return true;
    }
    void Clear() noexcept { slots_.clear(); }

private:
    std::map<std::string, CapabilitySlot, std::less<>> slots_;
};

} // namespace worldloom::driver
