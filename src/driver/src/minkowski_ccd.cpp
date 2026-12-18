#include <worldloom/driver/minkowski_ccd.hpp>

namespace worldloom::driver {

GJKResult GJKPhysicsSolver::SolveStaticGJK(
        const ColliderShape& shape_a,
        const float3& pos_a,
        const ColliderShape& shape_b,
        const float3& pos_b
    ) noexcept {
    GJKResult result;
    if (!IsFinite(pos_a) || !IsFinite(pos_b) ||
        shape_a.shape_type == ColliderShapeType::SHAPE_NONE ||
        shape_b.shape_type == ColliderShapeType::SHAPE_NONE) {
        return result;
    }

    float3 dir = pos_b - pos_a;
    if (Dot(dir, dir) < 1e-8f) dir = float3{1.0f, 0.0f, 0.0f};

    SupportPoint sp;
    sp.sup_a = ComputeConvexSupport(shape_a, pos_a, dir);
    sp.sup_b = ComputeConvexSupport(shape_b, pos_b, -dir);
    sp.v = sp.sup_a - sp.sup_b;

    std::array<SupportPoint, 4> simplex{};
    simplex[0] = sp;
    usize simplex_size = 1;
    dir = -sp.v;

    for (u32 iter = 0; iter < 32; ++iter) {
        result.iterations = iter + 1;
        if (Dot(dir, dir) < 1e-10f) {
            result.intersecting = true;
            result.penetration_depth = 1e-4f;
            result.normal = float3{0.0f, 1.0f, 0.0f};
            result.contact_point = (pos_a + pos_b) * 0.5f;
            return result;
        }
        sp.sup_a = ComputeConvexSupport(shape_a, pos_a, dir);
        sp.sup_b = ComputeConvexSupport(shape_b, pos_b, -dir);
        sp.v = sp.sup_a - sp.sup_b;

        if (Dot(sp.v, dir) < 0.0f) {
            result.intersecting = false;
            return result;
        }
        simplex[simplex_size++] = sp;
        if (UpdateSimplexAndDirection(simplex, simplex_size, dir)) {
            result.intersecting = true;
            float3 diff = pos_b - pos_a;
            const f32 dist = Length(diff);
            result.normal = dist > 1e-5f ? (diff / dist) : float3{0.0f, 1.0f, 0.0f};
            result.contact_point = (sp.sup_a + sp.sup_b) * 0.5f;
            result.penetration_depth = std::max(1e-4f,
                (shape_a.radius + shape_b.radius +
                 shape_a.half_extents.x + shape_b.half_extents.x) - dist);
            return result;
        }
    }
    return result;
}

GJKResult GJKPhysicsSolver::SolveSweptCCD(
        const ColliderShape& shape_a,
        const float3& pos_a0,
        const float3& vel_a,
        const ColliderShape& shape_b,
        const float3& pos_b0,
        const float3& vel_b,
        f32 dt,
        u32 binary_iters) noexcept {
    GJKResult res;
    if (!std::isfinite(dt) || dt < 0.0f) return res;
    const auto s0 = SolveStaticGJK(shape_a, pos_a0, shape_b, pos_b0);
    if (s0.intersecting) {
        res = s0;
        res.toi = 0.0f;
        return res;
    }
    if (dt == 0.0f) return res;

    constexpr u32 kSubSteps = 16;
    f32 t_prev = 0.0f;
    for (u32 step = 1; step <= kSubSteps; ++step) {
        const f32 t = static_cast<f32>(step) / static_cast<f32>(kSubSteps);
        const auto hit = SolveStaticGJK(shape_a, pos_a0 + vel_a * (dt * t),
                                        shape_b, pos_b0 + vel_b * (dt * t));
        if (hit.intersecting) {
            f32 lo = t_prev;
            f32 hi = t;
            GJKResult best = hit;
            for (u32 b = 0; b < binary_iters; ++b) {
                const f32 mid = 0.5f * (lo + hi);
                const auto probe = SolveStaticGJK(shape_a, pos_a0 + vel_a * (dt * mid),
                                                  shape_b, pos_b0 + vel_b * (dt * mid));
                if (probe.intersecting) {
                    hi = mid;
                    best = probe;
                } else {
                    lo = mid;
                }
            }
            res = best;
            res.intersecting = true;
            res.toi = hi;
            return res;
        }
        t_prev = t;
    }
    return res;
}

f32 GJKPhysicsSolver::ComputeCollisionImpulse(
        const ContactManifold& manifold,
        f32 mass_inv_a,
        f32 mass_inv_b,
        const float3& vel_a,
        const float3& vel_b,
        f32 restitution
    ) noexcept {
    const f32 inv_sum = mass_inv_a + mass_inv_b;
    if (inv_sum <= 1e-8f) return 0.0f;
    const float3 rel_vel = vel_b - vel_a;
    const f32 vel_along_normal = Dot(rel_vel, manifold.normal);
    if (vel_along_normal > 0.0f) return 0.0f;
    const f32 e = std::clamp(restitution, 0.0f, 1.0f);
    return -(1.0f + e) * vel_along_normal / inv_sum;
}

f32 GJKPhysicsSolver::ComputeAcousticEnergyDb(f32 energy_joules) noexcept {
    if (!std::isfinite(energy_joules) || energy_joules <= 1e-9f) return 0.0f;
    return 20.0f * std::log10(1.0f + energy_joules);
}

bool GJKPhysicsSolver::IsFinite(const float3& v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool GJKPhysicsSolver::UpdateSimplexAndDirection(
        std::array<SupportPoint, 4>& s,
        usize& n,
        float3& dir
    ) noexcept {
    if (n == 2) {
        const float3 a = s[1].v;
        const float3 b = s[0].v;
        const float3 ab = b - a;
        const float3 ao = -a;
        if (Dot(ab, ao) > 0.0f) {
            dir = Cross3D(Cross3D(ab, ao), ab);
        } else {
            s[0] = s[1];
            n = 1;
            dir = ao;
        }
        return false;
    }
    if (n == 3) {
        const float3 a = s[2].v;
        const float3 b = s[1].v;
        const float3 c = s[0].v;
        const float3 ab = b - a;
        const float3 ac = c - a;
        const float3 ao = -a;
        const float3 abc = Cross3D(ab, ac);
        if (Dot(Cross3D(abc, ac), ao) > 0.0f) {
            if (Dot(ac, ao) > 0.0f) {
                s[1] = s[2];
                n = 2;
                dir = Cross3D(Cross3D(ac, ao), ac);
            } else {
                s[0] = s[1];
                s[1] = s[2];
                n = 2;
                return UpdateSimplexAndDirection(s, n, dir);
            }
        } else if (Dot(Cross3D(ab, abc), ao) > 0.0f) {
            s[0] = s[1];
            s[1] = s[2];
            n = 2;
            return UpdateSimplexAndDirection(s, n, dir);
        } else {
            if (Dot(abc, ao) > 0.0f) {
                dir = abc;
            } else {
                std::swap(s[0], s[1]);
                dir = -abc;
            }
        }
        return false;
    }
    if (n == 4) {
        const float3 a = s[3].v;
        const float3 b = s[2].v;
        const float3 c = s[1].v;
        const float3 d = s[0].v;
        const float3 ab = b - a;
        const float3 ac = c - a;
        const float3 ad = d - a;
        const float3 ao = -a;
        const float3 abc = Cross3D(ab, ac);
        const float3 acd = Cross3D(ac, ad);
        const float3 adb = Cross3D(ad, ab);
        if (Dot(abc, ao) > 0.0f) {
            s[0] = s[1];
            s[1] = s[2];
            s[2] = s[3];
            n = 3;
            return UpdateSimplexAndDirection(s, n, dir);
        }
        if (Dot(acd, ao) > 0.0f) {
            s[2] = s[3];
            n = 3;
            return UpdateSimplexAndDirection(s, n, dir);
        }
        if (Dot(adb, ao) > 0.0f) {
            s[1] = s[0];
            s[0] = s[2];
            s[2] = s[3];
            n = 3;
            return UpdateSimplexAndDirection(s, n, dir);
        }
        return true;
    }
    return false;
}

SweptMoveResult3D SweptAABB3D::MoveAndSlide(
        float3 pos,
        float3 half_extents,
        float3 vel,
        f32 dt,
        const VoxelSampler3D& sampler,
        f32 step_height) {
    SweptMoveResult3D out{};
    out.new_pos = pos;
    out.new_vel = vel;
    if (!sampler || !std::isfinite(dt) || dt <= 0.0f ||
        !std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z) ||
        !std::isfinite(vel.x) || !std::isfinite(vel.y) || !std::isfinite(vel.z) ||
        half_extents.x <= 0.0f || half_extents.y <= 0.0f || half_extents.z <= 0.0f) {
        return out;
    }

    // Probe initial downward contact before sub-stepping so grounded step-up triggers on substep 0.
    if (vel.y <= 0.0f &&
        OverlapsSolid(float3{pos.x, pos.y - 0.02f, pos.z}, half_extents, sampler)) {
        out.on_ground = true;
        out.contact_normal.y = 1.0f;
    }

    // Sub-step large displacements to prevent voxel tunneling (bounded for extreme inputs).
    const f32 max_move = std::max({std::abs(vel.x * dt), std::abs(vel.y * dt), std::abs(vel.z * dt)});
    const u32 substeps = std::clamp<u32>(static_cast<u32>(std::ceil(max_move / 0.4f)), 1u, 64u);
    const f32 sub_dt = dt / static_cast<f32>(substeps);

    for (u32 s = 0; s < substeps; ++s) {
        const bool ground_before = out.on_ground;
        // 1. Vertical axis
        const f32 dy = out.new_vel.y * sub_dt;
        out.new_pos.y = SweepAxisY(out.new_pos, half_extents, dy, sampler, out);

        // 2. Horizontal axes with step-up probe when grounded
        const float3 saved_pos = out.new_pos;
        const float3 saved_vel = out.new_vel;
        const f32 dx = out.new_vel.x * sub_dt;
        bool wall_x = false;
        out.new_pos.x = SweepAxisX(out.new_pos, half_extents, dx, sampler, wall_x);
        const f32 dz = out.new_vel.z * sub_dt;
        bool wall_z = false;
        out.new_pos.z = SweepAxisZ(out.new_pos, half_extents, dz, sampler, wall_z);

        if ((wall_x || wall_z) && (ground_before || out.on_ground) && step_height > 0.0f) {
            bool step_ceiling = false;
            const f32 lifted_y = SweepAxisYValue(saved_pos, half_extents, step_height, sampler, step_ceiling);
            if (lifted_y - saved_pos.y > 0.05f) {
                float3 step_pos{saved_pos.x, lifted_y, saved_pos.z};
                bool swx = false, swz = false;
                step_pos.x = SweepAxisX(step_pos, half_extents, dx, sampler, swx);
                step_pos.z = SweepAxisZ(step_pos, half_extents, dz, sampler, swz);
                // Drop back down onto stepped block top
                SweptMoveResult3D drop_probe = out;
                step_pos.y = SweepAxisY(step_pos, half_extents, -(lifted_y - saved_pos.y), sampler, drop_probe);
                const f32 flat_dist2 = (out.new_pos.x - saved_pos.x) * (out.new_pos.x - saved_pos.x) +
                                       (out.new_pos.z - saved_pos.z) * (out.new_pos.z - saved_pos.z);
                const f32 step_dist2 = (step_pos.x - saved_pos.x) * (step_pos.x - saved_pos.x) +
                                       (step_pos.z - saved_pos.z) * (step_pos.z - saved_pos.z);
                if (step_dist2 > flat_dist2 + 1e-5f) {
                    out.new_pos = step_pos;
                    out.new_vel.x = swx ? 0.0f : saved_vel.x;
                    out.new_vel.z = swz ? 0.0f : saved_vel.z;
                    out.hit_wall_x |= swx;
                    out.hit_wall_z |= swz;
                    out.stepped_up = true;
                    out.on_ground = drop_probe.on_ground;
                    wall_x = swx;
                    wall_z = swz;
                }
            }
        }

        if (wall_x) {
            out.hit_wall_x = true;
            out.new_vel.x = 0.0f;
            out.contact_normal.x = dx > 0.0f ? -1.0f : 1.0f;
        }
        if (wall_z) {
            out.hit_wall_z = true;
            out.new_vel.z = 0.0f;
            out.contact_normal.z = dz > 0.0f ? -1.0f : 1.0f;
        }
        ScanVolumeFlags(out.new_pos, half_extents, sampler, out);
    }

    // Probe immediate downward contact for on_ground consistency at rest
    if (!out.on_ground && out.new_vel.y <= 0.0f) {
        if (OverlapsSolid(float3{out.new_pos.x, out.new_pos.y - 0.01f, out.new_pos.z}, half_extents, sampler)) {
            out.on_ground = true;
            out.contact_normal.y = 1.0f;
        }
    }
    return out;
}

bool SweptAABB3D::OverlapsSolid(
        float3 pos,
        float3 he,
        const VoxelSampler3D& sampler
    ) {
    const i32 x0 = MinCell(pos.x - he.x), x1 = MaxCell(pos.x + he.x);
    const i32 y0 = MinCell(pos.y - he.y), y1 = MaxCell(pos.y + he.y);
    const i32 z0 = MinCell(pos.z - he.z), z1 = MaxCell(pos.z + he.z);
    for (i32 y = y0; y <= y1; ++y) {
        for (i32 z = z0; z <= z1; ++z) {
            for (i32 x = x0; x <= x1; ++x) {
                if (sampler(x, y, z).solidity == VoxelSolidity::SOLID) return true;
            }
        }
    }
    return false;
}

f32 SweptAABB3D::SweepAxisYValue(
        float3 pos,
        float3 he,
        f32 dy,
        const VoxelSampler3D& sampler,
        bool& hit
    ) {
    hit = false;
    if (dy == 0.0f) return pos.y;
    f32 target_y = pos.y + dy;
    const i32 x0 = MinCell(pos.x - he.x), x1 = MaxCell(pos.x + he.x);
    const i32 z0 = MinCell(pos.z - he.z), z1 = MaxCell(pos.z + he.z);
    if (dy < 0.0f) {
        const i32 y_start = MaxCell(pos.y - he.y);
        const i32 y_end = MinCell(target_y - he.y);
        for (i32 y = y_start; y >= y_end; --y) {
            for (i32 z = z0; z <= z1; ++z) {
                for (i32 x = x0; x <= x1; ++x) {
                    if (sampler(x, y, z).solidity == VoxelSolidity::SOLID) {
                        hit = true;
                        return static_cast<f32>(y + 1) + he.y + kSkinEps;
                    }
                }
            }
        }
    } else {
        const i32 y_start = MinCell(pos.y + he.y);
        const i32 y_end = MaxCell(target_y + he.y);
        for (i32 y = y_start; y <= y_end; ++y) {
            for (i32 z = z0; z <= z1; ++z) {
                for (i32 x = x0; x <= x1; ++x) {
                    if (sampler(x, y, z).solidity == VoxelSolidity::SOLID) {
                        hit = true;
                        return static_cast<f32>(y) - he.y - kSkinEps;
                    }
                }
            }
        }
    }
    return target_y;
}

f32 SweptAABB3D::SweepAxisY(
        float3 pos,
        float3 he,
        f32 dy,
        const VoxelSampler3D& sampler,
        SweptMoveResult3D& out
    ) {
    bool hit = false;
    const f32 ny = SweepAxisYValue(pos, he, dy, sampler, hit);
    if (hit) {
        if (dy < 0.0f) {
            out.on_ground = true;
            out.contact_normal.y = 1.0f;
        } else {
            out.hit_ceiling = true;
            out.contact_normal.y = -1.0f;
        }
        out.new_vel.y = 0.0f;
    }
    return ny;
}

f32 SweptAABB3D::SweepAxisX(
        float3 pos,
        float3 he,
        f32 dx,
        const VoxelSampler3D& sampler,
        bool& hit
    ) {
    hit = false;
    if (dx == 0.0f) return pos.x;
    const f32 target_x = pos.x + dx;
    const i32 y0 = MinCell(pos.y - he.y), y1 = MaxCell(pos.y + he.y);
    const i32 z0 = MinCell(pos.z - he.z), z1 = MaxCell(pos.z + he.z);
    if (dx > 0.0f) {
        const i32 xs = MinCell(pos.x + he.x), xe = MaxCell(target_x + he.x);
        for (i32 x = xs; x <= xe; ++x) {
            for (i32 y = y0; y <= y1; ++y) {
                for (i32 z = z0; z <= z1; ++z) {
                    if (sampler(x, y, z).solidity == VoxelSolidity::SOLID) {
                        hit = true;
                        return static_cast<f32>(x) - he.x - kSkinEps;
                    }
                }
            }
        }
    } else {
        const i32 xs = MaxCell(pos.x - he.x), xe = MinCell(target_x - he.x);
        for (i32 x = xs; x >= xe; --x) {
            for (i32 y = y0; y <= y1; ++y) {
                for (i32 z = z0; z <= z1; ++z) {
                    if (sampler(x, y, z).solidity == VoxelSolidity::SOLID) {
                        hit = true;
                        return static_cast<f32>(x + 1) + he.x + kSkinEps;
                    }
                }
            }
        }
    }
    return target_x;
}

f32 SweptAABB3D::SweepAxisZ(
        float3 pos,
        float3 he,
        f32 dz,
        const VoxelSampler3D& sampler,
        bool& hit
    ) {
    hit = false;
    if (dz == 0.0f) return pos.z;
    const f32 target_z = pos.z + dz;
    const i32 x0 = MinCell(pos.x - he.x), x1 = MaxCell(pos.x + he.x);
    const i32 y0 = MinCell(pos.y - he.y), y1 = MaxCell(pos.y + he.y);
    if (dz > 0.0f) {
        const i32 zs = MinCell(pos.z + he.z), ze = MaxCell(target_z + he.z);
        for (i32 z = zs; z <= ze; ++z) {
            for (i32 y = y0; y <= y1; ++y) {
                for (i32 x = x0; x <= x1; ++x) {
                    if (sampler(x, y, z).solidity == VoxelSolidity::SOLID) {
                        hit = true;
                        return static_cast<f32>(z) - he.z - kSkinEps;
                    }
                }
            }
        }
    } else {
        const i32 zs = MaxCell(pos.z - he.z), ze = MinCell(target_z - he.z);
        for (i32 z = zs; z >= ze; --z) {
            for (i32 y = y0; y <= y1; ++y) {
                for (i32 x = x0; x <= x1; ++x) {
                    if (sampler(x, y, z).solidity == VoxelSolidity::SOLID) {
                        hit = true;
                        return static_cast<f32>(z + 1) + he.z + kSkinEps;
                    }
                }
            }
        }
    }
    return target_z;
}

void SweptAABB3D::ScanVolumeFlags(
        float3 pos,
        float3 he,
        const VoxelSampler3D& sampler,
        SweptMoveResult3D& out
    ) {
    const i32 x0 = MinCell(pos.x - he.x), x1 = MaxCell(pos.x + he.x);
    const i32 y0 = MinCell(pos.y - he.y), y1 = MaxCell(pos.y + he.y);
    const i32 z0 = MinCell(pos.z - he.z), z1 = MaxCell(pos.z + he.z);
    for (i32 y = y0; y <= y1; ++y) {
        for (i32 z = z0; z <= z1; ++z) {
            for (i32 x = x0; x <= x1; ++x) {
                const auto s = sampler(x, y, z).solidity;
                if (s == VoxelSolidity::FLUID) out.in_fluid = true;
                if (s == VoxelSolidity::HAZARD) out.touching_hazard = true;
            }
        }
    }
}

SweptMoveResult2D SweptAABB2D::MoveAndSlide(
        float2 pos,
        float2 half_extents,
        float2 vel,
        f32 dt,
        const VoxelSampler2D& sampler,
        bool drop_through_platforms) {
    SweptMoveResult2D out{};
    out.new_pos = pos;
    out.new_vel = vel;
    if (!sampler || !std::isfinite(dt) || dt <= 0.0f ||
        !std::isfinite(pos.x) || !std::isfinite(pos.y) ||
        !std::isfinite(vel.x) || !std::isfinite(vel.y) ||
        half_extents.x <= 0.0f || half_extents.y <= 0.0f) {
        return out;
    }

    const f32 max_move = std::max(std::abs(vel.x * dt), std::abs(vel.y * dt));
    const u32 substeps = std::clamp<u32>(static_cast<u32>(std::ceil(max_move / 0.4f)), 1u, 64u);
    const f32 sub_dt = dt / static_cast<f32>(substeps);

    for (u32 s = 0; s < substeps; ++s) {
        // Vertical sweep (Y up)
        const f32 prev_bottom = out.new_pos.y - half_extents.y;
        const f32 dy = out.new_vel.y * sub_dt;
        const f32 target_y = out.new_pos.y + dy;
        const i32 x0 = MinCell(out.new_pos.x - half_extents.x);
        const i32 x1 = MaxCell(out.new_pos.x + half_extents.x);

        if (dy < 0.0f) {
            const i32 ys = MaxCell(prev_bottom);
            const i32 ye = MinCell(target_y - half_extents.y);
            f32 landed_y = target_y;
            bool landed = false;
            for (i32 y = ys; y >= ye && !landed; --y) {
                const f32 tile_top = static_cast<f32>(y + 1);
                for (i32 x = x0; x <= x1; ++x) {
                    const auto cell = sampler(x, y);
                    if (cell.solidity == VoxelSolidity::SOLID) {
                        landed_y = tile_top + half_extents.y + kSkinEps;
                        out.on_ground = true;
                        landed = true;
                        break;
                    }
                    if (cell.solidity == VoxelSolidity::ONE_WAY_PLATFORM &&
                        !drop_through_platforms && prev_bottom >= tile_top - 0.05f) {
                        landed_y = tile_top + half_extents.y + kSkinEps;
                        out.on_ground = true;
                        out.on_platform = true;
                        landed = true;
                        break;
                    }
                }
            }
            if (landed) out.new_vel.y = 0.0f;
            out.new_pos.y = landed_y;
        } else if (dy > 0.0f) {
            const i32 ys = MinCell(out.new_pos.y + half_extents.y);
            const i32 ye = MaxCell(target_y + half_extents.y);
            f32 hit_y = target_y;
            bool bumped = false;
            for (i32 y = ys; y <= ye && !bumped; ++y) {
                for (i32 x = x0; x <= x1; ++x) {
                    if (sampler(x, y).solidity == VoxelSolidity::SOLID) {
                        hit_y = static_cast<f32>(y) - half_extents.y - kSkinEps;
                        out.hit_ceiling = true;
                        out.new_vel.y = 0.0f;
                        bumped = true;
                        break;
                    }
                }
            }
            out.new_pos.y = hit_y;
        }

        // Horizontal sweep
        const f32 dx = out.new_vel.x * sub_dt;
        const f32 target_x = out.new_pos.x + dx;
        const i32 y0 = MinCell(out.new_pos.y - half_extents.y);
        const i32 y1 = MaxCell(out.new_pos.y + half_extents.y);
        if (dx > 0.0f) {
            const i32 xs = MinCell(out.new_pos.x + half_extents.x);
            const i32 xe = MaxCell(target_x + half_extents.x);
            bool hit = false;
            f32 hit_x = target_x;
            for (i32 x = xs; x <= xe && !hit; ++x) {
                for (i32 y = y0; y <= y1; ++y) {
                    if (sampler(x, y).solidity == VoxelSolidity::SOLID) {
                        hit_x = static_cast<f32>(x) - half_extents.x - kSkinEps;
                        out.hit_wall = true;
                        out.new_vel.x = 0.0f;
                        hit = true;
                        break;
                    }
                }
            }
            out.new_pos.x = hit_x;
        } else if (dx < 0.0f) {
            const i32 xs = MaxCell(out.new_pos.x - half_extents.x);
            const i32 xe = MinCell(target_x - half_extents.x);
            bool hit = false;
            f32 hit_x = target_x;
            for (i32 x = xs; x >= xe && !hit; --x) {
                for (i32 y = y0; y <= y1; ++y) {
                    if (sampler(x, y).solidity == VoxelSolidity::SOLID) {
                        hit_x = static_cast<f32>(x + 1) + half_extents.x + kSkinEps;
                        out.hit_wall = true;
                        out.new_vel.x = 0.0f;
                        hit = true;
                        break;
                    }
                }
            }
            out.new_pos.x = hit_x;
        }

        // Volume & slope scan
        const i32 vx0 = MinCell(out.new_pos.x - half_extents.x);
        const i32 vx1 = MaxCell(out.new_pos.x + half_extents.x);
        const i32 vy0 = MinCell(out.new_pos.y - half_extents.y);
        const i32 vy1 = MaxCell(out.new_pos.y + half_extents.y);
        for (i32 y = vy0; y <= vy1; ++y) {
            for (i32 x = vx0; x <= vx1; ++x) {
                const auto c = sampler(x, y);
                if (c.solidity == VoxelSolidity::FLUID) out.in_fluid = true;
                if (c.solidity == VoxelSolidity::CLIMBABLE) out.on_climbable = true;
                if (c.solidity == VoxelSolidity::HAZARD) out.touching_hazard = true;
                if (c.solidity == VoxelSolidity::SLOPE_LEFT || c.solidity == VoxelSolidity::SLOPE_RIGHT) {
                    const f32 frac = std::clamp(out.new_pos.x - static_cast<f32>(x), 0.0f, 1.0f);
                    const f32 slope_y = static_cast<f32>(y) +
                        (c.solidity == VoxelSolidity::SLOPE_LEFT ? (1.0f - frac) : frac);
                    if (out.new_pos.y - half_extents.y < slope_y && out.new_vel.y <= 0.0f) {
                        out.new_pos.y = slope_y + half_extents.y + kSkinEps;
                        out.new_vel.y = 0.0f;
                        out.on_ground = true;
                    }
                }
            }
        }
        // Resting ground probe (prevents on_ground flickering at small dt / low gravity_scale)
        if (!out.on_ground && out.new_vel.y <= 0.0f) {
            const f32 probe_bottom = out.new_pos.y - half_extents.y - 0.01f;
            const i32 py = MinCell(probe_bottom);
            const f32 tile_top = static_cast<f32>(py + 1);
            for (i32 x = vx0; x <= vx1; ++x) {
                const auto c = sampler(x, py);
                if (c.solidity == VoxelSolidity::SOLID) {
                    out.on_ground = true;
                    break;
                }
                if (c.solidity == VoxelSolidity::ONE_WAY_PLATFORM &&
                    !drop_through_platforms && (out.new_pos.y - half_extents.y) >= tile_top - 0.05f) {
                    out.on_ground = true;
                    out.on_platform = true;
                    break;
                }
            }
        }
    }
    return out;
}

ErrorCode VoxelPhysicsDriver::Initialize(const WorldDriverInitParams& params) noexcept {
    if (!params.capability_key.empty()) capability_key_ = params.capability_key;
    priority_ = params.priority;
    initialized_ = true;
    return ErrorCode::SUCCESS;
}

ErrorCode VoxelPhysicsDriver::Step(const WorldDriverContext& ctx, WorldPatchBatch& out_batch) noexcept {
    if (!initialized_ || !ctx.snapshot || !sampler_ || !std::isfinite(ctx.delta_time) || ctx.delta_time <= 0.0) {
        return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
    }
    try {
        const f32 dt = static_cast<f32>(ctx.delta_time);
        for (const auto& [id, ent] : ctx.snapshot->entities) {
            const auto px = ReadReal(ent, mapping_.pos_x_field);
            const auto py = ReadReal(ent, mapping_.pos_y_field);
            const auto pz = ReadReal(ent, mapping_.pos_z_field);
            if (!px || !py || !pz) continue;
            const f32 vx = static_cast<f32>(ReadReal(ent, mapping_.vel_x_field).value_or(0.0));
            const f32 vy = static_cast<f32>(ReadReal(ent, mapping_.vel_y_field).value_or(0.0) +
                                            mapping_.gravity * dt);
            const f32 vz = static_cast<f32>(ReadReal(ent, mapping_.vel_z_field).value_or(0.0));
            const auto res = SweptAABB3D::MoveAndSlide(
                float3{static_cast<f32>(*px), static_cast<f32>(*py), static_cast<f32>(*pz)},
                mapping_.default_half_extents,
                float3{vx, vy, vz},
                dt,
                sampler_);
            if (!out_batch.PushSet(id, mapping_.pos_x_field, kernel::PropertyValue(static_cast<f64>(res.new_pos.x))) ||
                !out_batch.PushSet(id, mapping_.pos_y_field, kernel::PropertyValue(static_cast<f64>(res.new_pos.y))) ||
                !out_batch.PushSet(id, mapping_.pos_z_field, kernel::PropertyValue(static_cast<f64>(res.new_pos.z))) ||
                !out_batch.PushSet(id, mapping_.vel_x_field, kernel::PropertyValue(static_cast<f64>(res.new_vel.x))) ||
                !out_batch.PushSet(id, mapping_.vel_y_field, kernel::PropertyValue(static_cast<f64>(res.new_vel.y))) ||
                !out_batch.PushSet(id, mapping_.vel_z_field, kernel::PropertyValue(static_cast<f64>(res.new_vel.z)))) {
                return ErrorCode::ERR_PATCH_BUFFER_OVERFLOW;
            }
            if (mapping_.grounded_field != 0) {
                (void)out_batch.PushSet(id, mapping_.grounded_field, kernel::PropertyValue(res.on_ground));
            }
        }
        return ErrorCode::SUCCESS;
    } catch (...) {
        return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
    }
}

ErrorCode VoxelPhysicsDriver::Shutdown() noexcept {
    initialized_ = false;
    return ErrorCode::SUCCESS;
}

std::optional<f64> VoxelPhysicsDriver::ReadReal(const kernel::EntityState& ent, u32 field_id) noexcept {
    const auto it = ent.fields.find(field_id);
    if (it == ent.fields.end()) return std::nullopt;
    if (const auto* r = std::get_if<f64>(&it->second.StorageValue())) {
        return std::isfinite(*r) ? std::optional<f64>(*r) : std::nullopt;
    }
    return std::nullopt;
}

} // namespace worldloom::driver
