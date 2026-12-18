#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/driver/driver_abi.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

#pragma pack(push, 1)
struct HydrologyCellPOD {
    u16 water_height_packed{0};
    i16 velocity_u_packed{0};
    i16 velocity_v_packed{0};
    u8  sediment_density{0};
    i8  bed_delta_mm{0};
};
static_assert(sizeof(HydrologyCellPOD) == 8, "HydrologyCellPOD must be exactly 8 bytes");
#pragma pack(pop)

[[nodiscard]] inline constexpr f32 UnpackWaterHeight(u16 val) noexcept {
    return static_cast<f32>(val) * 0.001f;
}

[[nodiscard]] inline constexpr u16 PackWaterHeight(f32 h_m) noexcept {
    const f32 clamped = std::clamp(h_m, 0.0f, 65.535f);
    return static_cast<u16>(clamped * 1000.0f + 0.5f);
}

[[nodiscard]] inline constexpr f32 UnpackVelocity(i16 val) noexcept {
    return static_cast<f32>(val) * 0.001f;
}

[[nodiscard]] inline constexpr i16 PackVelocity(f32 v_mps) noexcept {
    const f32 clamped = std::clamp(v_mps, -32.768f, 32.767f);
    return static_cast<i16>(clamped >= 0.0f ? clamped * 1000.0f + 0.5f : clamped * 1000.0f - 0.5f);
}

[[nodiscard]] inline constexpr f32 UnpackSediment(u8 val) noexcept {
    return static_cast<f32>(val) * 0.1f;
}

[[nodiscard]] inline constexpr u8 PackSediment(f32 sed_kg_m3) noexcept {
    const f32 clamped = std::clamp(sed_kg_m3, 0.0f, 25.5f);
    return static_cast<u8>(clamped * 10.0f + 0.5f);
}

struct HydroChunkCoord {
    i32 cx = 0;
    i32 cy = 0;
    constexpr bool operator==(const HydroChunkCoord&) const noexcept = default;
};

struct HydroChunkCoordHash {
    usize operator()(const HydroChunkCoord& c) const noexcept {
        const u64 a = static_cast<u64>(static_cast<u32>(c.cx));
        const u64 b = static_cast<u64>(static_cast<u32>(c.cy));
        return static_cast<usize>((a * 0x9E3779B97F4A7C15ULL) ^ (b + 0xBF58476D1CE4E5B9ULL));
    }
};

/**
 * @brief Sparse chunked 2D Saint-Venant Shallow Water Equation (SWE) & sediment solver
 *        with active/sleeping chunk dirty tracking.
 *
 * Replaces the fixed upfront 1024x1024 allocation with unbounded on-demand chunks
 * and border-aware sleep/wake scheduling.
 */
class ChunkedHydrologySolver {
public:
    static constexpr f32 kGravity = 9.81f;

    explicit ChunkedHydrologySolver(i32 chunk_size = 16) noexcept
        : chunk_size_(std::clamp(chunk_size, 4, 64)) {}

    [[nodiscard]] i32 ChunkSize() const noexcept { return chunk_size_; }
    [[nodiscard]] usize ChunkCount() const noexcept { return chunks_.size(); }
    [[nodiscard]] usize ActiveChunkCount() const noexcept { return active_chunks_.size(); }

    void Clear() noexcept {
        chunks_.clear();
        active_chunks_.clear();
    }

    bool SetTerrainHeight(i32 x, i32 y, f32 height_m) {
        if (!std::isfinite(height_m) || std::abs(height_m) > 1'000'000.0f) return false;
        auto [coord, lx, ly] = Locate(x, y);
        auto& chunk = EnsureChunk(coord);
        const usize idx = static_cast<usize>(ly) * chunk_size_ + lx;
        chunk.terrain[idx] = height_m;
        WakeWithNeighbors(coord, lx, ly);
        return true;
    }

    [[nodiscard]] f32 GetTerrainHeight(i32 x, i32 y) const noexcept {
        const auto [coord, lx, ly] = Locate(x, y);
        const auto it = chunks_.find(coord);
        if (it == chunks_.end()) return 0.0f;
        return it->second.terrain[static_cast<usize>(ly) * chunk_size_ + lx];
    }

