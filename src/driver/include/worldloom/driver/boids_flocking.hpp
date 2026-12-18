#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/driver/minkowski_ccd.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <unordered_map>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

struct BoidAgent {
    kernel::PersistentIdentity entity{};
    float3 pos{0.0f, 0.0f, 0.0f};
    float3 vel{0.0f, 0.0f, 0.0f};
    u16 flock_id{0};
    u16 flags{0}; // 0x01: LEADER, 0x02: SCARED
};

struct FlockingObstacle {
    float3 center{0.0f, 0.0f, 0.0f};
    f32 radius{1.0f};
    f32 height{100.0f};
    bool is_cylinder{true};
};

struct BoidsFlockingConfig {
    f32 separation_weight{2.5f};
    f32 alignment_weight{1.2f};
    f32 cohesion_weight{1.0f};
    f32 target_weight{0.5f};
    f32 obstacle_weight{25.0f};
    f32 separation_radius{1.2f};
    f32 neighbor_radius{4.0f};
    f32 max_speed{12.0f};
    f32 max_acceleration{25.0f};
    f32 cell_size{4.0f};
};

struct BoidsFieldMapping {
    u32 pos_x_field = 1;
    u32 pos_y_field = 2;
    u32 pos_z_field = 3;
    u32 vel_x_field = 4;
    u32 vel_y_field = 5;
    u32 vel_z_field = 6;
};

/**
 * @brief Heap-backed dynamic 3D spatial-hash Boids flocking solver keyed by PersistentIdentity.
 *
 * Eliminates oversized stack std::array buffers and O(N^2) fallback by sizing hash cells
 * to at least neighbor_radius so a 3x3x3 cell probe always covers the full perception sphere.
 */
class DynamicBoidsFlockingSolver {
public:
    DynamicBoidsFlockingSolver() = default;

    [[nodiscard]] bool SetConfig(const BoidsFlockingConfig& config) noexcept {
        if (!ValidConfig(config)) return false;
        for (const auto& b : boids_) {
            if (!ValidAgent(b, config)) return false;
        }
        config_ = config;
        return true;
    }

    [[nodiscard]] const BoidsFlockingConfig& GetConfig() const noexcept { return config_; }

    void Clear() noexcept {
        boids_.clear();
        obstacles_.clear();
    }

    [[nodiscard]] usize Size() const noexcept { return boids_.size(); }

    [[nodiscard]] bool AddBoid(const BoidAgent& boid) {
        if (!boid.entity.IsValid() || !ValidAgent(boid, config_)) return false;
        for (const auto& existing : boids_) {
            if (existing.entity == boid.entity) return false;
        }
        boids_.push_back(boid);
        return true;
    }

    bool RemoveBoid(kernel::PersistentIdentity entity) noexcept {
        const auto it = std::find_if(boids_.begin(), boids_.end(),
            [entity](const BoidAgent& a) { return a.entity == entity; });
        if (it == boids_.end()) return false;
        *it = boids_.back();
        boids_.pop_back();
        return true;
    }

    [[nodiscard]] std::span<BoidAgent> GetBoidsMut() noexcept { return boids_; }
    [[nodiscard]] std::span<const BoidAgent> GetBoids() const noexcept { return boids_; }

    [[nodiscard]] bool AddObstacle(const FlockingObstacle& obs) {
        if (!std::isfinite(obs.radius) || obs.radius < 0.0f ||
            !std::isfinite(obs.height) || obs.height < 0.0f ||
            !IsFinite(obs.center)) {
            return false;
        }
        obstacles_.push_back(obs);
        return true;
    }

    void ClearObstacles() noexcept { obstacles_.clear(); }
    void SetVoxelObstacleSampler(VoxelSampler3D sampler) { voxel_sampler_ = std::move(sampler); }

