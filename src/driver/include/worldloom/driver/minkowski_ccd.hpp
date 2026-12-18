#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <span>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

enum class ColliderShapeType : uint8_t {
    SHAPE_NONE        = 0x00,
    SHAPE_SPHERE      = 0x01,
    SHAPE_CAPSULE     = 0x02,
    SHAPE_OBB         = 0x03,
    SHAPE_AABB        = 0x04,
    SHAPE_CONVEX_HULL = 0x05
};

struct ColliderShape {
    ColliderShapeType shape_type{ColliderShapeType::SHAPE_NONE};
    u32 material_id{0};
    u32 collision_layer_mask{0xFFFFFFFFu};
    f32 radius{0.0f};
    float3 half_extents{0.0f, 0.0f, 0.0f};
    float3 local_center{0.0f, 0.0f, 0.0f};
    f32 restitution{0.0f};
    f32 friction{0.5f};
    f32 mass_inv{0.0f};
    std::vector<float3> convex_vertices;
};

struct ContactManifold {
    kernel::PersistentIdentity entity_a{};
    kernel::PersistentIdentity entity_b{};
    float3 contact_point{0.0f, 0.0f, 0.0f};
    float3 normal{0.0f, 1.0f, 0.0f};
    f32 penetration_depth{0.0f};
    f32 toi{1.0f};
    f32 impulse{0.0f};
    bool is_touching{false};
};

struct AcousticStimulusEvent {
    float3 origin{0.0f, 0.0f, 0.0f};
    f32 energy_joules{0.0f};
    kernel::PersistentIdentity source_entity{};
    f32 sound_level_db{0.0f};
    u64 world_time{0};
};

struct SupportPoint {
    float3 v{0.0f, 0.0f, 0.0f};
    float3 sup_a{0.0f, 0.0f, 0.0f};
    float3 sup_b{0.0f, 0.0f, 0.0f};
};

struct GJKResult {
    bool intersecting{false};
    f32 toi{1.0f};
    float3 normal{0.0f, 1.0f, 0.0f};
    f32 penetration_depth{0.0f};
    float3 contact_point{0.0f, 0.0f, 0.0f};
    u32 iterations{0};
};

[[nodiscard]] inline float3 ComputeConvexSupport(
    const ColliderShape& shape,
    const float3& world_pos,
    const float3& dir
) noexcept {
    const f32 len = Length(dir);
    const float3 d_norm = (len > 1e-6f) ? (dir / len) : float3{1.0f, 0.0f, 0.0f};
    const float3 center = world_pos + shape.local_center;

    switch (shape.shape_type) {
        case ColliderShapeType::SHAPE_SPHERE:
            return center + d_norm * shape.radius;
        case ColliderShapeType::SHAPE_CAPSULE: {
            float3 seg_pt = center;
            if (d_norm.y > 0.0f) seg_pt.y += shape.half_extents.y;
            else if (d_norm.y < 0.0f) seg_pt.y -= shape.half_extents.y;
            return seg_pt + d_norm * shape.radius;
        }
        case ColliderShapeType::SHAPE_OBB:
        case ColliderShapeType::SHAPE_AABB: {
            const f32 sx = (d_norm.x >= 0.0f) ? shape.half_extents.x : -shape.half_extents.x;
            const f32 sy = (d_norm.y >= 0.0f) ? shape.half_extents.y : -shape.half_extents.y;
            const f32 sz = (d_norm.z >= 0.0f) ? shape.half_extents.z : -shape.half_extents.z;
            return center + float3{sx, sy, sz};
        }
        case ColliderShapeType::SHAPE_CONVEX_HULL: {
            if (!shape.convex_vertices.empty()) {
                float3 best = shape.convex_vertices.front();
                f32 best_dot = Dot(best, d_norm);
                for (usize i = 1; i < shape.convex_vertices.size(); ++i) {
                    const f32 d = Dot(shape.convex_vertices[i], d_norm);
                    if (d > best_dot) {
                        best_dot = d;
                        best = shape.convex_vertices[i];
                    }
                }
                return center + best;
            }
            return center + d_norm * shape.radius;
        }
        default:
            return center;
    }
}

/**
 * @brief Convex narrow-phase GJK & Swept CCD solver.
 */
class GJKPhysicsSolver {
public:
    [[nodiscard]] static GJKResult SolveStaticGJK(
        const ColliderShape& shape_a,
        const float3& pos_a,
        const ColliderShape& shape_b,
        const float3& pos_b
    ) noexcept;

    [[nodiscard]] static GJKResult SolveSweptCCD(
        const ColliderShape& shape_a,
        const float3& pos_a0,
        const float3& vel_a,
        const ColliderShape& shape_b,
        const float3& pos_b0,
        const float3& vel_b,
        f32 dt,
        u32 binary_iters = 16
    ) noexcept;

    [[nodiscard]] static f32 ComputeCollisionImpulse(
        const ContactManifold& manifold,
        f32 mass_inv_a,
        f32 mass_inv_b,
        const float3& vel_a,
        const float3& vel_b,
        f32 restitution
    ) noexcept;

    [[nodiscard]] static f32 ComputeAcousticEnergyDb(f32 energy_joules) noexcept;

private:
    [[nodiscard]] static bool IsFinite(const float3& v) noexcept;

    [[nodiscard]] static bool UpdateSimplexAndDirection(
        std::array<SupportPoint, 4>& s,
        usize& n,
        float3& dir
    ) noexcept;
};

// ============================================================================
// Voxel / Tile Swept-AABB Broadphase & Sliding Collision Solvers (3D & 2D)
// ============================================================================

