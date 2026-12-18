#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/driver/minkowski_ccd.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <span>
#include <unordered_map>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

enum NavMeshPolygonFlags : u16 {
    NAVMESH_FLAG_WALKABLE        = 0x0001,
    NAVMESH_FLAG_WATER           = 0x0002,
    NAVMESH_FLAG_DYNAMIC_BLOCKED = 0x0004
};

struct PortalEdge {
    float2 left;
    float2 right;
};

struct WaypointPath {
    std::vector<float2> waypoints;
    f32 path_length{0.0f};
    bool is_valid{false};
};

[[nodiscard]] constexpr inline f32 Cross2D(const float2& a, const float2& b) noexcept {
    return a.x * b.y - a.y * b.x;
}

[[nodiscard]] inline f32 Dist2D(const float2& a, const float2& b) noexcept {
    const f32 dx = a.x - b.x;
    const f32 dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

[[nodiscard]] constexpr inline f32 TriArea2D(const float2& a, const float2& b, const float2& c) noexcept {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

/**
 * @brief Unbounded heap-backed Simple Stupid Funnel Algorithm (SSFA) string puller.
 */
[[nodiscard]] inline WaypointPath StringPullFunnel(
    const float2& start_pos,
    const float2& end_pos,
    std::span<const PortalEdge> portals
) {
    WaypointPath path;
    const auto finite = [](float2 p) {
        return std::isfinite(p.x) && std::isfinite(p.y);
    };
    if (!finite(start_pos) || !finite(end_pos)) return {};
    for (const auto& portal : portals) {
        if (!finite(portal.left) || !finite(portal.right)) return {};
    }

    path.waypoints.push_back(start_pos);
    if (portals.empty()) {
        if (!(start_pos == end_pos)) {
            path.waypoints.push_back(end_pos);
            path.path_length = Dist2D(start_pos, end_pos);
        }
        path.is_valid = true;
        return path;
    }

    float2 apex = start_pos;
    float2 portal_left = start_pos;
    float2 portal_right = start_pos;
    usize left_index = 0;
    usize right_index = 0;

    for (usize i = 0; i < portals.size(); ++i) {
        const float2 left = portals[i].left;
        const float2 right = portals[i].right;

        if (TriArea2D(apex, portal_right, right) >= 0.0f) {
            if (apex == portal_right || TriArea2D(apex, portal_left, right) < 0.0f) {
                portal_right = right;
                right_index = i;
            } else {
                if (!(path.waypoints.back() == portal_left)) {
                    path.waypoints.push_back(portal_left);
                }
                apex = portal_left;
                portal_left = apex;
                portal_right = apex;
                i = left_index;
                continue;
            }
        }
        if (TriArea2D(apex, portal_left, left) <= 0.0f) {
            if (apex == portal_left || TriArea2D(apex, portal_right, left) > 0.0f) {
                portal_left = left;
                left_index = i;
            } else {
                if (!(path.waypoints.back() == portal_right)) {
                    path.waypoints.push_back(portal_right);
                }
                apex = portal_right;
                portal_left = apex;
                portal_right = apex;
                i = right_index;
                continue;
            }
        }
    }

    if (!(path.waypoints.back() == end_pos)) {
        path.waypoints.push_back(end_pos);
    }
    f32 total_len = 0.0f;
    for (usize i = 1; i < path.waypoints.size(); ++i) {
        total_len += Dist2D(path.waypoints[i - 1], path.waypoints[i]);
    }
    path.path_length = total_len;
    path.is_valid = true;
    return path;
}

struct NavMeshPolygon {
    u32 poly_id{0};
    u32 chunk_key{0};
    u16 flags{NAVMESH_FLAG_WALKABLE};
    std::vector<u32> vertex_indices;
    std::vector<u32> neighbor_poly_ids;
    float2 centroid{0.0f, 0.0f};
};

struct PathFollowerContext {
    float2 pos{0.0f, 0.0f};
    u32 current_waypoint_idx{0};
    f32 move_speed{5.0f};
};

/**
 * @brief Dynamic arbitrary-size NavMesh graph with chunk replacement and schema steering.
 */
class NavMeshGraph {
public:
    static constexpr u32 kInvalidIndex = 0xFFFFFFFFu;

    void Clear() noexcept {
        vertices_.clear();
        polygons_.clear();
    }

    [[nodiscard]] u32 AddVertex(float2 v) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y)) return kInvalidIndex;
        const u32 idx = static_cast<u32>(vertices_.size());
        vertices_.push_back(v);
        return idx;
    }

    [[nodiscard]] u32 AddPolygon(NavMeshPolygon poly) {
        if (poly.vertex_indices.size() < 3) return kInvalidIndex;
        for (const u32 vi : poly.vertex_indices) {
            if (vi >= vertices_.size()) return kInvalidIndex;
        }
        float2 c{0.0f, 0.0f};
        for (const u32 vi : poly.vertex_indices) {
            c.x += vertices_[vi].x;
            c.y += vertices_[vi].y;
        }
        const f32 inv = 1.0f / static_cast<f32>(poly.vertex_indices.size());
        poly.centroid = {c.x * inv, c.y * inv};
        if (poly.neighbor_poly_ids.size() != poly.vertex_indices.size()) {
            poly.neighbor_poly_ids.assign(poly.vertex_indices.size(), kInvalidIndex);
        }
        const u32 id = static_cast<u32>(polygons_.size());
        poly.poly_id = id;
        polygons_.push_back(std::move(poly));
        return id;
    }

    void RemoveChunkPolygons(u32 chunk_key) {
        std::erase_if(polygons_, [chunk_key](const NavMeshPolygon& p) { return p.chunk_key == chunk_key; });
        for (usize i = 0; i < polygons_.size(); ++i) polygons_[i].poly_id = static_cast<u32>(i);
    }

    [[nodiscard]] usize PolygonCount() const noexcept { return polygons_.size(); }
    [[nodiscard]] usize VertexCount() const noexcept { return vertices_.size(); }

    [[nodiscard]] u32 FindNearestWalkablePolygon(float2 p) const noexcept {
        u32 best = kInvalidIndex;
        f32 best_d2 = (std::numeric_limits<f32>::max)();
        for (const auto& poly : polygons_) {
            if ((poly.flags & NAVMESH_FLAG_WALKABLE) == 0 ||
                (poly.flags & NAVMESH_FLAG_DYNAMIC_BLOCKED) != 0) continue;
            const f32 dx = poly.centroid.x - p.x;
            const f32 dy = poly.centroid.y - p.y;
            const f32 d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best = poly.poly_id;
            }
        }
        return best;
    }

    [[nodiscard]] WaypointPath FindPath(float2 start_pos, float2 end_pos) const {
        if (!std::isfinite(start_pos.x) || !std::isfinite(start_pos.y) ||
            !std::isfinite(end_pos.x) || !std::isfinite(end_pos.y)) return {};
        const u32 start_poly = FindNearestWalkablePolygon(start_pos);
        const u32 goal_poly = FindNearestWalkablePolygon(end_pos);
        if (start_poly == kInvalidIndex || goal_poly == kInvalidIndex) return {};
        if (start_poly == goal_poly) return StringPullFunnel(start_pos, end_pos, {});

        const usize n = polygons_.size();
        std::vector<f32> g_score(n, (std::numeric_limits<f32>::infinity)());
        std::vector<u32> parent(n, kInvalidIndex);
        using QItem = std::pair<f32, u32>;
        std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> open;
        g_score[start_poly] = 0.0f;
        open.emplace(Dist2D(polygons_[start_poly].centroid, end_pos), start_poly);

        bool found = false;
        while (!open.empty()) {
            const auto [f, curr] = open.top();
            open.pop();
            if (curr == goal_poly) {
                found = true;
                break;
            }
            if (f > g_score[curr] + Dist2D(polygons_[curr].centroid, end_pos) + 1e-3f) continue;

            for (const u32 nb : polygons_[curr].neighbor_poly_ids) {
                if (nb >= n) continue;
                const auto& nb_poly = polygons_[nb];
                if ((nb_poly.flags & NAVMESH_FLAG_WALKABLE) == 0 ||
                    (nb_poly.flags & NAVMESH_FLAG_DYNAMIC_BLOCKED) != 0) continue;
                const f32 step_cost = Dist2D(polygons_[curr].centroid, nb_poly.centroid) *
                    ((nb_poly.flags & NAVMESH_FLAG_WATER) ? 1.8f : 1.0f);
                const f32 tent_g = g_score[curr] + step_cost;
                if (tent_g < g_score[nb]) {
                    g_score[nb] = tent_g;
                    parent[nb] = curr;
                    open.emplace(tent_g + Dist2D(nb_poly.centroid, end_pos), nb);
                }
            }
        }
        if (!found) return {};

        std::vector<u32> chain;
        for (u32 walk = goal_poly; walk != kInvalidIndex; walk = parent[walk]) {
            chain.push_back(walk);
            if (walk == start_poly) break;
        }
        std::reverse(chain.begin(), chain.end());

        std::vector<PortalEdge> portals;
        for (usize i = 0; i + 1 < chain.size(); ++i) {
            const auto& a = polygons_[chain[i]];
            const auto& b = polygons_[chain[i + 1]];
            for (usize e = 0; e < a.neighbor_poly_ids.size(); ++e) {
                if (a.neighbor_poly_ids[e] == b.poly_id) {
                    const u32 v0 = a.vertex_indices[e];
                    const u32 v1 = a.vertex_indices[(e + 1) % a.vertex_indices.size()];
                    portals.push_back(PortalEdge{vertices_[v0], vertices_[v1]});
                    break;
                }
            }
        }
        return StringPullFunnel(start_pos, end_pos, portals);
    }

    [[nodiscard]] bool StepFollowerAndEmitPatches(
        PathFollowerContext& follower,
        const WaypointPath& path,
        f32 dt,
        WorldPatchBatch& out_batch,
        kernel::PersistentIdentity entity,
        u32 pos_x_field = 1,
        u32 pos_y_field = 2
    ) const {
        if (!path.is_valid || path.waypoints.empty() || !std::isfinite(dt) || dt <= 0.0f || !entity.IsValid()) {
            return false;
        }
        if (follower.current_waypoint_idx >= path.waypoints.size()) return true;
        const float2 target = path.waypoints[follower.current_waypoint_idx];
        const float2 diff{target.x - follower.pos.x, target.y - follower.pos.y};
        const f32 dist = std::sqrt(diff.x * diff.x + diff.y * diff.y);
        const f32 step = std::min(dist, follower.move_speed * dt);
        float2 delta{0.0f, 0.0f};
        if (dist > 1e-5f) {
            delta.x = (diff.x / dist) * step;
            delta.y = (diff.y / dist) * step;
        }
        if (dist - step <= 1e-3f && follower.current_waypoint_idx + 1 < path.waypoints.size()) {
            ++follower.current_waypoint_idx;
        }
        follower.pos.x += delta.x;
        follower.pos.y += delta.y;
        return out_batch.PushSet(entity, pos_x_field, kernel::PropertyValue(static_cast<f64>(follower.pos.x))) &&
               out_batch.PushSet(entity, pos_y_field, kernel::PropertyValue(static_cast<f64>(follower.pos.y)));
    }

