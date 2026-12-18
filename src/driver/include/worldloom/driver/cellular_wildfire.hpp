#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/driver/driver_abi.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

#pragma pack(push, 1)
struct CellularStatePOD {
    u16 temperature_packed{1400}; // 20.0C default
    u8  fuel_biomass{0};
    u8  moisture{20};
    i8  wind_u{0};
    i8  wind_v{0};
    u8  burn_flags{0}; // 0: UNBURNED, 1: IGNITED, 2: BURNING, 3: ASH
    u8  elevation{0};
};
static_assert(sizeof(CellularStatePOD) == 8, "CellularStatePOD must be exactly 8 bytes");
#pragma pack(pop)

[[nodiscard]] inline constexpr f32 UnpackTemperature(u16 val) noexcept {
    return static_cast<f32>(val) * 0.05f - 50.0f;
}

[[nodiscard]] inline constexpr u16 PackTemperature(f32 temp_c) noexcept {
    const f32 clamped = std::clamp(temp_c, -50.0f, 1500.0f);
    return static_cast<u16>((clamped + 50.0f) * 20.0f + 0.5f);
}

/**
 * @brief Configurable combustion & thermal diffusion properties per block/biome material.
 */
struct MaterialCombustionProps {
    f32 ignition_temp_c{300.0f};
    f32 burn_rate{0.05f};
    f32 heat_release{2000.0f};
    f32 thermal_diffusivity{0.18f};
    f32 cooling_coeff{0.08f};
    bool flammable{true};
};

/**
 * @brief Stateless 5-point advection-diffusion-reaction cellular PDE step kernel.
 */
[[nodiscard]] inline CellularStatePOD StepCellFast(
    const CellularStatePOD& curr,
    const CellularStatePOD& left,
    const CellularStatePOD& right,
    const CellularStatePOD& up,
    const CellularStatePOD& down,
    f32 dt,
    f32 alpha,
    f32 beta,
    f32 ambient_temp,
    f32 ignition_temp_c = 300.0f,
    f32 heat_release = 2000.0f,
    bool flammable = true
) noexcept {
    const f32 T_c = UnpackTemperature(curr.temperature_packed);
    const f32 T_l = UnpackTemperature(left.temperature_packed);
    const f32 T_r = UnpackTemperature(right.temperature_packed);
    const f32 T_u = UnpackTemperature(up.temperature_packed);
    const f32 T_d = UnpackTemperature(down.temperature_packed);

    const f32 laplacian_T = (T_l + T_r + T_u + T_d - 4.0f * T_c);
    const f32 vx = (static_cast<f32>(curr.wind_u) * 0.1f) * 0.152f;
    const f32 vy = (static_cast<f32>(curr.wind_v) * 0.1f) * 0.152f;
    const f32 adv_x = (vx >= 0.0f) ? (vx * (T_c - T_l)) : (vx * (T_r - T_c));
    const f32 adv_y = (vy >= 0.0f) ? (vy * (T_c - T_d)) : (vy * (T_u - T_c));

    f32 F_c = static_cast<f32>(curr.fuel_biomass) * 0.1f;
    const f32 M_c = static_cast<f32>(curr.moisture) / 100.0f;

    f32 Q_comb = 0.0f;
    u8 next_burn_flags = curr.burn_flags;
    if (flammable && T_c >= ignition_temp_c && F_c > 0.1f && M_c < 0.8f) {
        next_burn_flags = 2;
        const f32 burn_rate = 0.05f * (T_c / std::max(50.0f, ignition_temp_c));
        const f32 dF = std::min(F_c, burn_rate * F_c * dt);
        F_c = std::max(0.0f, F_c - dF);
        Q_comb = heat_release * (dF / dt) * (1.0f - 0.8f * M_c);
    } else if (F_c <= 0.1f && curr.burn_flags == 2) {
        next_burn_flags = 3;
    } else if (curr.burn_flags == 1 && T_c < ignition_temp_c * 0.6f) {
        next_burn_flags = 0;
    }

    const f32 Q_water = 3.5f * M_c * (T_c - ambient_temp);
    const f32 dT_dt = (alpha * laplacian_T) - (adv_x + adv_y) + Q_comb -
                      (beta * (T_c - ambient_temp)) - Q_water;
    const f32 T_next = std::clamp(T_c + dT_dt * dt, -50.0f, 1500.0f);

    CellularStatePOD out{};
    out.temperature_packed = PackTemperature(T_next);
    out.fuel_biomass = static_cast<u8>(std::clamp(std::round(F_c * 10.0f), 0.0f, 255.0f));
    out.moisture = curr.moisture;
    out.wind_u = curr.wind_u;
    out.wind_v = curr.wind_v;
    out.burn_flags = next_burn_flags;
    out.elevation = curr.elevation;
    return out;
}