    bool SetCell(i32 x, i32 y, const HydrologyCellPOD& cell) {
        auto [coord, lx, ly] = Locate(x, y);
        auto& chunk = EnsureChunk(coord);
        chunk.read_cells[static_cast<usize>(ly) * chunk_size_ + lx] = cell;
        WakeWithNeighbors(coord, lx, ly);
        return true;
    }

    [[nodiscard]] HydrologyCellPOD GetCell(i32 x, i32 y) const noexcept {
        const auto [coord, lx, ly] = Locate(x, y);
        const auto it = chunks_.find(coord);
        if (it == chunks_.end()) return HydrologyCellPOD{};
        return it->second.read_cells[static_cast<usize>(ly) * chunk_size_ + lx];
    }

    [[nodiscard]] bool Step(f32 dt) {
        if (!std::isfinite(dt) || dt <= 0.0f || dt > 1.0f) return false;
        if (active_chunks_.empty()) return true;

        std::vector<HydroChunkCoord> to_step(active_chunks_.begin(), active_chunks_.end());
        std::unordered_set<HydroChunkCoord, HydroChunkCoordHash> next_active;

        for (const auto& coord : to_step) {
            auto it = chunks_.find(coord);
            if (it == chunks_.end()) continue;
            auto& chunk = it->second;
            bool changed = false;
            bool border_touched = false;

            const i32 base_x = coord.cx * chunk_size_;
            const i32 base_y = coord.cy * chunk_size_;
            for (i32 ly = 0; ly < chunk_size_; ++ly) {
                for (i32 lx = 0; lx < chunk_size_; ++lx) {
                    const usize idx = static_cast<usize>(ly) * chunk_size_ + lx;
                    const HydrologyCellPOD curr = chunk.read_cells[idx];
                    const HydrologyCellPOD left = GetCell(base_x + lx - 1, base_y + ly);
                    const HydrologyCellPOD right = GetCell(base_x + lx + 1, base_y + ly);
                    const HydrologyCellPOD down = GetCell(base_x + lx, base_y + ly - 1);
                    const HydrologyCellPOD up = GetCell(base_x + lx, base_y + ly + 1);

                    if (curr.water_height_packed == 0 &&
                        left.water_height_packed == 0 && right.water_height_packed == 0 &&
                        down.water_height_packed == 0 && up.water_height_packed == 0) {
                        chunk.write_cells[idx] = curr;
                        continue;
                    }

                    const double z_c = chunk.terrain[idx];
                    const double h_c = UnpackWaterHeight(curr.water_height_packed);
                    const double eta_l = GetTerrainHeight(base_x + lx - 1, base_y + ly) + UnpackWaterHeight(left.water_height_packed);
                    const double eta_r = GetTerrainHeight(base_x + lx + 1, base_y + ly) + UnpackWaterHeight(right.water_height_packed);
                    const double eta_d = GetTerrainHeight(base_x + lx, base_y + ly - 1) + UnpackWaterHeight(down.water_height_packed);
                    const double eta_u = GetTerrainHeight(base_x + lx, base_y + ly + 1) + UnpackWaterHeight(up.water_height_packed);

                    const double u_c = UnpackVelocity(curr.velocity_u_packed);
                    const double v_c = UnpackVelocity(curr.velocity_v_packed);
                    const double u_next = std::clamp(
                        (u_c - kGravity * (eta_r - eta_l) * 0.5 * dt) * 0.96, -20.0, 20.0);
                    const double v_next = std::clamp(
                        (v_c - kGravity * (eta_u - eta_d) * 0.5 * dt) * 0.96, -20.0, 20.0);

                    const double flux_l = UnpackWaterHeight(left.water_height_packed) * UnpackVelocity(left.velocity_u_packed);
                    const double flux_r = UnpackWaterHeight(right.water_height_packed) * UnpackVelocity(right.velocity_u_packed);
                    const double flux_d = UnpackWaterHeight(down.water_height_packed) * UnpackVelocity(down.velocity_v_packed);
                    const double flux_u = UnpackWaterHeight(up.water_height_packed) * UnpackVelocity(up.velocity_v_packed);
                    const double dh_div = -0.5 * ((flux_r - flux_l) + (flux_u - flux_d)) * dt;

                    // Gravity relaxation equalization prevents checkerboard trapping
                    const double neighbor_avg_eta = 0.25 * (eta_l + eta_r + eta_d + eta_u);
                    const double h_eq = std::max(0.0, neighbor_avg_eta - z_c);
                    const double h_next = std::max(0.0, h_c + dh_div + 0.12 * (h_eq - h_c) * std::min(1.0, static_cast<double>(dt) * 10.0));

                    HydrologyCellPOD next{};
                    next.water_height_packed = PackWaterHeight(static_cast<f32>(h_next));
                    next.velocity_u_packed = (h_next > 0.001) ? PackVelocity(static_cast<f32>(u_next)) : 0;
                    next.velocity_v_packed = (h_next > 0.001) ? PackVelocity(static_cast<f32>(v_next)) : 0;
                    next.sediment_density = curr.sediment_density;
                    next.bed_delta_mm = curr.bed_delta_mm;

                    chunk.write_cells[idx] = next;
                    if (next.water_height_packed != curr.water_height_packed ||
                        std::abs(next.velocity_u_packed - curr.velocity_u_packed) > 2 ||
                        std::abs(next.velocity_v_packed - curr.velocity_v_packed) > 2) {
                        changed = true;
                        if (lx == 0 || lx == chunk_size_ - 1 || ly == 0 || ly == chunk_size_ - 1) {
                            border_touched = true;
                        }
                    }
                }
            }

            if (changed) {
                next_active.insert(coord);
                if (border_touched) {
                    next_active.insert({coord.cx - 1, coord.cy});
                    next_active.insert({coord.cx + 1, coord.cy});
                    next_active.insert({coord.cx, coord.cy - 1});
                    next_active.insert({coord.cx, coord.cy + 1});
                }
            }
        }

        // Ensure border wake targets exist before swapping
        for (const auto& coord : to_step) {
            auto it = chunks_.find(coord);
            if (it != chunks_.end()) {
                it->second.read_cells.swap(it->second.write_cells);
            }
        }
        for (const auto& c : next_active) {
            static_cast<void>(EnsureChunk(c));
        }
        active_chunks_.swap(next_active);
        return true;
    }

private:
    struct ChunkData {
        std::vector<HydrologyCellPOD> read_cells;
        std::vector<HydrologyCellPOD> write_cells;
        std::vector<f32> terrain;
    };