    [[nodiscard]] bool StepSimulation(
        f32 dt,
        float3 target_pos = {0.0f, 0.0f, 0.0f},
        WorldPatchBatch* out_batch = nullptr,
        const BoidsFieldMapping& mapping = {}
    ) {
        if (!std::isfinite(dt) || dt <= 0.0f || !IsFinite(target_pos)) return false;
        if (boids_.empty()) return true;

        const f32 effective_cell = std::max(config_.cell_size, config_.neighbor_radius);
        const f32 inv_cell = 1.0f / effective_cell;
        const f32 sep_r2 = config_.separation_radius * config_.separation_radius;
        const f32 neb_r2 = config_.neighbor_radius * config_.neighbor_radius;

        struct CellKey {
            i32 x, y, z;
            constexpr bool operator==(const CellKey&) const noexcept = default;
        };
        struct CellHash {
            usize operator()(const CellKey& k) const noexcept {
                u64 h = static_cast<u64>(static_cast<u32>(k.x)) * 73856093ULL;
                h ^= static_cast<u64>(static_cast<u32>(k.y)) * 19349663ULL;
                h ^= static_cast<u64>(static_cast<u32>(k.z)) * 83492791ULL;
                return static_cast<usize>(h);
            }
        };

        std::unordered_map<CellKey, std::vector<usize>, CellHash> grid;
        grid.reserve(boids_.size());
        for (usize i = 0; i < boids_.size(); ++i) {
            const auto& p = boids_[i].pos;
            const CellKey ck{
                static_cast<i32>(std::floor(p.x * inv_cell)),
                static_cast<i32>(std::floor(p.y * inv_cell)),
                static_cast<i32>(std::floor(p.z * inv_cell))
            };
            grid[ck].push_back(i);
        }

        std::vector<BoidAgent> next_boids = boids_;
        WorldPatchBatch candidate_batch;
        if (out_batch) candidate_batch.Reserve(boids_.size() * 6);

        for (usize i = 0; i < boids_.size(); ++i) {
            const auto& self = boids_[i];
            const i32 cx = static_cast<i32>(std::floor(self.pos.x * inv_cell));
            const i32 cy = static_cast<i32>(std::floor(self.pos.y * inv_cell));
            const i32 cz = static_cast<i32>(std::floor(self.pos.z * inv_cell));

            float3 sep{0.0f, 0.0f, 0.0f};
            float3 ali{0.0f, 0.0f, 0.0f};
            float3 coh{0.0f, 0.0f, 0.0f};
            u32 neighbor_count = 0;

            for (i32 dz = -1; dz <= 1; ++dz) {
                for (i32 dy = -1; dy <= 1; ++dy) {
                    for (i32 dx = -1; dx <= 1; ++dx) {
                        const auto it = grid.find(CellKey{cx + dx, cy + dy, cz + dz});
                        if (it == grid.end()) continue;
                        for (const usize j : it->second) {
                            if (i == j) continue;
                            const auto& other = boids_[j];
                            if (other.flock_id != self.flock_id) continue;
                            const float3 diff = self.pos - other.pos;
                            const f32 d2 = Dot(diff, diff);
                            if (d2 > neb_r2) continue;
                            if (d2 < sep_r2 && d2 > 1e-8f) {
                                sep = sep + diff / d2;
                            }
                            ali = ali + other.vel;
                            coh = coh + other.pos;
                            ++neighbor_count;
                        }
                    }
                }
            }

            float3 accel{0.0f, 0.0f, 0.0f};
            if (neighbor_count > 0) {
                const f32 inv_n = 1.0f / static_cast<f32>(neighbor_count);
                accel = accel + sep * config_.separation_weight;
                accel = accel + (ali * inv_n - self.vel) * config_.alignment_weight;
                accel = accel + (coh * inv_n - self.pos) * config_.cohesion_weight;
            }

            const float3 to_target = target_pos - self.pos;
            const f32 td = Length(to_target);
            if (td > 1e-5f) {
                accel = accel + (to_target / td) * config_.target_weight;
            }

            for (const auto& obs : obstacles_) {
                float3 diff = self.pos - obs.center;
                if (obs.is_cylinder) diff.y = 0.0f;
                const f32 d = Length(diff);
                const f32 safe_r = obs.radius + config_.separation_radius;
                if (d < safe_r && d > 1e-5f) {
                    accel = accel + (diff / d) * config_.obstacle_weight * ((safe_r - d) / safe_r);
                }
            }

            if (voxel_sampler_) {
                const i32 bx = static_cast<i32>(std::floor(self.pos.x));
                const i32 by = static_cast<i32>(std::floor(self.pos.y));
                const i32 bz = static_cast<i32>(std::floor(self.pos.z));
                for (i32 oz = -1; oz <= 1; ++oz) {
                    for (i32 oy = -1; oy <= 1; ++oy) {
                        for (i32 ox = -1; ox <= 1; ++ox) {
                            if (ox == 0 && oy == 0 && oz == 0) continue;
                            if (voxel_sampler_(bx + ox, by + oy, bz + oz).solidity == VoxelSolidity::SOLID) {
                                const float3 push{-static_cast<f32>(ox), -static_cast<f32>(oy), -static_cast<f32>(oz)};
                                const f32 plen = Length(push);
                                if (plen > 1e-5f) accel = accel + (push / plen) * config_.obstacle_weight * 0.4f;
                            }
                        }
                    }
                }
            }

            const f32 a_len = Length(accel);
            if (a_len > config_.max_acceleration && a_len > 1e-6f) {
                accel = accel * (config_.max_acceleration / a_len);
            }

            float3 next_vel = self.vel + accel * dt;
            const f32 v_len = Length(next_vel);
            if (v_len > config_.max_speed && v_len > 1e-6f) {
                next_vel = next_vel * (config_.max_speed / v_len);
            }
            const float3 next_pos = self.pos + next_vel * dt;

            next_boids[i].vel = next_vel;
            next_boids[i].pos = next_pos;

            if (out_batch) {
                if (!candidate_batch.PushSet(self.entity, mapping.pos_x_field, kernel::PropertyValue(static_cast<f64>(next_pos.x))) ||
                    !candidate_batch.PushSet(self.entity, mapping.pos_y_field, kernel::PropertyValue(static_cast<f64>(next_pos.y))) ||
                    !candidate_batch.PushSet(self.entity, mapping.pos_z_field, kernel::PropertyValue(static_cast<f64>(next_pos.z))) ||
                    !candidate_batch.PushSet(self.entity, mapping.vel_x_field, kernel::PropertyValue(static_cast<f64>(next_vel.x))) ||
                    !candidate_batch.PushSet(self.entity, mapping.vel_y_field, kernel::PropertyValue(static_cast<f64>(next_vel.y))) ||
                    !candidate_batch.PushSet(self.entity, mapping.vel_z_field, kernel::PropertyValue(static_cast<f64>(next_vel.z)))) {
                    return false;
                }
            }
        }

        if (out_batch) {
            for (const auto& p : candidate_batch.Patches()) {
                if (!out_batch->Push(p)) return false;
            }
        }
        boids_.swap(next_boids);
        return true;
    }

private:
    [[nodiscard]] static bool IsFinite(const float3& v) noexcept {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    [[nodiscard]] static bool ValidConfig(const BoidsFlockingConfig& c) noexcept {
        return std::isfinite(c.separation_weight) && std::isfinite(c.alignment_weight) &&
               std::isfinite(c.cohesion_weight) && std::isfinite(c.target_weight) &&
               std::isfinite(c.obstacle_weight) && std::isfinite(c.separation_radius) &&
               std::isfinite(c.neighbor_radius) && std::isfinite(c.max_speed) &&
               std::isfinite(c.max_acceleration) && std::isfinite(c.cell_size) &&
               c.separation_radius >= 0.0f && c.neighbor_radius > 0.0f &&
               c.max_speed >= 0.0f && c.max_acceleration >= 0.0f && c.cell_size > 0.0f;
    }

    [[nodiscard]] static bool ValidAgent(const BoidAgent& b, const BoidsFlockingConfig& c) noexcept {
        return IsFinite(b.pos) && IsFinite(b.vel) && Length(b.vel) <= c.max_speed + 1e-4f;
    }

    BoidsFlockingConfig config_{};
    std::vector<BoidAgent> boids_;
    std::vector<FlockingObstacle> obstacles_;
    VoxelSampler3D voxel_sampler_;
};

class BoidsFlockingDriver final : public IWorldDriver {
public:
    BoidsFlockingDriver(DynamicBoidsFlockingSolver& solver, BoidsFieldMapping mapping = {}) noexcept
        : solver_(solver), mapping_(mapping) {}