class MaterialCombustionTable {
public:
    void SetMaterial(u32 material_id, MaterialCombustionProps props) {
        table_[material_id] = props;
    }

    [[nodiscard]] MaterialCombustionProps GetMaterial(u32 material_id) const noexcept {
        const auto it = table_.find(material_id);
        return it == table_.end() ? MaterialCombustionProps{} : it->second;
    }

private:
    std::unordered_map<u32, MaterialCombustionProps> table_;
};

struct FireChunkCoord {
    i32 cx = 0;
    i32 cy = 0;
    constexpr bool operator==(const FireChunkCoord&) const noexcept = default;
};

struct FireChunkCoordHash {
    usize operator()(const FireChunkCoord& c) const noexcept {
        const u64 a = static_cast<u64>(static_cast<u32>(c.cx));
        const u64 b = static_cast<u64>(static_cast<u32>(c.cy));
        return static_cast<usize>((a * 0x9E3779B97F4A7C15ULL) ^ (b + 0x517CC1B727220A95ULL));
    }
};

/**
 * @brief On-demand sparse chunked cellular wildfire solver with material properties,
 *        global weather wind/rainfall overlay, and active-chunk sleep scheduling.
 */
class ChunkedCellularFireSolver {
public:
    explicit ChunkedCellularFireSolver(i32 chunk_size = 16, f32 ambient_temp_c = 20.0f) noexcept
        : chunk_size_(std::clamp(chunk_size, 4, 64)), ambient_temp_c_(ambient_temp_c) {}

    [[nodiscard]] i32 ChunkSize() const noexcept { return chunk_size_; }
    [[nodiscard]] usize ChunkCount() const noexcept { return chunks_.size(); }
    [[nodiscard]] usize ActiveChunkCount() const noexcept { return active_chunks_.size(); }
    [[nodiscard]] f32 AmbientTemperature() const noexcept { return ambient_temp_c_; }

    MaterialCombustionTable& Materials() noexcept { return materials_; }
    const MaterialCombustionTable& Materials() const noexcept { return materials_; }

    void SetWeather(i8 wind_u, i8 wind_v, f32 rainfall_intensity = 0.0f, f32 ambient_temp_c = 20.0f) noexcept {
        wind_u_ = wind_u;
        wind_v_ = wind_v;
        rainfall_ = std::max(0.0f, rainfall_intensity);
        ambient_temp_c_ = ambient_temp_c;
    }

    void Clear() noexcept {
        chunks_.clear();
        active_chunks_.clear();
    }

    void SetCell(i32 x, i32 y, const CellularStatePOD& cell, u32 material_id = 0) {
        auto [coord, lx, ly] = Locate(x, y);
        auto& chunk = EnsureChunk(coord);
        const usize idx = static_cast<usize>(ly) * chunk_size_ + lx;
        chunk.read_cells[idx] = cell;
        chunk.materials[idx] = material_id;
        WakeWithNeighbors(coord, lx, ly);
    }

    bool Ignite(i32 x, i32 y, f32 temp_c, f32 fuel_kg_m2, u8 moisture, u32 material_id = 0) {
        if (!std::isfinite(temp_c) || !std::isfinite(fuel_kg_m2) || fuel_kg_m2 < 0.0f) return false;
        CellularStatePOD cell{};
        cell.temperature_packed = PackTemperature(temp_c);
        cell.fuel_biomass = static_cast<u8>(std::clamp(std::round(fuel_kg_m2 * 10.0f), 0.0f, 255.0f));
        cell.moisture = std::min<u8>(moisture, 100);
        cell.wind_u = wind_u_;
        cell.wind_v = wind_v_;
        cell.burn_flags = temp_c >= materials_.GetMaterial(material_id).ignition_temp_c ? 2 : 1;
        SetCell(x, y, cell, material_id);
        return true;
    }

    [[nodiscard]] CellularStatePOD GetCell(i32 x, i32 y) const noexcept {
        const auto [coord, lx, ly] = Locate(x, y);
        const auto it = chunks_.find(coord);
        if (it == chunks_.end()) {
            CellularStatePOD ambient{};
            ambient.temperature_packed = PackTemperature(ambient_temp_c_);
            ambient.wind_u = wind_u_;
            ambient.wind_v = wind_v_;
            return ambient;
        }
        return it->second.read_cells[static_cast<usize>(ly) * chunk_size_ + lx];
    }

