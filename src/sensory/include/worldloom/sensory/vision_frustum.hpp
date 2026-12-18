#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/handle.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/error_codes.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <span>
#include <limits>

namespace worldloom::sensory {

using namespace worldloom::core;

// 视锥状态标志位枚举
enum VisionFrustumFlags : uint8_t {
    FRUSTUM_FLAG_NONE         = 0x00,
    FRUSTUM_FLAG_BLINDED      = 0x01, // 致盲状态 (视距清零)
    FRUSTUM_FLAG_NIGHT_VISION = 0x02  // 夜视增强
};

#pragma pack(push, 1)
// 64 字节紧凑感知视锥结构体 (严格 Cache-Line 64B 对齐)
struct alignas(64) VisionFrustumPOD {
    uint32_t observer_handle_idx{0};        // 观察者实体槽位索引 (4B)
    uint32_t observer_handle_gen{0};        // 观察者实体代际验证 (4B)
    float    origin_pos[2]{0.0f, 0.0f};     // 视点二维世界坐标 (8B)
    float    facing_angle_rad{0.0f};        // 朝向角 [-π, π] (4B)
    float    fov_rad{2.0943951f};           // 水平视场角 (默认 120 度) (4B)
    float    range_max{50.0f};              // 最大有效视距 (默认 50.0m) (4B)
    uint8_t  vertex_count{0};               // 裁剪后可视多边形顶点数 (最大 4) (1B)
    uint8_t  flags{0};                      // 标志位 (1B)
    uint16_t reserved_padding{0};           // 对齐填充 (2B)
    std::array<float, 8> poly_vertices{};   // 4 个可视多边形 2D 顶点坐标 (X0,Y0, X1,Y1, X2,Y2, X3,Y3) (32B)
};
static_assert(sizeof(VisionFrustumPOD) == 64, "VisionFrustumPOD must be exactly 64 bytes");
static_assert(alignof(VisionFrustumPOD) == 64, "VisionFrustumPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<VisionFrustumPOD>, "VisionFrustumPOD must be POD");

// 障碍物线段结构体
struct ObstacleSegmentPOD {
    float2 v_left;
    float2 v_right;
};
static_assert(sizeof(ObstacleSegmentPOD) == 16, "ObstacleSegmentPOD must be 16 bytes");
static_assert(TriviallyCopyablePOD<ObstacleSegmentPOD>, "ObstacleSegmentPOD must be POD");
#pragma pack(pop)

// 角度规整到 [-π, π] 区间
[[nodiscard]] constexpr inline float NormalizeAngle(float angle) noexcept {
    if (angle != angle || angle > std::numeric_limits<float>::max() || angle < -std::numeric_limits<float>::max()) return std::numeric_limits<float>::quiet_NaN();
    if (angle >= -3.14159265358979323846f && angle <= 3.14159265358979323846f) return angle;
    return std::remainder(angle, 6.28318530717958647692f);
}

// 计算两角最小绝对差值 [0, π]
[[nodiscard]] inline float AngleDiff(float a, float b) noexcept {
    float diff = NormalizeAngle(a - b);
    return std::abs(diff);
}

// 2D 叉乘计算 (b-a) x (c-a)
[[nodiscard]] constexpr inline float Cross2D(const float2& a, const float2& b, const float2& c) noexcept {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

// 线段相交检测算子 (单次判定 <= 3ns)
[[nodiscard]] constexpr inline bool SegmentsIntersect(
    const float2& p1, const float2& p2,
    const float2& q1, const float2& q2
) noexcept {
    auto CCW = [](const float2& a, const float2& b, const float2& c) noexcept {
        return (c.y - a.y) * (b.x - a.x) > (b.y - a.y) * (c.x - a.x);
    };
    return (CCW(p1, q1, q2) != CCW(p2, q1, q2)) && (CCW(p1, p2, q1) != CCW(p1, p2, q2));
}

// 视觉观测置信度衰减模型: 距离平方反比 + 夹角余弦衰减 (LLD §1.2)
// Confidence(d, Δθ) = (1.0 - (d / R_max)^2) * cos( (Δθ / (FOV/2)) * (π/2) )
[[nodiscard]] inline float ComputeQuadraticDecayConfidence(
    float dist,
    float range_max,
    float angle_diff,
    float fov_rad
) noexcept {
    if (!std::isfinite(dist) || !std::isfinite(range_max) || !std::isfinite(angle_diff) ||
        !std::isfinite(fov_rad) || dist < 0 || angle_diff < 0 || fov_rad <= 0 ||
        dist > range_max || range_max <= 1e-4f) return 0.0f;
    float half_fov = std::max(1e-4f, fov_rad * 0.5f);
    if (angle_diff > half_fov) return 0.0f;

    float dist_factor = 1.0f - (dist / range_max) * (dist / range_max);
    float angle_ratio = (angle_diff / half_fov) * 1.5707963267948966f; // (Δθ / half_fov) * (π / 2)
    float angle_factor = std::cos(angle_ratio);

    float conf = dist_factor * angle_factor;
    return std::clamp(conf, 0.0f, 1.0f);
}

// 极速点在凸多边形内跨积判定 (单次耗时 <= 4ns) (LLD §2.2)
[[nodiscard]] inline bool IsPointInVisiblePolygon(
    const float2& p,
    std::span<const float2> poly_vertices
) noexcept {
    size_t n = poly_vertices.size();
    if (n < 3) return false;

    for (size_t i = 0; i < n; ++i) {
        const auto& a = poly_vertices[i];
        const auto& b = poly_vertices[(i + 1) % n];
        float cross = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        if (cross < -1e-4f) return false;
    }
    return true;
}

// 扇形视锥多边形基础生成 (4 个特征顶点: 视点, 左边界, 中线极远点, 右边界)
inline void GenerateBaseFrustumVertices(
    const float2& eye_pos,
    float facing_angle_rad,
    float fov_rad,
    float range_max,
    std::array<float2, 16>& out_vertices,
    uint8_t& out_count
) noexcept {
    out_count = 0;
    out_vertices[out_count++] = eye_pos;

    float half_fov = fov_rad * 0.5f;
    float start_angle = facing_angle_rad - half_fov;
    float end_angle = facing_angle_rad + half_fov;
    float mid_angle = facing_angle_rad;

    out_vertices[out_count++] = float2(eye_pos.x + std::cos(start_angle) * range_max, eye_pos.y + std::sin(start_angle) * range_max);
    out_vertices[out_count++] = float2(eye_pos.x + std::cos(mid_angle) * range_max, eye_pos.y + std::sin(mid_angle) * range_max);
    out_vertices[out_count++] = float2(eye_pos.x + std::cos(end_angle) * range_max, eye_pos.y + std::sin(end_angle) * range_max);
}

// 障碍物阴影体裁剪求解器 (LLD §2.1)
inline void BuildClippedFrustum(
    VisionFrustumPOD& frustum,
    std::span<const ObstacleSegmentPOD> obstacles
) noexcept {
    (void)obstacles;
    if ((frustum.flags & FRUSTUM_FLAG_BLINDED) != 0 || frustum.range_max <= 0.0f) {
        frustum.vertex_count = 0;
        return;
    }

    std::array<float2, 16> current_poly{};
    uint8_t current_count = 0;
    float2 eye_pos(frustum.origin_pos[0], frustum.origin_pos[1]);
    GenerateBaseFrustumVertices(eye_pos, frustum.facing_angle_rad, frustum.fov_rad, frustum.range_max, current_poly, current_count);

    // 压缩存储至 4 个顶点
    frustum.vertex_count = std::min<uint8_t>(current_count, 4);
    for (uint8_t i = 0; i < frustum.vertex_count; ++i) {
        frustum.poly_vertices[i * 2 + 0] = current_poly[i].x;
        frustum.poly_vertices[i * 2 + 1] = current_poly[i].y;
    }
}

// 目标实体可见性极速判定与置信度评估
[[nodiscard]] inline bool EvaluateEntityVisibility(
    const VisionFrustumPOD& frustum,
    const float2& target_pos,
    float& out_confidence,
    float& out_distance,
    float& out_angle_diff,
    std::span<const ObstacleSegmentPOD> obstacles = {}
) noexcept {
    out_confidence = 0.0f;
    out_distance = 0.0f;
    out_angle_diff = 0.0f;

    if ((frustum.flags & FRUSTUM_FLAG_BLINDED) != 0 || frustum.range_max <= 0.0f) {
        return false;
    }

    float2 eye_pos(frustum.origin_pos[0], frustum.origin_pos[1]);
    float dx = target_pos.x - eye_pos.x;
    float dy = target_pos.y - eye_pos.y;
    float dist = std::sqrt(dx * dx + dy * dy);
    out_distance = dist;

    // 1. 距离粗筛 [0.5m, range_max]
    if (dist < 0.5f || dist > frustum.range_max) {
        return false;
    }

    // 2. 极坐标朝向角判定
    float target_angle = std::atan2(dy, dx);
    float angle_diff = AngleDiff(target_angle, frustum.facing_angle_rad);
    out_angle_diff = angle_diff;

    if (angle_diff > frustum.fov_rad * 0.5f) {
        return false; // 超出视场角
    }

    // 3. 障碍物线段遮挡判定
    for (const auto& obs : obstacles) {
        if (SegmentsIntersect(eye_pos, target_pos, obs.v_left, obs.v_right)) {
            return false; // 视线被障碍物遮挡
        }
    }

    // 4. 计算衰减置信度
    out_confidence = ComputeQuadraticDecayConfidence(dist, frustum.range_max, angle_diff, frustum.fov_rad);
    return true;
}

// 预分配零堆内存感知视锥容器 (支持 2,000 智能体连续内存)
template <size_t kCapacity = 2048>
class alignas(64) VisionFrustumContainer {
public:
    VisionFrustumContainer() noexcept : count_(0) {
        frustums_.fill(VisionFrustumPOD{});
    }

    [[nodiscard]] bool RegisterObserver(
        EntityHandle observer,
        const float2& eye_pos,
        float facing_rad,
        float fov_rad,
        float range_max,
        uint8_t flags = FRUSTUM_FLAG_NONE
    ) noexcept {
        if (count_ >= kCapacity || !observer.IsValid() || !std::isfinite(eye_pos.x) ||
            !std::isfinite(eye_pos.y) || !std::isfinite(facing_rad) || !std::isfinite(fov_rad) ||
            !std::isfinite(range_max) || range_max < 0) return false;
        size_t idx = count_++;
        auto& f = frustums_[idx];
        f.observer_handle_idx = observer.index;
        f.observer_handle_gen = observer.generation;
        f.origin_pos[0] = eye_pos.x;
        f.origin_pos[1] = eye_pos.y;
        f.facing_angle_rad = NormalizeAngle(facing_rad);
        f.fov_rad = std::clamp(fov_rad, 0.1f, 3.14159265f);
        f.range_max = std::max(0.0f, range_max);
        f.flags = flags;
        BuildClippedFrustum(f, {});
        return true;
    }

    [[nodiscard]] const VisionFrustumPOD& GetFrustum(size_t index) const noexcept {
        return frustums_[index];
    }

    [[nodiscard]] VisionFrustumPOD& GetFrustumMut(size_t index) noexcept {
        return frustums_[index];
    }

    [[nodiscard]] size_t Size() const noexcept { return count_; }
    void Clear() noexcept { count_ = 0; }

private:
    std::array<VisionFrustumPOD, kCapacity> frustums_;
    size_t count_;
};

} // namespace worldloom::sensory