    [[nodiscard]] std::tuple<HydroChunkCoord, i32, i32> Locate(i32 x, i32 y) const noexcept {
        const i32 cx = x >= 0 ? (x / chunk_size_) : ((x - chunk_size_ + 1) / chunk_size_);
        const i32 cy = y >= 0 ? (y / chunk_size_) : ((y - chunk_size_ + 1) / chunk_size_);
        return {{cx, cy}, x - cx * chunk_size_, y - cy * chunk_size_};
    }

    ChunkData& EnsureChunk(HydroChunkCoord coord) {
        auto [it, inserted] = chunks_.try_emplace(coord);
        if (inserted) {
            const usize total = static_cast<usize>(chunk_size_) * chunk_size_;
            it->second.read_cells.resize(total);
            it->second.write_cells.resize(total);
            it->second.terrain.assign(total, 0.0f);
        }
        return it->second;
    }

    void WakeWithNeighbors(HydroChunkCoord coord, i32 lx, i32 ly) {
        active_chunks_.insert(coord);
        if (lx == 0) active_chunks_.insert({coord.cx - 1, coord.cy});
        if (lx == chunk_size_ - 1) active_chunks_.insert({coord.cx + 1, coord.cy});
        if (ly == 0) active_chunks_.insert({coord.cx, coord.cy - 1});
        if (ly == chunk_size_ - 1) active_chunks_.insert({coord.cx, coord.cy + 1});
    }

    i32 chunk_size_{16};
    std::unordered_map<HydroChunkCoord, ChunkData, HydroChunkCoordHash> chunks_;
    std::unordered_set<HydroChunkCoord, HydroChunkCoordHash> active_chunks_;
};

// ============================================================================
// Discrete 3D/2D Multi-Fluid & Solid-Reaction Frontier Solver
// ============================================================================

struct VoxelFluidKey {
    i32 x = 0;
    i32 y = 0;
    i32 z = 0;
    constexpr bool operator==(const VoxelFluidKey&) const noexcept = default;
};

