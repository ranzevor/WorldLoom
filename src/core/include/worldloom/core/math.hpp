#pragma once

#include "types.hpp"
#include <cmath>
#include <algorithm>

namespace worldloom::core {

#pragma pack(push, 1)
struct float2 {
    f32 x{0.0f};
    f32 y{0.0f};

    constexpr float2() noexcept = default;
    constexpr float2(f32 px, f32 py) noexcept : x(px), y(py) {}

    constexpr float2 operator+(const float2& o) const noexcept { return {x + o.x, y + o.y}; }
    constexpr float2 operator-(const float2& o) const noexcept { return {x - o.x, y - o.y}; }
    constexpr float2 operator*(f32 s) const noexcept { return {x * s, y * s}; }
    constexpr float2 operator/(f32 s) const noexcept { return {x / s, y / s}; }
    constexpr float2 operator-() const noexcept { return {-x, -y}; }

    constexpr float2& operator+=(const float2& o) noexcept { x += o.x; y += o.y; return *this; }
    constexpr float2& operator-=(const float2& o) noexcept { x -= o.x; y -= o.y; return *this; }
    constexpr float2& operator*=(f32 s) noexcept { x *= s; y *= s; return *this; }
    constexpr float2& operator/=(f32 s) noexcept { x /= s; y /= s; return *this; }

    constexpr bool operator==(const float2& o) const noexcept = default;
};
static_assert(sizeof(float2) == 8, "float2 must be exactly 8 bytes");
static_assert(TriviallyCopyablePOD<float2>, "float2 must be POD");

struct float3 {
    f32 x{0.0f};
    f32 y{0.0f};
    f32 z{0.0f};

    constexpr float3() noexcept = default;
    constexpr float3(f32 px, f32 py, f32 pz) noexcept : x(px), y(py), z(pz) {}

    constexpr float3 operator+(const float3& o) const noexcept { return {x + o.x, y + o.y, z + o.z}; }
    constexpr float3 operator-(const float3& o) const noexcept { return {x - o.x, y - o.y, z - o.z}; }
    constexpr float3 operator*(f32 s) const noexcept { return {x * s, y * s, z * s}; }
    constexpr float3 operator/(f32 s) const noexcept { return {x / s, y / s, z / s}; }
    constexpr float3 operator-() const noexcept { return {-x, -y, -z}; }

    constexpr float3& operator+=(const float3& o) noexcept { x += o.x; y += o.y; z += o.z; return *this; }
    constexpr float3& operator-=(const float3& o) noexcept { x -= o.x; y -= o.y; z -= o.z; return *this; }
    constexpr float3& operator*=(f32 s) noexcept { x *= s; y *= s; z *= s; return *this; }
    constexpr float3& operator/=(f32 s) noexcept { x /= s; y /= s; z /= s; return *this; }

    constexpr bool operator==(const float3& o) const noexcept = default;
};
static_assert(sizeof(float3) == 12, "float3 must be exactly 12 bytes");
static_assert(TriviallyCopyablePOD<float3>, "float3 must be POD");

struct float4 {
    f32 x{0.0f};
    f32 y{0.0f};
    f32 z{0.0f};
    f32 w{0.0f};

    constexpr float4() noexcept = default;
    constexpr float4(f32 px, f32 py, f32 pz, f32 pw) noexcept : x(px), y(py), z(pz), w(pw) {}

    constexpr float4 operator+(const float4& o) const noexcept { return {x + o.x, y + o.y, z + o.z, w + o.w}; }
    constexpr float4 operator-(const float4& o) const noexcept { return {x - o.x, y - o.y, z - o.z, w - o.w}; }
    constexpr float4 operator*(f32 s) const noexcept { return {x * s, y * s, z * s, w * s}; }
    constexpr float4 operator/(f32 s) const noexcept { return {x / s, y / s, z / s, w / s}; }

    constexpr bool operator==(const float4& o) const noexcept = default;
};
static_assert(sizeof(float4) == 16, "float4 must be exactly 16 bytes");
static_assert(TriviallyCopyablePOD<float4>, "float4 must be POD");
#pragma pack(pop)

// 向量几何点积与叉积函数
[[nodiscard]] constexpr f32 Dot(const float2& a, const float2& b) noexcept {
    return a.x * b.x + a.y * b.y;
}

[[nodiscard]] constexpr f32 Cross2D(const float2& a, const float2& b) noexcept {
    return a.x * b.y - a.y * b.x;
}

[[nodiscard]] constexpr f32 Dot(const float3& a, const float3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

[[nodiscard]] constexpr float3 Cross3D(const float3& a, const float3& b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

[[nodiscard]] inline f32 Length(const float2& v) noexcept {
    return std::sqrt(Dot(v, v));
}

[[nodiscard]] inline f32 Length(const float3& v) noexcept {
    return std::sqrt(Dot(v, v));
}

[[nodiscard]] inline float2 Normalize(const float2& v) noexcept {
    f32 len = Length(v);
    if (len < 1e-6f) return {0.0f, 0.0f};
    return v / len;
}

[[nodiscard]] inline float3 Normalize(const float3& v) noexcept {
    f32 len = Length(v);
    if (len < 1e-6f) return {0.0f, 0.0f, 0.0f};
    return v / len;
}

[[nodiscard]] inline float2 ClampMagnitude(const float2& v, f32 max_len) noexcept {
    f32 len_sq = Dot(v, v);
    if (len_sq > max_len * max_len && len_sq > 1e-6f) {
        return v * (max_len / std::sqrt(len_sq));
    }
    return v;
}

[[nodiscard]] inline float3 ClampMagnitude(const float3& v, f32 max_len) noexcept {
    f32 len_sq = Dot(v, v);
    if (len_sq > max_len * max_len && len_sq > 1e-6f) {
        return v * (max_len / std::sqrt(len_sq));
    }
    return v;
}

} // namespace worldloom::core