private:
    std::vector<float2> vertices_;
    std::vector<NavMeshPolygon> polygons_;
};

// ============================================================================
// 3D Voxel & 2D Platformer Bounded Deterministic Pathfinders
// ============================================================================

struct VoxelPath3D {
    std::vector<float3> waypoints;
    f32 total_cost{0.0f};
    bool found{false};
    u32 expanded_nodes{0};
};

class VoxelPathfinder3D {
public:
    struct Config {
        i32 agent_height{2};
        i32 max_drop{3};
        u32 max_expansions{2048};
        f32 hazard_penalty{25.0f};
    };

private:
    static constexpr Config DefaultConfig() noexcept { return {}; }

public:
    [[nodiscard]] static VoxelPath3D FindPath(
        i32 sx, i32 sy, i32 sz,
        i32 gx, i32 gy, i32 gz,
        const VoxelSampler3D& sampler,
        const Config& cfg = DefaultConfig()
    ) {
        VoxelPath3D result;
        if (!sampler) return result;
        if (!IsStandable(sx, sy, sz, sampler, cfg.agent_height) ||
            !IsStandable(gx, gy, gz, sampler, cfg.agent_height)) {
            return result;
        }
        if (sx == gx && sy == gy && sz == gz) {
            result.waypoints.push_back(float3{sx + 0.5f, static_cast<f32>(sy), sz + 0.5f});
            result.found = true;
            return result;
        }

        struct Coord {
            i32 x, y, z;
            constexpr bool operator==(const Coord&) const noexcept = default;
        };
        struct CoordHash {
            usize operator()(const Coord& c) const noexcept {
                u64 h = static_cast<u64>(static_cast<u32>(c.x)) * 73856093ULL;
                h ^= static_cast<u64>(static_cast<u32>(c.y)) * 19349663ULL;
                h ^= static_cast<u64>(static_cast<u32>(c.z)) * 83492791ULL;
                return static_cast<usize>(h);
            }
        };
        struct OpenNode {
            f32 f;
            Coord c;
            bool operator>(const OpenNode& o) const noexcept { return f > o.f; }
        };

        auto heuristic = [&](const Coord& c) {
            return std::sqrt(static_cast<f32>(
                (gx - c.x) * (gx - c.x) + (gy - c.y) * (gy - c.y) + (gz - c.z) * (gz - c.z)));
        };

        std::unordered_map<Coord, f32, CoordHash> g_cost;
        std::unordered_map<Coord, Coord, CoordHash> parent;
        std::priority_queue<OpenNode, std::vector<OpenNode>, std::greater<OpenNode>> open;

        const Coord start{sx, sy, sz}, goal{gx, gy, gz};
        g_cost[start] = 0.0f;
        open.push({heuristic(start), start});

        static constexpr std::array<std::pair<i32, i32>, 4> kDirs{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};

        while (!open.empty() && result.expanded_nodes < cfg.max_expansions) {
            const auto [f, curr] = open.top();
            open.pop();
            if (f > g_cost[curr] + heuristic(curr) + 1e-3f) continue;
            ++result.expanded_nodes;

            if (curr == goal) {
                result.total_cost = g_cost[goal];
                result.found = true;
                std::vector<float3> rev;
                for (Coord walk = goal;; walk = parent[walk]) {
                    rev.push_back(float3{walk.x + 0.5f, static_cast<f32>(walk.y), walk.z + 0.5f});
                    if (walk == start) break;
                }
                std::reverse(rev.begin(), rev.end());
                result.waypoints = std::move(rev);
                return result;
            }

            for (const auto& [dx, dz] : kDirs) {
                const i32 nx = curr.x + dx;
                const i32 nz = curr.z + dz;
                i32 ny = curr.y;
                if (IsStandable(nx, ny, nz, sampler, cfg.agent_height)) {
                    // Flat move
                } else if (IsStandable(nx, ny + 1, nz, sampler, cfg.agent_height) &&
                           IsHeadClear(curr.x, curr.y, curr.z, sampler, cfg.agent_height + 1)) {
                    ny = curr.y + 1; // 1-block step up
                } else {
                    bool dropped = false;
                    for (i32 d = 1; d <= cfg.max_drop; ++d) {
                        if (!IsHeadClear(nx, curr.y - d + 1, nz, sampler, cfg.agent_height)) break;
                        if (IsStandable(nx, curr.y - d, nz, sampler, cfg.agent_height)) {
                            ny = curr.y - d;
                            dropped = true;
                            break;
                        }
                    }
                    if (!dropped) continue;
                }

                const Coord next{nx, ny, nz};
                const auto floor_info = sampler(nx, ny - 1, nz);
                const f32 penalty = floor_info.solidity == VoxelSolidity::HAZARD ? cfg.hazard_penalty : 0.0f;
                const f32 step_cost = 1.0f + std::abs(ny - curr.y) * 0.4f + penalty;
                const f32 tent = g_cost[curr] + step_cost;
                const auto git = g_cost.find(next);
                if (git == g_cost.end() || tent < git->second) {
                    g_cost[next] = tent;
                    parent[next] = curr;
                    open.push({tent + heuristic(next), next});
                }
            }
        }
        return result;
    }

private:
    [[nodiscard]] static bool IsHeadClear(
        i32 x, i32 y, i32 z, const VoxelSampler3D& sampler, i32 height
    ) {
        for (i32 dy = 0; dy < height; ++dy) {
            const auto s = sampler(x, y + dy, z).solidity;
            if (s == VoxelSolidity::SOLID) return false;
        }
        return true;
    }