struct VoxelFluidKeyHash {
    usize operator()(const VoxelFluidKey& k) const noexcept {
        u64 h = static_cast<u64>(static_cast<u32>(k.x)) * 73856093ULL;
        h ^= static_cast<u64>(static_cast<u32>(k.y)) * 19349663ULL;
        h ^= static_cast<u64>(static_cast<u32>(k.z)) * 83492791ULL;
        return static_cast<usize>(h);
    }
};

struct FluidCell {
    u16 fluid_id = 0; // 0 = empty
    u8  level = 0;    // 0..max_level (max_level = source)
};

struct FluidTypeDef {
    u16 fluid_id = 1;
    u8  max_level = 8;
    u8  spread_decay = 1;
    u32 tick_interval = 1;
    bool infinite_source_pair = false;
};

struct FluidInteractionRule {
    u16 fluid_a = 0;
    u16 fluid_b = 0;
    u32 resulting_solid_block_id = 0;
    bool consumes_a = true;
    bool consumes_b = true;
};

/**
 * @brief Frontier-driven multi-fluid cellular solver for 3D caves (water/lava) and
 *        2D strata (water/lava/honey/shimmer) with programmable solid-block reactions.
 */
class ChunkedVoxelFluidSolver {
public:
    using SolidQueryFn = std::function<bool(i32 x, i32 y, i32 z)>;
    using SolidPlaceFn = std::function<void(i32 x, i32 y, i32 z, u32 block_id)>;

    explicit ChunkedVoxelFluidSolver(bool is_3d = true) noexcept : is_3d_(is_3d) {}

    void RegisterFluidType(FluidTypeDef def) {
        if (def.fluid_id != 0 && def.max_level > 0) {
            types_[def.fluid_id] = def;
        }
    }

    void RegisterInteractionRule(FluidInteractionRule rule) {
        rules_.push_back(rule);
    }

    void SetSolidQuery(SolidQueryFn fn) { is_solid_ = std::move(fn); }
    void SetSolidPlace(SolidPlaceFn fn) { place_solid_ = std::move(fn); }

    void SetFluid(i32 x, i32 y, i32 z, u16 fluid_id, u8 level) {
        const VoxelFluidKey key{x, y, is_3d_ ? z : 0};
        if (fluid_id == 0 || level == 0) {
            cells_.erase(key);
        } else {
            cells_[key] = FluidCell{fluid_id, level};
        }
        ScheduleWithNeighbors(key);
    }

    [[nodiscard]] FluidCell GetFluid(i32 x, i32 y, i32 z) const noexcept {
        const auto it = cells_.find(VoxelFluidKey{x, y, is_3d_ ? z : 0});
        return it == cells_.end() ? FluidCell{} : it->second;
    }

    [[nodiscard]] usize ActiveFrontierSize() const noexcept { return frontier_.size(); }
    [[nodiscard]] usize FluidCellCount() const noexcept { return cells_.size(); }

