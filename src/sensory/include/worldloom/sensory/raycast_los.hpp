#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/driver/cellular_wildfire.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace worldloom::sensory {

using namespace worldloom::core;

enum RaycastLOSFlags : u16 {
    LOS_FLAG_NONE          = 0x0000,
    LOS_FLAG_IGNORE_SMOKE  = 0x0001,
    LOS_FLAG_PENETRATE_FOG = 0x0002
};

enum BlockingGeometryType : u8 {
    BLOCKING_NONE  = 0x00,
    BLOCKING_SOLID = 0x01,
    BLOCKING_SMOKE = 0x02
};

struct Ray2D {
    float2 origin{0.0f, 0.0f};
    float2 dir{1.0f, 0.0f};
    float2 inv_dir{1.0f, 1e9f};
    f32 max_dist{100.0f};

    Ray2D() noexcept = default;
    Ray2D(f32 ox, f32 oy, f32 dx, f32 dy, f32 max_d) noexcept {
        origin = {ox, oy};
        const f32 len = std::sqrt(dx * dx + dy * dy);
        if (len > 1e-6f) {
            dir = {dx / len, dy / len};
        } else {
            dir = {1.0f, 0.0f};
        }
        inv_dir.x = (std::abs(dir.x) > 1e-6f) ? (1.0f / dir.x) : (dir.x >= 0.0f ? 1e9f : -1e9f);
        inv_dir.y = (std::abs(dir.y) > 1e-6f) ? (1.0f / dir.y) : (dir.y >= 0.0f ? 1e9f : -1e9f);
        max_dist = max_d;
    }
};

struct Ray3D {
    float3 origin{0.0f, 0.0f, 0.0f};
    float3 dir{1.0f, 0.0f, 0.0f};
    float3 inv_dir{1.0f, 1e9f, 1e9f};
    f32 max_dist{100.0f};

    Ray3D() noexcept = default;
    Ray3D(float3 o, float3 d, f32 max_d) noexcept {
        origin = o;
        const f32 len = Length(d);
        if (len > 1e-6f) dir = d / len;
        else dir = {1.0f, 0.0f, 0.0f};
        inv_dir.x = (std::abs(dir.x) > 1e-6f) ? (1.0f / dir.x) : (dir.x >= 0.0f ? 1e9f : -1e9f);
        inv_dir.y = (std::abs(dir.y) > 1e-6f) ? (1.0f / dir.y) : (dir.y >= 0.0f ? 1e9f : -1e9f);
        inv_dir.z = (std::abs(dir.z) > 1e-6f) ? (1.0f / dir.z) : (dir.z >= 0.0f ? 1e9f : -1e9f);
        max_dist = max_d;
    }
};

struct AABB2D {
    float2 min_pt{0.0f, 0.0f};
    float2 max_pt{0.0f, 0.0f};
    kernel::PersistentIdentity entity{};
};

struct AABB3D {
    float3 min_pt{0.0f, 0.0f, 0.0f};
    float3 max_pt{0.0f, 0.0f, 0.0f};
    kernel::PersistentIdentity entity{};
};

[[nodiscard]] inline bool RayIntersectAABB(
    const Ray2D& ray,
    const AABB2D& aabb,
    f32& out_t_near
) noexcept {
    const f32 tx1 = (aabb.min_pt.x - ray.origin.x) * ray.inv_dir.x;
    const f32 tx2 = (aabb.max_pt.x - ray.origin.x) * ray.inv_dir.x;
    f32 tmin = std::min(tx1, tx2);
    f32 tmax = std::max(tx1, tx2);

    const f32 ty1 = (aabb.min_pt.y - ray.origin.y) * ray.inv_dir.y;
    const f32 ty2 = (aabb.max_pt.y - ray.origin.y) * ray.inv_dir.y;
    tmin = std::max(tmin, std::min(ty1, ty2));
    tmax = std::min(tmax, std::max(ty1, ty2));

    if (tmax >= std::max(0.0f, tmin) && tmin <= ray.max_dist) {
        out_t_near = std::max(0.0f, tmin);
        return true;
    }
    return false;
}

