#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace worldloom::external {

using namespace worldloom::core;

struct AoiChunkKey {
    i32 cx = 0;
    i32 cy = 0;
    i32 cz = 0;
    constexpr auto operator<=>(const AoiChunkKey&) const noexcept = default;
};

struct AoiChunkKeyHash {
    usize operator()(const AoiChunkKey& k) const noexcept {
        u64 h = static_cast<u64>(static_cast<u32>(k.cx)) * 73856093ULL;
        h ^= static_cast<u64>(static_cast<u32>(k.cy)) * 19349663ULL;
        h ^= static_cast<u64>(static_cast<u32>(k.cz)) * 83492791ULL;
        return static_cast<usize>(h);
    }
};

struct AoiChunkDiff {
    std::vector<AoiChunkKey> enter_chunks;
    std::vector<AoiChunkKey> leave_chunks;
    std::vector<AoiChunkKey> maintain_chunks;
};

struct AoiEntityVisibilityDiff {
    std::vector<kernel::PersistentIdentity> enter_entities;
    std::vector<kernel::PersistentIdentity> leave_entities;
};

/**
 * @brief Unbounded signed-chunk 2D/3D spatial Area-of-Interest (AOI) index keyed by PersistentIdentity.
 *
 * Replaces fixed 64x64 leaves, [0, 1024] world cap, and oversized inline arrays with
 * configurable chunk size, configurable 2D/3D view radius, and WorldSnapshot synchronization.
 */
class ChunkedSpatialAoiIndex {
public:
    explicit ChunkedSpatialAoiIndex(
        f32 chunk_size = 16.0f,
        bool mode_3d = true,
        i32 default_radius_xz = 2,
        i32 default_radius_y = 2
    ) noexcept
        : chunk_size_(std::max(1.0f, chunk_size)),
          mode_3d_(mode_3d),
          radius_xz_(std::max(0, default_radius_xz)),
          radius_y_(mode_3d ? std::max(0, default_radius_y) : 0) {}

    [[nodiscard]] f32 ChunkSize() const noexcept { return chunk_size_; }
    [[nodiscard]] bool Is3DMode() const noexcept { return mode_3d_; }
    [[nodiscard]] usize EntityCount() const noexcept { return entities_.size(); }
    [[nodiscard]] usize ActiveChunkCount() const noexcept { return chunks_.size(); }

    void Clear() noexcept {
        entities_.clear();
        chunks_.clear();
    }

    [[nodiscard]] AoiChunkKey PositionToChunk(float3 pos) const noexcept {
        return AoiChunkKey{
            static_cast<i32>(std::floor(pos.x / chunk_size_)),
            mode_3d_ ? static_cast<i32>(std::floor(pos.y / chunk_size_)) : 0,
            static_cast<i32>(std::floor(pos.z / chunk_size_))
        };
    }

    [[nodiscard]] static AoiChunkDiff ComputeChunkDiff(
        AoiChunkKey old_center,
        AoiChunkKey new_center,
        i32 rxz,
        i32 ry
    ) {
        AoiChunkDiff diff;
        auto in_range = [](AoiChunkKey c, AoiChunkKey center, i32 h, i32 v) noexcept {
            return std::abs(c.cx - center.cx) <= h &&
                   std::abs(c.cy - center.cy) <= v &&
                   std::abs(c.cz - center.cz) <= h;
        };
        for (i32 dy = -ry; dy <= ry; ++dy) {
            for (i32 dz = -rxz; dz <= rxz; ++dz) {
                for (i32 dx = -rxz; dx <= rxz; ++dx) {
                    const AoiChunkKey k{new_center.cx + dx, new_center.cy + dy, new_center.cz + dz};
                    if (in_range(k, old_center, rxz, ry)) diff.maintain_chunks.push_back(k);
                    else diff.enter_chunks.push_back(k);
                }
            }
        }
        for (i32 dy = -ry; dy <= ry; ++dy) {
            for (i32 dz = -rxz; dz <= rxz; ++dz) {
                for (i32 dx = -rxz; dx <= rxz; ++dx) {
                    const AoiChunkKey k{old_center.cx + dx, old_center.cy + dy, old_center.cz + dz};
                    if (!in_range(k, new_center, rxz, ry)) diff.leave_chunks.push_back(k);
                }
            }
        }
        return diff;
    }

    [[nodiscard]] AoiChunkDiff UpsertEntity(
        kernel::PersistentIdentity entity,
        float3 pos
    ) {
        if (!entity.IsValid() || !std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
            return {};
        }
        const AoiChunkKey new_chunk = PositionToChunk(pos);
        const auto it = entities_.find(entity.value);
        if (it == entities_.end()) {
            entities_.emplace(entity.value, EntityEntry{entity, pos, new_chunk});
            chunks_[new_chunk].insert(entity.value);
            AoiChunkDiff diff;
            for (i32 dy = -radius_y_; dy <= radius_y_; ++dy) {
                for (i32 dz = -radius_xz_; dz <= radius_xz_; ++dz) {
                    for (i32 dx = -radius_xz_; dx <= radius_xz_; ++dx) {
                        diff.enter_chunks.push_back({new_chunk.cx + dx, new_chunk.cy + dy, new_chunk.cz + dz});
                    }
                }
            }
            return diff;
        }
        const AoiChunkKey old_chunk = it->second.chunk;
        it->second.pos = pos;
        if (old_chunk != new_chunk) {
            RemoveFromChunk(old_chunk, entity.value);
            chunks_[new_chunk].insert(entity.value);
            it->second.chunk = new_chunk;
        }
        return ComputeChunkDiff(old_chunk, new_chunk, radius_xz_, radius_y_);
    }