    usize StepFrontier(u64 tick_number, usize max_updates = 2048) {
        if (frontier_.empty() || max_updates == 0) return 0;

        std::vector<VoxelFluidKey> batch;
        batch.reserve(std::min(max_updates, frontier_.size()));
        while (!frontier_.empty() && batch.size() < max_updates) {
            const auto k = frontier_.front();
            frontier_.pop();
            in_frontier_.erase(k);
            batch.push_back(k);
        }

        usize processed = 0;
        for (const auto& k : batch) {
            ++processed;
            if (is_solid_ && is_solid_(k.x, k.y, k.z)) {
                cells_.erase(k);
                continue;
            }
            const auto cell = GetFluid(k.x, k.y, k.z);
            if (cell.fluid_id == 0 || cell.level == 0) continue;
            const auto type_it = types_.find(cell.fluid_id);
            const FluidTypeDef def = type_it != types_.end() ? type_it->second : FluidTypeDef{cell.fluid_id, 8, 1, 1, false};
            if (def.tick_interval > 1 && (tick_number % def.tick_interval) != 0) {
                ScheduleKey(k);
                continue;
            }

            // 1. Try flowing downward (Y - 1)
            const VoxelFluidKey below{k.x, k.y - 1, k.z};
            if (!(is_solid_ && is_solid_(below.x, below.y, below.z))) {
                const auto bcell = GetFluid(below.x, below.y, below.z);
                if (TryInteract(k, cell, below, bcell)) continue;
                if (bcell.fluid_id == 0 || (bcell.fluid_id == cell.fluid_id && bcell.level < cell.level)) {
                    const u8 flow_lvl = static_cast<u8>(std::max<int>(1, static_cast<int>(def.max_level) - 1));
                    SetFluid(below.x, below.y, below.z, cell.fluid_id, std::max(flow_lvl, cell.level));
                    continue;
                }
            }

            // 2. Spread laterally
            if (cell.level <= def.spread_decay) continue;
            const u8 next_lvl = static_cast<u8>(cell.level - def.spread_decay);
            const std::vector<VoxelFluidKey> dirs = is_3d_
                ? std::vector<VoxelFluidKey>{{k.x + 1, k.y, k.z}, {k.x - 1, k.y, k.z}, {k.x, k.y, k.z + 1}, {k.x, k.y, k.z - 1}}
                : std::vector<VoxelFluidKey>{{k.x + 1, k.y, k.z}, {k.x - 1, k.y, k.z}};

            u32 adjacent_sources = 0;
            for (const auto& nb : dirs) {
                if (is_solid_ && is_solid_(nb.x, nb.y, nb.z)) continue;
                const auto ncell = GetFluid(nb.x, nb.y, nb.z);
                if (ncell.fluid_id == cell.fluid_id && ncell.level >= def.max_level) ++adjacent_sources;
                if (TryInteract(k, cell, nb, ncell)) break;
                if (ncell.fluid_id == 0 || (ncell.fluid_id == cell.fluid_id && ncell.level < next_lvl)) {
                    SetFluid(nb.x, nb.y, nb.z, cell.fluid_id, next_lvl);
                }
            }
            if (def.infinite_source_pair && adjacent_sources >= 2 && cell.level < def.max_level) {
                SetFluid(k.x, k.y, k.z, cell.fluid_id, def.max_level);
            }
        }
        return processed;
    }

private:
    bool TryInteract(
        const VoxelFluidKey& a_key,
        const FluidCell& a_cell,
        const VoxelFluidKey& b_key,
        const FluidCell& b_cell
    ) {
        if (b_cell.fluid_id == 0 || b_cell.fluid_id == a_cell.fluid_id) return false;
        for (const auto& r : rules_) {
            const bool fwd = (r.fluid_a == a_cell.fluid_id && r.fluid_b == b_cell.fluid_id);
            const bool rev = (r.fluid_b == a_cell.fluid_id && r.fluid_a == b_cell.fluid_id);
            if (!fwd && !rev) continue;
            const bool rm_a = fwd ? r.consumes_a : r.consumes_b;
            const bool rm_b = fwd ? r.consumes_b : r.consumes_a;
            if (rm_b) SetFluid(b_key.x, b_key.y, b_key.z, 0, 0);
            if (rm_a) SetFluid(a_key.x, a_key.y, a_key.z, 0, 0);
            if (place_solid_ && r.resulting_solid_block_id != 0) {
                place_solid_(b_key.x, b_key.y, b_key.z, r.resulting_solid_block_id);
            }
            return true;
        }
        return false;
    }

    void ScheduleKey(const VoxelFluidKey& k) {
        if (in_frontier_.insert(k).second) frontier_.push(k);
    }

    void ScheduleWithNeighbors(const VoxelFluidKey& k) {
        ScheduleKey(k);
        ScheduleKey({k.x + 1, k.y, k.z});
        ScheduleKey({k.x - 1, k.y, k.z});
        ScheduleKey({k.x, k.y + 1, k.z});
        ScheduleKey({k.x, k.y - 1, k.z});
        if (is_3d_) {
            ScheduleKey({k.x, k.y, k.z + 1});
            ScheduleKey({k.x, k.y, k.z - 1});
        }
    }

    bool is_3d_{true};
    std::unordered_map<u16, FluidTypeDef> types_;
    std::vector<FluidInteractionRule> rules_;
    std::unordered_map<VoxelFluidKey, FluidCell, VoxelFluidKeyHash> cells_;
    std::queue<VoxelFluidKey> frontier_;
    std::unordered_set<VoxelFluidKey, VoxelFluidKeyHash> in_frontier_;
    SolidQueryFn is_solid_;
    SolidPlaceFn place_solid_;
};

} // namespace worldloom::driver