[[nodiscard]] inline bool RayIntersectAABB3D(
    const Ray3D& ray,
    const AABB3D& aabb,
    f32& out_t_near
) noexcept {
    const f32 tx1 = (aabb.min_pt.x - ray.origin.x) * ray.inv_dir.x;
    const f32 tx2 = (aabb.max_pt.x - ray.origin.x) * ray.inv_dir.x;
    f32 tmin = std::min(tx1, tx2);
    f32 tmax = std::max(tx1, tx2);

    const f32 ty1 = (aabb.min_pt.y - ray.origin.y) * ray.inv_dir.y;
    const f32 ty2 = (aabb.max_pt.y - ray.origin.y) * ray.inv_dir.y;
    tmin = std::max(tmin, std::min(ty1, ty2));
    tmax = std::min(tmax, std::max(ty1, ty2));

    const f32 tz1 = (aabb.min_pt.z - ray.origin.z) * ray.inv_dir.z;
    const f32 tz2 = (aabb.max_pt.z - ray.origin.z) * ray.inv_dir.z;
    tmin = std::max(tmin, std::min(tz1, tz2));
    tmax = std::min(tmax, std::max(tz1, tz2));

    if (tmax >= std::max(0.0f, tmin) && tmin <= ray.max_dist) {
        out_t_near = std::max(0.0f, tmin);
        return true;
    }
    return false;
}

struct BVHHitResult {
    bool hit{false};
    f32 distance{0.0f};
    kernel::PersistentIdentity blocking_entity{};
};

/**
 * @brief Heap-backed dynamic 2D BVH over unlimited AABB2D entries keyed by PersistentIdentity.
 */
class SpatialBVH2D {
public:
    void Clear() noexcept {
        aabbs_.clear();
        nodes_.clear();
    }

    [[nodiscard]] bool InsertAABB(const AABB2D& box) {
        if (!std::isfinite(box.min_pt.x) || !std::isfinite(box.min_pt.y) ||
            !std::isfinite(box.max_pt.x) || !std::isfinite(box.max_pt.y)) {
            return false;
        }
        aabbs_.push_back(box);
        return true;
    }

    void Build() {
        nodes_.clear();
        if (aabbs_.empty()) return;
        std::vector<u32> indices(aabbs_.size());
        for (u32 i = 0; i < aabbs_.size(); ++i) indices[i] = i;
        nodes_.reserve(aabbs_.size() * 2);
        static_cast<void>(BuildRecursive(indices, 0, static_cast<u32>(indices.size())));
    }

    [[nodiscard]] BVHHitResult RaycastFirstHit(const Ray2D& ray) const noexcept {
        BVHHitResult res;
        if (nodes_.empty()) return res;
        f32 closest = ray.max_dist;
        std::vector<u32> stack;
        stack.reserve(32);
        stack.push_back(0);
        while (!stack.empty()) {
            const u32 idx = stack.back();
            stack.pop_back();
            const auto& node = nodes_[idx];
            f32 t = 0.0f;
            if (!RayIntersectAABB(ray, node.bounds, t) || t > closest) continue;
            if (node.is_leaf) {
                const auto& box = aabbs_[node.aabb_index];
                if (t <= closest) {
                    closest = t;
                    res.hit = true;
                    res.distance = t;
                    res.blocking_entity = box.entity;
                }
            } else {
                if (node.left != UINT32_MAX) stack.push_back(node.left);
                if (node.right != UINT32_MAX) stack.push_back(node.right);
            }
        }
        return res;
    }

    [[nodiscard]] usize ObstacleCount() const noexcept { return aabbs_.size(); }

private:
    struct Node {
        AABB2D bounds;
        u32 left{UINT32_MAX};
        u32 right{UINT32_MAX};
        u32 aabb_index{UINT32_MAX};
        bool is_leaf{false};
    };