    [[nodiscard]] static bool IsStandable(
        i32 x, i32 y, i32 z, const VoxelSampler3D& sampler, i32 height
    ) {
        const auto below = sampler(x, y - 1, z).solidity;
        if (below != VoxelSolidity::SOLID && below != VoxelSolidity::ONE_WAY_PLATFORM) return false;
        return IsHeadClear(x, y, z, sampler, height);
    }
};

struct PlatformPath2D {
    std::vector<float2> waypoints;
    f32 total_cost{0.0f};
    bool found{false};
    u32 expanded_nodes{0};
};

class PlatformPathfinder2D {
public:
    struct Config {
        i32 agent_height{2};
        i32 max_jump_height{4};
        i32 max_drop{6};
        u32 max_expansions{2048};
    };

private:
    static constexpr Config DefaultConfig() noexcept { return {}; }

public:
    [[nodiscard]] static PlatformPath2D FindPath(
        i32 sx, i32 sy,
        i32 gx, i32 gy,
        const VoxelSampler2D& sampler,
        const Config& cfg = DefaultConfig()
    ) {
        PlatformPath2D result;
        if (!sampler) return result;
        if (!IsTraversableNode(sx, sy, sampler, cfg.agent_height) ||
            !IsTraversableNode(gx, gy, sampler, cfg.agent_height)) {
            return result;
        }

        struct Coord2 {
            i32 x, y;
            constexpr bool operator==(const Coord2&) const noexcept = default;
        };
        struct Coord2Hash {
            usize operator()(const Coord2& c) const noexcept {
                return static_cast<usize>((static_cast<u64>(static_cast<u32>(c.x)) * 73856093ULL) ^
                                          (static_cast<u64>(static_cast<u32>(c.y)) * 19349663ULL));
            }
        };
        struct OpenNode {
            f32 f;
            Coord2 c;
            bool operator>(const OpenNode& o) const noexcept { return f > o.f; }
        };

        auto heur = [&](const Coord2& c) {
            return std::abs(static_cast<f32>(gx - c.x)) + std::abs(static_cast<f32>(gy - c.y));
        };

        std::unordered_map<Coord2, f32, Coord2Hash> g_cost;
        std::unordered_map<Coord2, Coord2, Coord2Hash> parent;
        std::priority_queue<OpenNode, std::vector<OpenNode>, std::greater<OpenNode>> open;

        const Coord2 start{sx, sy}, goal{gx, gy};
        g_cost[start] = 0.0f;
        open.push({heur(start), start});

        while (!open.empty() && result.expanded_nodes < cfg.max_expansions) {
            const auto [f, curr] = open.top();
            open.pop();
            if (f > g_cost[curr] + heur(curr) + 1e-3f) continue;
            ++result.expanded_nodes;

            if (curr == goal) {
                result.total_cost = g_cost[goal];
                result.found = true;
                std::vector<float2> rev;
                for (Coord2 walk = goal;; walk = parent[walk]) {
                    rev.push_back(float2{walk.x + 0.5f, static_cast<f32>(walk.y)});
                    if (walk == start) break;
                }
                std::reverse(rev.begin(), rev.end());
                result.waypoints = std::move(rev);
                return result;
            }

            std::vector<std::pair<Coord2, f32>> neighbors;
            // Walk / drop / jump onto platforms
            for (const i32 dx : {-1, 1}) {
                const i32 nx = curr.x + dx;
                if (IsTraversableNode(nx, curr.y, sampler, cfg.agent_height)) {
                    neighbors.push_back({{nx, curr.y}, 1.0f});
                }
                for (i32 jy = 1; jy <= cfg.max_jump_height; ++jy) {
                    if (!IsClear(curr.x, curr.y + jy, sampler, cfg.agent_height)) break;
                    if (IsTraversableNode(nx, curr.y + jy, sampler, cfg.agent_height)) {
                        neighbors.push_back({{nx, curr.y + jy}, 1.0f + jy * 0.6f});
                    }
                }
                for (i32 dy = 1; dy <= cfg.max_drop; ++dy) {
                    if (!IsClear(nx, curr.y - dy + 1, sampler, cfg.agent_height)) break;
                    if (IsTraversableNode(nx, curr.y - dy, sampler, cfg.agent_height)) {
                        neighbors.push_back({{nx, curr.y - dy}, 1.0f + dy * 0.3f});
                        break;
                    }
                }
            }
            // Climbable rope/ladder vertical moves & drop through one-way platforms
            if (sampler(curr.x, curr.y).solidity == VoxelSolidity::CLIMBABLE) {
                if (IsTraversableNode(curr.x, curr.y + 1, sampler, cfg.agent_height)) {
                    neighbors.push_back({{curr.x, curr.y + 1}, 1.1f});
                }
                if (IsTraversableNode(curr.x, curr.y - 1, sampler, cfg.agent_height)) {
                    neighbors.push_back({{curr.x, curr.y - 1}, 1.1f});
                }
            }
            if (sampler(curr.x, curr.y - 1).solidity == VoxelSolidity::ONE_WAY_PLATFORM) {
                for (i32 dy = 1; dy <= cfg.max_drop; ++dy) {
                    if (!IsClear(curr.x, curr.y - dy, sampler, cfg.agent_height)) break;
                    if (IsTraversableNode(curr.x, curr.y - dy, sampler, cfg.agent_height)) {
                        neighbors.push_back({{curr.x, curr.y - dy}, 0.8f + dy * 0.25f});
                        break;
                    }
                }
            }

            for (const auto& [next, cost] : neighbors) {
                const f32 tent = g_cost[curr] + cost;
                const auto git = g_cost.find(next);
                if (git == g_cost.end() || tent < git->second) {
                    g_cost[next] = tent;
                    parent[next] = curr;
                    open.push({tent + heur(next), next});
                }
            }
        }
        return result;
    }

private:
    [[nodiscard]] static bool IsClear(i32 x, i32 y, const VoxelSampler2D& sampler, i32 height) {
        for (i32 dy = 0; dy < height; ++dy) {
            if (sampler(x, y + dy).solidity == VoxelSolidity::SOLID) return false;
        }
        return true;
    }

    [[nodiscard]] static bool IsTraversableNode(i32 x, i32 y, const VoxelSampler2D& sampler, i32 height) {
        if (!IsClear(x, y, sampler, height)) return false;
        if (sampler(x, y).solidity == VoxelSolidity::CLIMBABLE) return true;
        const auto below = sampler(x, y - 1).solidity;
        return below == VoxelSolidity::SOLID || below == VoxelSolidity::ONE_WAY_PLATFORM ||
               below == VoxelSolidity::SLOPE_LEFT || below == VoxelSolidity::SLOPE_RIGHT ||
               below == VoxelSolidity::CLIMBABLE;
    }
};

} // namespace worldloom::driver