    [[nodiscard]] bool Step(f32 dt) {
        if (!std::isfinite(dt) || dt <= 0.0f || dt > 1.0f) return false;
        if (active_chunks_.empty()) return true;

        std::vector<FireChunkCoord> to_step(active_chunks_.begin(), active_chunks_.end());
        std::unordered_set<FireChunkCoord, FireChunkCoordHash> next_active;

        for (const auto& coord : to_step) {
            auto it = chunks_.find(coord);
            if (it == chunks_.end()) continue;
            auto& chunk = it->second;
            bool still_hot = false;
            bool border_hot = false;
            const i32 base_x = coord.cx * chunk_size_;
            const i32 base_y = coord.cy * chunk_size_;

            for (i32 ly = 0; ly < chunk_size_; ++ly) {
                for (i32 lx = 0; lx < chunk_size_; ++lx) {
                    const usize idx = static_cast<usize>(ly) * chunk_size_ + lx;
                    CellularStatePOD curr = chunk.read_cells[idx];
                    curr.wind_u = wind_u_;
                    curr.wind_v = wind_v_;
                    if (rainfall_ > 0.0f && curr.moisture < 100) {
                        const f32 added = rainfall_ * dt * 20.0f;
                        curr.moisture = static_cast<u8>(std::min<f32>(100.0f, curr.moisture + added));
                    }

                    const auto props = materials_.GetMaterial(chunk.materials[idx]);
                    const CellularStatePOD left = GetCell(base_x + lx - 1, base_y + ly);
                    const CellularStatePOD right = GetCell(base_x + lx + 1, base_y + ly);
                    const CellularStatePOD down = GetCell(base_x + lx, base_y + ly - 1);
                    const CellularStatePOD up = GetCell(base_x + lx, base_y + ly + 1);

                    const CellularStatePOD next = StepCellFast(
                        curr, left, right, up, down, dt,
                        props.thermal_diffusivity, props.cooling_coeff,
                        ambient_temp_c_, props.ignition_temp_c, props.heat_release, props.flammable);
                    chunk.write_cells[idx] = next;

                    const f32 next_t = UnpackTemperature(next.temperature_packed);
                    if (next.burn_flags == 1 || next.burn_flags == 2 ||
                        std::abs(next_t - ambient_temp_c_) > 2.0f) {
                        still_hot = true;
                        if ((lx == 0 || lx == chunk_size_ - 1 || ly == 0 || ly == chunk_size_ - 1) &&
                            next_t > ambient_temp_c_ + 20.0f) {
                            border_hot = true;
                        }
                    }
                }
            }

            if (still_hot) {
                next_active.insert(coord);
                if (border_hot) {
                    next_active.insert({coord.cx - 1, coord.cy});
                    next_active.insert({coord.cx + 1, coord.cy});
                    next_active.insert({coord.cx, coord.cy - 1});
                    next_active.insert({coord.cx, coord.cy + 1});
                }
            }
        }

        for (const auto& coord : to_step) {
            auto it = chunks_.find(coord);
            if (it != chunks_.end()) it->second.read_cells.swap(it->second.write_cells);
        }
        for (const auto& c : next_active) static_cast<void>(EnsureChunk(c));
        active_chunks_.swap(next_active);
        return true;
    }

private:
    struct FireChunk {
        std::vector<CellularStatePOD> read_cells;
        std::vector<CellularStatePOD> write_cells;
        std::vector<u32> materials;
    };

    [[nodiscard]] std::tuple<FireChunkCoord, i32, i32> Locate(i32 x, i32 y) const noexcept {
        const i32 cx = x >= 0 ? (x / chunk_size_) : ((x - chunk_size_ + 1) / chunk_size_);
        const i32 cy = y >= 0 ? (y / chunk_size_) : ((y - chunk_size_ + 1) / chunk_size_);
        return {{cx, cy}, x - cx * chunk_size_, y - cy * chunk_size_};
    }