    u32 BuildRecursive(std::vector<u32>& idx, u32 begin, u32 end) {
        const u32 node_id = static_cast<u32>(nodes_.size());
        nodes_.push_back({});
        AABB2D box = aabbs_[idx[begin]];
        for (u32 i = begin + 1; i < end; ++i) {
            const auto& b = aabbs_[idx[i]];
            box.min_pt.x = std::min(box.min_pt.x, b.min_pt.x);
            box.min_pt.y = std::min(box.min_pt.y, b.min_pt.y);
            box.max_pt.x = std::max(box.max_pt.x, b.max_pt.x);
            box.max_pt.y = std::max(box.max_pt.y, b.max_pt.y);
        }
        if (end - begin == 1) {
            nodes_[node_id].bounds = box;
            nodes_[node_id].aabb_index = idx[begin];
            nodes_[node_id].is_leaf = true;
            return node_id;
        }
        const f32 span_x = box.max_pt.x - box.min_pt.x;
        const f32 span_y = box.max_pt.y - box.min_pt.y;
        const bool split_x = span_x >= span_y;
        const u32 mid = begin + (end - begin) / 2;
        std::nth_element(idx.begin() + begin, idx.begin() + mid, idx.begin() + end,
            [&](u32 a, u32 b) {
                const auto& ba = aabbs_[a];
                const auto& bb = aabbs_[b];
                return split_x
                    ? (ba.min_pt.x + ba.max_pt.x) < (bb.min_pt.x + bb.max_pt.x)
                    : (ba.min_pt.y + ba.max_pt.y) < (bb.min_pt.y + bb.max_pt.y);
            });
        const u32 left = BuildRecursive(idx, begin, mid);
        const u32 right = BuildRecursive(idx, mid, end);
        nodes_[node_id].bounds = box;
        nodes_[node_id].left = left;
        nodes_[node_id].right = right;
        return node_id;
    }

    std::vector<AABB2D> aabbs_;
    std::vector<Node> nodes_;
};

/**
 * @brief Heap-backed dynamic 3D BVH keyed by PersistentIdentity.
 */
class SpatialBVH3D {
public:
    void Clear() noexcept {
        aabbs_.clear();
        nodes_.clear();
    }

    [[nodiscard]] bool InsertAABB(const AABB3D& box) {
        if (!std::isfinite(box.min_pt.x) || !std::isfinite(box.min_pt.y) || !std::isfinite(box.min_pt.z) ||
            !std::isfinite(box.max_pt.x) || !std::isfinite(box.max_pt.y) || !std::isfinite(box.max_pt.z)) {
            return false;
        }
        aabbs_.push_back(box);
        return true;
    }

    void Build() {
        nodes_.clear();
        if (aabbs_.empty()) return;
        std::vector<u32> indices(aabbs_.size());
        for (u32 i = 0; i < aabbs_.size(); ++i) indices[i] = i;
        nodes_.reserve(aabbs_.size() * 2);
        static_cast<void>(BuildRecursive(indices, 0, static_cast<u32>(indices.size())));
    }

    [[nodiscard]] BVHHitResult RaycastFirstHit(const Ray3D& ray) const noexcept {
        BVHHitResult res;
        if (nodes_.empty()) return res;
        f32 closest = ray.max_dist;
        std::vector<u32> stack;
        stack.reserve(32);
        stack.push_back(0);
        while (!stack.empty()) {
            const u32 idx = stack.back();
            stack.pop_back();
            const auto& node = nodes_[idx];
            f32 t = 0.0f;
            if (!RayIntersectAABB3D(ray, node.bounds, t) || t > closest) continue;
            if (node.is_leaf) {
                if (t <= closest) {
                    closest = t;
                    res.hit = true;
                    res.distance = t;
                    res.blocking_entity = aabbs_[node.aabb_index].entity;
                }
            } else {
                if (node.left != UINT32_MAX) stack.push_back(node.left);
                if (node.right != UINT32_MAX) stack.push_back(node.right);
            }
        }
        return res;
    }