enum class VoxelSolidity : u8 {
    EMPTY            = 0,
    SOLID            = 1,
    FLUID            = 2,
    ONE_WAY_PLATFORM = 3,
    CLIMBABLE        = 4,
    SLOPE_LEFT       = 5,
    SLOPE_RIGHT      = 6,
    HAZARD           = 7
};

struct VoxelCellInfo {
    VoxelSolidity solidity{VoxelSolidity::EMPTY};
    f32 friction{0.6f};
    f32 restitution{0.0f};
    u32 material_id{0};
};

using VoxelSampler3D = std::function<VoxelCellInfo(i32 x, i32 y, i32 z)>;
using VoxelSampler2D = std::function<VoxelCellInfo(i32 x, i32 y)>;

struct SweptMoveResult3D {
    float3 new_pos{0.0f, 0.0f, 0.0f};
    float3 new_vel{0.0f, 0.0f, 0.0f};
    bool on_ground{false};
    bool hit_ceiling{false};
    bool hit_wall_x{false};
    bool hit_wall_z{false};
    bool in_fluid{false};
    bool touching_hazard{false};
    bool stepped_up{false};
    float3 contact_normal{0.0f, 0.0f, 0.0f};
};

/**
 * @brief Axis-separated 3D voxel swept-AABB solver with step-up clearance and fluid/hazard flags.
 */
class SweptAABB3D {
public:
    static constexpr f32 kSkinEps = 1e-4f;

    [[nodiscard]] static SweptMoveResult3D MoveAndSlide(
        float3 pos,
        float3 half_extents,
        float3 vel,
        f32 dt,
        const VoxelSampler3D& sampler,
        f32 step_height = 0.55f
    );

private:
    [[nodiscard]] static i32 MinCell(f32 c) noexcept { return static_cast<i32>(std::floor(c + kSkinEps)); }
    [[nodiscard]] static i32 MaxCell(f32 c) noexcept { return static_cast<i32>(std::floor(c - kSkinEps)); }

    [[nodiscard]] static bool OverlapsSolid(
        float3 pos,
        float3 he,
        const VoxelSampler3D& sampler
    );

    static f32 SweepAxisYValue(
        float3 pos,
        float3 he,
        f32 dy,
        const VoxelSampler3D& sampler,
        bool& hit
    );

    static f32 SweepAxisY(
        float3 pos,
        float3 he,
        f32 dy,
        const VoxelSampler3D& sampler,
        SweptMoveResult3D& out
    );

    static f32 SweepAxisX(
        float3 pos,
        float3 he,
        f32 dx,
        const VoxelSampler3D& sampler,
        bool& hit
    );

    static f32 SweepAxisZ(
        float3 pos,
        float3 he,
        f32 dz,
        const VoxelSampler3D& sampler,
        bool& hit
    );

    static void ScanVolumeFlags(
        float3 pos,
        float3 he,
        const VoxelSampler3D& sampler,
        SweptMoveResult3D& out
    );
};

struct SweptMoveResult2D {
    float2 new_pos{0.0f, 0.0f};
    float2 new_vel{0.0f, 0.0f};
    bool on_ground{false};
    bool on_platform{false};
    bool hit_ceiling{false};
    bool hit_wall{false};
    bool on_climbable{false};
    bool in_fluid{false};
    bool touching_hazard{false};
};

/**
 * @brief Axis-separated 2D tilemap swept-AABB solver supporting solid tiles,
 *        one-way platforms, slopes, climbable ropes/ladders, and fluids.
 */
class SweptAABB2D {
public:
    static constexpr f32 kSkinEps = 1e-4f;

    [[nodiscard]] static SweptMoveResult2D MoveAndSlide(
        float2 pos,
        float2 half_extents,
        float2 vel,
        f32 dt,
        const VoxelSampler2D& sampler,
        bool drop_through_platforms = false
    );

private:
    [[nodiscard]] static i32 MinCell(f32 c) noexcept { return static_cast<i32>(std::floor(c + kSkinEps)); }
    [[nodiscard]] static i32 MaxCell(f32 c) noexcept { return static_cast<i32>(std::floor(c - kSkinEps)); }
};

/**
 * @brief Schema-bound IWorldDriver executing SweptAABB3D physics against WorldSnapshot entities.
 */
struct VoxelPhysicsFieldMapping {
    u32 pos_x_field = 1;
    u32 pos_y_field = 2;
    u32 pos_z_field = 3;
    u32 vel_x_field = 4;
    u32 vel_y_field = 5;
    u32 vel_z_field = 6;
    u32 grounded_field = 7;
    float3 default_half_extents{0.35f, 0.9f, 0.35f};
    f32 gravity{-20.0f};
};

class VoxelPhysicsDriver final : public IWorldDriver {
public:
    VoxelPhysicsDriver(VoxelSampler3D sampler, VoxelPhysicsFieldMapping mapping = {})
        : sampler_(std::move(sampler)), mapping_(mapping) {}

    [[nodiscard]] ErrorCode Initialize(const WorldDriverInitParams& params) noexcept override;

    [[nodiscard]] ErrorCode Step(const WorldDriverContext& ctx, WorldPatchBatch& out_batch) noexcept override;

    [[nodiscard]] ErrorCode Shutdown() noexcept override;

    [[nodiscard]] std::string_view GetCapabilityKey() const noexcept override { return capability_key_; }
    [[nodiscard]] u32 GetPriority() const noexcept override { return priority_; }
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return "VoxelPhysicsDriver"; }

private:
    [[nodiscard]] static std::optional<f64> ReadReal(const kernel::EntityState& ent, u32 field_id) noexcept;

    VoxelSampler3D sampler_;
    VoxelPhysicsFieldMapping mapping_;
    std::string capability_key_{"physics.voxel_swept"};
    u32 priority_{100};
    bool initialized_{false};
};

} // namespace worldloom::driver