    [[nodiscard]] ErrorCode Initialize(const WorldDriverInitParams& params) noexcept override {
        if (!params.capability_key.empty()) capability_key_ = params.capability_key;
        priority_ = params.priority;
        initialized_ = true;
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode Step(const WorldDriverContext& ctx, WorldPatchBatch& out_batch) noexcept override {
        if (!initialized_ || !std::isfinite(ctx.delta_time) || ctx.delta_time <= 0.0) {
            return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        }
        try {
            const float3* target = ctx.GetExtension<float3>("boids.target");
            return solver_.StepSimulation(static_cast<f32>(ctx.delta_time),
                target ? *target : float3{0.0f, 0.0f, 0.0f}, &out_batch, mapping_)
                ? ErrorCode::SUCCESS
                : ErrorCode::ERR_PATCH_BUFFER_OVERFLOW;
        } catch (...) {
            return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        }
    }

    [[nodiscard]] ErrorCode Shutdown() noexcept override {
        initialized_ = false;
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] std::string_view GetCapabilityKey() const noexcept override { return capability_key_; }
    [[nodiscard]] u32 GetPriority() const noexcept override { return priority_; }
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return "BoidsFlockingDriver"; }

private:
    DynamicBoidsFlockingSolver& solver_;
    BoidsFieldMapping mapping_;
    std::string capability_key_{"simulation.boids_flocking"};
    u32 priority_{100};
    bool initialized_{false};
};

} // namespace worldloom::driver