    [[nodiscard]] usize ObstacleCount() const noexcept { return aabbs_.size(); }

private:
    struct Node {
        AABB3D bounds;
        u32 left{UINT32_MAX};
        u32 right{UINT32_MAX};
        u32 aabb_index{UINT32_MAX};
        bool is_leaf{false};
    };

    u32 BuildRecursive(std::vector<u32>& idx, u32 begin, u32 end) {
        const u32 node_id = static_cast<u32>(nodes_.size());
        nodes_.push_back({});
        AABB3D box = aabbs_[idx[begin]];
        for (u32 i = begin + 1; i < end; ++i) {
            const auto& b = aabbs_[idx[i]];
            box.min_pt.x = std::min(box.min_pt.x, b.min_pt.x);
            box.min_pt.y = std::min(box.min_pt.y, b.min_pt.y);
            box.min_pt.z = std::min(box.min_pt.z, b.min_pt.z);
            box.max_pt.x = std::max(box.max_pt.x, b.max_pt.x);
            box.max_pt.y = std::max(box.max_pt.y, b.max_pt.y);
            box.max_pt.z = std::max(box.max_pt.z, b.max_pt.z);
        }
        if (end - begin == 1) {
            nodes_[node_id].bounds = box;
            nodes_[node_id].aabb_index = idx[begin];
            nodes_[node_id].is_leaf = true;
            return node_id;
        }
        const f32 sx = box.max_pt.x - box.min_pt.x;
        const f32 sy = box.max_pt.y - box.min_pt.y;
        const f32 sz = box.max_pt.z - box.min_pt.z;
        const int axis = (sx >= sy && sx >= sz) ? 0 : (sy >= sz ? 1 : 2);
        const u32 mid = begin + (end - begin) / 2;
        std::nth_element(idx.begin() + begin, idx.begin() + mid, idx.begin() + end,
            [&](u32 a, u32 b) {
                const auto& ba = aabbs_[a];
                const auto& bb = aabbs_[b];
                if (axis == 0) return (ba.min_pt.x + ba.max_pt.x) < (bb.min_pt.x + bb.max_pt.x);
                if (axis == 1) return (ba.min_pt.y + ba.max_pt.y) < (bb.min_pt.y + bb.max_pt.y);
                return (ba.min_pt.z + ba.max_pt.z) < (bb.min_pt.z + bb.max_pt.z);
            });
        const u32 left = BuildRecursive(idx, begin, mid);
        const u32 right = BuildRecursive(idx, mid, end);
        nodes_[node_id].bounds = box;
        nodes_[node_id].left = left;
        nodes_[node_id].right = right;
        return node_id;
    }

    std::vector<AABB3D> aabbs_;
    std::vector<Node> nodes_;
};

// ============================================================================
// Amanatides-Woo 3D Voxel & 2D Tile Exact DDA Raycasters + Chunked Smoke Extinction
// ============================================================================

struct VoxelRaycastHit3D {
    bool hit{false};
    i32 voxel_x{0}, voxel_y{0}, voxel_z{0};
    i32 prev_x{0}, prev_y{0}, prev_z{0};
    i32 normal_x{0}, normal_y{0}, normal_z{0};
    f32 distance{0.0f};
    float3 hit_point{0.0f, 0.0f, 0.0f};
};

using VoxelSolidPredicate3D = std::function<bool(i32 x, i32 y, i32 z)>;
using TileSolidPredicate2D = std::function<bool(i32 x, i32 y)>;