    FireChunk& EnsureChunk(FireChunkCoord coord) {
        auto [it, inserted] = chunks_.try_emplace(coord);
        if (inserted) {
            const usize total = static_cast<usize>(chunk_size_) * chunk_size_;
            CellularStatePOD ambient{};
            ambient.temperature_packed = PackTemperature(ambient_temp_c_);
            ambient.wind_u = wind_u_;
            ambient.wind_v = wind_v_;
            it->second.read_cells.assign(total, ambient);
            it->second.write_cells.assign(total, ambient);
            it->second.materials.assign(total, 0u);
        }
        return it->second;
    }

    void WakeWithNeighbors(FireChunkCoord coord, i32 lx, i32 ly) {
        active_chunks_.insert(coord);
        if (lx == 0) active_chunks_.insert({coord.cx - 1, coord.cy});
        if (lx == chunk_size_ - 1) active_chunks_.insert({coord.cx + 1, coord.cy});
        if (ly == 0) active_chunks_.insert({coord.cx, coord.cy - 1});
        if (ly == chunk_size_ - 1) active_chunks_.insert({coord.cx, coord.cy + 1});
    }

    i32 chunk_size_{16};
    f32 ambient_temp_c_{20.0f};
    i8 wind_u_{0};
    i8 wind_v_{0};
    f32 rainfall_{0.0f};
    MaterialCombustionTable materials_;
    std::unordered_map<FireChunkCoord, FireChunk, FireChunkCoordHash> chunks_;
    std::unordered_set<FireChunkCoord, FireChunkCoordHash> active_chunks_;
};

/**
 * @brief IWorldDriver adapter stepping ChunkedCellularFireSolver and applying thermal burn
 *        patches to entities located over active fire cells.
 */
struct WildfireDriverFieldMapping {
    u32 pos_x_field = 1;
    u32 pos_z_field = 3;
    u32 temp_field = 10;
    u32 health_field = 11;
    f32 burn_threshold_c = 120.0f;
    f32 damage_per_100c_sec = 4.0f;
};

class ChunkedWildfireDriver final : public IWorldDriver {
public:
    ChunkedWildfireDriver(ChunkedCellularFireSolver& solver, WildfireDriverFieldMapping mapping = {}) noexcept
        : solver_(solver), mapping_(mapping) {}

    [[nodiscard]] ErrorCode Initialize(const WorldDriverInitParams& params) noexcept override {
        if (!params.capability_key.empty()) capability_key_ = params.capability_key;
        priority_ = params.priority;
        initialized_ = true;
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode Step(const WorldDriverContext& ctx, WorldPatchBatch& out_batch) noexcept override {
        if (!initialized_ || !ctx.snapshot || !std::isfinite(ctx.delta_time) || ctx.delta_time <= 0.0) {
            return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        }
        try {
            const f32 dt = static_cast<f32>(ctx.delta_time);
            if (!solver_.Step(dt)) return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;

            for (const auto& [id, ent] : ctx.snapshot->entities) {
                const auto x_it = ent.fields.find(mapping_.pos_x_field);
                const auto z_it = ent.fields.find(mapping_.pos_z_field);
                if (x_it == ent.fields.end() || z_it == ent.fields.end()) continue;
                const auto* rx = std::get_if<f64>(&x_it->second.StorageValue());
                const auto* rz = std::get_if<f64>(&z_it->second.StorageValue());
                if (!rx || !rz || !std::isfinite(*rx) || !std::isfinite(*rz)) continue;
                const auto cell = solver_.GetCell(
                    static_cast<i32>(std::floor(*rx)), static_cast<i32>(std::floor(*rz)));
                const f32 temp = UnpackTemperature(cell.temperature_packed);
                if (mapping_.temp_field != 0) {
                    (void)out_batch.PushSet(id, mapping_.temp_field, kernel::PropertyValue(static_cast<f64>(temp)));
                }
                if (mapping_.health_field != 0 && temp >= mapping_.burn_threshold_c) {
                    const f64 dmg = -static_cast<f64>(
                        ((temp - mapping_.burn_threshold_c) / 100.0f) * mapping_.damage_per_100c_sec * dt);
                    if (!out_batch.PushAdd(id, mapping_.health_field, kernel::PropertyValue(dmg))) {
                        return ErrorCode::ERR_PATCH_BUFFER_OVERFLOW;
                    }
                }
            }
            return ErrorCode::SUCCESS;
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
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return "ChunkedWildfireDriver"; }

private:
    ChunkedCellularFireSolver& solver_;
    WildfireDriverFieldMapping mapping_;
    std::string capability_key_{"simulation.cellular_fire"};
    u32 priority_{100};
    bool initialized_{false};
};

} // namespace worldloom::driver