    bool RemoveEntity(kernel::PersistentIdentity entity) noexcept {
        const auto it = entities_.find(entity.value);
        if (it == entities_.end()) return false;
        RemoveFromChunk(it->second.chunk, entity.value);
        entities_.erase(it);
        return true;
    }

    [[nodiscard]] std::vector<kernel::PersistentIdentity> QueryEntitiesInChunks(
        std::span<const AoiChunkKey> keys
    ) const {
        std::vector<kernel::PersistentIdentity> out;
        for (const auto& k : keys) {
            const auto it = chunks_.find(k);
            if (it == chunks_.end()) continue;
            for (const u64 id : it->second) out.push_back(kernel::PersistentIdentity{id});
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    [[nodiscard]] std::vector<kernel::PersistentIdentity> QueryEntitiesInRadius(
        float3 center,
        f32 radius
    ) const {
        std::vector<kernel::PersistentIdentity> out;
        if (!std::isfinite(radius) || radius < 0.0f) return out;
        const i32 cr = static_cast<i32>(std::ceil(radius / chunk_size_));
        const AoiChunkKey c = PositionToChunk(center);
        const f32 r2 = radius * radius;
        const i32 cy_span = mode_3d_ ? cr : 0;
        for (i32 dy = -cy_span; dy <= cy_span; ++dy) {
            for (i32 dz = -cr; dz <= cr; ++dz) {
                for (i32 dx = -cr; dx <= cr; ++dx) {
                    const auto cit = chunks_.find(AoiChunkKey{c.cx + dx, c.cy + dy, c.cz + dz});
                    if (cit == chunks_.end()) continue;
                    for (const u64 id : cit->second) {
                        const auto& ent = entities_.at(id);
                        const f32 ddx = ent.pos.x - center.x;
                        const f32 ddy = mode_3d_ ? (ent.pos.y - center.y) : 0.0f;
                        const f32 ddz = ent.pos.z - center.z;
                        if (ddx * ddx + ddy * ddy + ddz * ddz <= r2) {
                            out.push_back(ent.id);
                        }
                    }
                }
            }
        }
        return out;
    }

    [[nodiscard]] AoiEntityVisibilityDiff ComputeEntityVisibilityDiff(
        kernel::PersistentIdentity observer,
        float3 old_pos,
        float3 new_pos,
        i32 rxz,
        i32 ry = 0
    ) const {
        const AoiChunkDiff cdiff = ComputeChunkDiff(
            PositionToChunk(old_pos), PositionToChunk(new_pos), rxz, mode_3d_ ? ry : 0);
        AoiEntityVisibilityDiff vdiff;
        vdiff.enter_entities = QueryEntitiesInChunks(cdiff.enter_chunks);
        vdiff.leave_entities = QueryEntitiesInChunks(cdiff.leave_chunks);
        std::erase(vdiff.enter_entities, observer);
        std::erase(vdiff.leave_entities, observer);
        return vdiff;
    }

    void SyncFromSnapshot(
        const kernel::WorldSnapshot& snap,
        u32 field_x,
        u32 field_y,
        u32 field_z = 0
    ) {
        Clear();
        for (const auto& [id, ent] : snap.entities) {
            const auto x = ReadReal(ent, field_x);
            const auto y = ReadReal(ent, field_y);
            if (!x || !y) continue;
            const f64 z = (field_z != 0) ? ReadReal(ent, field_z).value_or(0.0) : 0.0;
            static_cast<void>(UpsertEntity(id, float3{
                static_cast<f32>(*x), static_cast<f32>(*y), static_cast<f32>(z)}));
        }
    }

private:
    struct EntityEntry {
        kernel::PersistentIdentity id{};
        float3 pos{0.0f, 0.0f, 0.0f};
        AoiChunkKey chunk{};
    };

    void RemoveFromChunk(AoiChunkKey key, u64 id) noexcept {
        const auto it = chunks_.find(key);
        if (it == chunks_.end()) return;
        it->second.erase(id);
        if (it->second.empty()) chunks_.erase(it);
    }

    [[nodiscard]] static std::optional<f64> ReadReal(const kernel::EntityState& ent, u32 fid) noexcept {
        const auto it = ent.fields.find(fid);
        if (it == ent.fields.end()) return std::nullopt;
        if (const auto* r = std::get_if<f64>(&it->second.StorageValue())) {
            return std::isfinite(*r) ? std::optional<f64>(*r) : std::nullopt;
        }
        return std::nullopt;
    }

    f32 chunk_size_{16.0f};
    bool mode_3d_{true};
    i32 radius_xz_{2};
    i32 radius_y_{2};
    std::unordered_map<u64, EntityEntry> entities_;
    std::unordered_map<AoiChunkKey, std::unordered_set<u64>, AoiChunkKeyHash> chunks_;
};

} // namespace worldloom::external