[[nodiscard]] inline VoxelRaycastHit3D VoxelRaycast3D(
    float3 origin,
    float3 dir,
    f32 max_dist,
    const VoxelSolidPredicate3D& is_solid
) {
    VoxelRaycastHit3D out;
    if (!is_solid || !std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
        !std::isfinite(dir.x) || !std::isfinite(dir.y) || !std::isfinite(dir.z) ||
        !std::isfinite(max_dist) || max_dist <= 0.0f) {
        return out;
    }
    const f32 len = Length(dir);
    if (len <= 1e-7f) return out;
    const float3 d = dir / len;

    i32 x = static_cast<i32>(std::floor(origin.x));
    i32 y = static_cast<i32>(std::floor(origin.y));
    i32 z = static_cast<i32>(std::floor(origin.z));
    i32 px = x, py = y, pz = z;

    if (is_solid(x, y, z)) {
        out.hit = true;
        out.voxel_x = x; out.voxel_y = y; out.voxel_z = z;
        out.prev_x = x; out.prev_y = y; out.prev_z = z;
        out.hit_point = origin;
        return out;
    }

    const i32 step_x = d.x > 0.0f ? 1 : (d.x < 0.0f ? -1 : 0);
    const i32 step_y = d.y > 0.0f ? 1 : (d.y < 0.0f ? -1 : 0);
    const i32 step_z = d.z > 0.0f ? 1 : (d.z < 0.0f ? -1 : 0);

    const f32 inf = std::numeric_limits<f32>::infinity();
    const f32 t_delta_x = step_x != 0 ? std::abs(1.0f / d.x) : inf;
    const f32 t_delta_y = step_y != 0 ? std::abs(1.0f / d.y) : inf;
    const f32 t_delta_z = step_z != 0 ? std::abs(1.0f / d.z) : inf;

    auto init_tmax = [](f32 o, f32 c, i32 cell, i32 step) -> f32 {
        if (step == 0) return std::numeric_limits<f32>::infinity();
        const f32 border = static_cast<f32>(step > 0 ? (cell + 1) : cell);
        return (border - o) / c;
    };
    f32 t_max_x = init_tmax(origin.x, d.x, x, step_x);
    f32 t_max_y = init_tmax(origin.y, d.y, y, step_y);
    f32 t_max_z = init_tmax(origin.z, d.z, z, step_z);

    f32 dist = 0.0f;
    i32 nx = 0, ny = 0, nz = 0;
    const u32 max_steps = static_cast<u32>(std::ceil(max_dist * 4.0f)) + 8;
    for (u32 s = 0; s < max_steps; ++s) {
        px = x; py = y; pz = z;
        if (t_max_x <= t_max_y && t_max_x <= t_max_z) {
            dist = t_max_x;
            t_max_x += t_delta_x;
            x += step_x;
            nx = -step_x; ny = 0; nz = 0;
        } else if (t_max_y <= t_max_z) {
            dist = t_max_y;
            t_max_y += t_delta_y;
            y += step_y;
            nx = 0; ny = -step_y; nz = 0;
        } else {
            dist = t_max_z;
            t_max_z += t_delta_z;
            z += step_z;
            nx = 0; ny = 0; nz = -step_z;
        }
        if (dist > max_dist) break;
        if (is_solid(x, y, z)) {
            out.hit = true;
            out.voxel_x = x; out.voxel_y = y; out.voxel_z = z;
            out.prev_x = px; out.prev_y = py; out.prev_z = pz;
            out.normal_x = nx; out.normal_y = ny; out.normal_z = nz;
            out.distance = dist;
            out.hit_point = origin + d * dist;
            return out;
        }
    }
    return out;
}

struct TileRaycastHit2D {
    bool hit{false};
    i32 tile_x{0}, tile_y{0};
    i32 prev_x{0}, prev_y{0};
    i32 normal_x{0}, normal_y{0};
    f32 distance{0.0f};
    float2 hit_point{0.0f, 0.0f};
};

[[nodiscard]] inline TileRaycastHit2D TileRaycast2D(
    float2 origin,
    float2 dir,
    f32 max_dist,
    const TileSolidPredicate2D& is_solid
) {
    TileRaycastHit2D out;
    const auto hit3 = VoxelRaycast3D(
        float3{origin.x, origin.y, 0.5f},
        float3{dir.x, dir.y, 0.0f},
        max_dist,
        [&](i32 x, i32 y, i32) { return is_solid && is_solid(x, y); });
    if (hit3.hit) {
        out.hit = true;
        out.tile_x = hit3.voxel_x; out.tile_y = hit3.voxel_y;
        out.prev_x = hit3.prev_x; out.prev_y = hit3.prev_y;
        out.normal_x = hit3.normal_x; out.normal_y = hit3.normal_y;
        out.distance = hit3.distance;
        out.hit_point = {hit3.hit_point.x, hit3.hit_point.y};
    }
    return out;
}

/**
 * @brief Exact 2D DDA Beer-Lambert smoke extinction marcher over ChunkedCellularFireSolver.
 */
[[nodiscard]] inline f32 RayMarchChunkedSmokeExtinction(
    float2 origin,
    float2 target,
    const driver::ChunkedCellularFireSolver& fire_solver,
    f32 max_distance,
    f32& out_optical_depth,
    f32 extinction_k = 1.0f
) noexcept {
    out_optical_depth = std::numeric_limits<f32>::infinity();
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y) ||
        !std::isfinite(target.x) || !std::isfinite(target.y) ||
        !std::isfinite(max_distance) || max_distance < 0.0f ||
        !std::isfinite(extinction_k) || extinction_k < 0.0f) {
        return 0.0f;
    }

    const f32 dx = target.x - origin.x;
    const f32 dy = target.y - origin.y;
    const f32 total_dist = std::sqrt(dx * dx + dy * dy);
    if (total_dist < 1e-6f || max_distance == 0.0f) {
        out_optical_depth = 0.0f;
        return 1.0f;
    }

    const f32 dir_x = dx / total_dist;
    const f32 dir_y = dy / total_dist;
    const f32 march_dist = std::min(total_dist, max_distance);
    i32 cx = static_cast<i32>(std::floor(origin.x));
    i32 cy = static_cast<i32>(std::floor(origin.y));

    const i32 step_x = dir_x > 0.0f ? 1 : (dir_x < 0.0f ? -1 : 0);
    const i32 step_y = dir_y > 0.0f ? 1 : (dir_y < 0.0f ? -1 : 0);
    const f32 inf = std::numeric_limits<f32>::infinity();
    const f32 t_delta_x = step_x != 0 ? std::abs(1.0f / dir_x) : inf;
    const f32 t_delta_y = step_y != 0 ? std::abs(1.0f / dir_y) : inf;
    f32 t_max_x = step_x == 0 ? inf : ((static_cast<f32>(step_x > 0 ? cx + 1 : cx) - origin.x) / dir_x);
    f32 t_max_y = step_y == 0 ? inf : ((static_cast<f32>(step_y > 0 ? cy + 1 : cy) - origin.y) / dir_y);

    f32 optical_depth = 0.0f;
    f32 t_curr = 0.0f;
    const u32 max_steps = static_cast<u32>(std::ceil(march_dist * 3.0f)) + 8;

    for (u32 s = 0; s < max_steps && t_curr < march_dist; ++s) {
        const f32 t_next = std::min({t_max_x, t_max_y, march_dist});
        const f32 seg_len = std::max(0.0f, t_next - t_curr);

        const auto cell = fire_solver.GetCell(cx, cy);
        f32 smoke_density = 0.0f;
        if (cell.burn_flags == 2) {
            smoke_density = 0.25f + (static_cast<f32>(cell.fuel_biomass) * 0.02f);
        } else if (cell.burn_flags == 1) {
            smoke_density = 0.05f;
        }
        optical_depth += extinction_k * smoke_density * seg_len;

        t_curr = t_next;
        if (t_max_x <= t_max_y) {
            cx += step_x;
            t_max_x += t_delta_x;
        } else {
            cy += step_y;
            t_max_y += t_delta_y;
        }
    }

    out_optical_depth = optical_depth;
    return std::exp(-optical_depth);
}

} // namespace worldloom::sensory
