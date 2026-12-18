#pragma once

#include <cstdint>
#include <cstddef>
#include <span>
#include <array>
#include <concepts>
#include <type_traits>

namespace worldloom::core {

// 严格定长整数与基础类型
using u8  = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

using i8  = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

using f32 = float;
using f64 = double;
using usize = std::size_t;

// 硬件缓存行对齐常量
inline constexpr usize kCacheLineSize = 64;
inline constexpr usize kHalfCacheLineSize = 32;
inline constexpr usize kSimdVecSize = 16;

// 物理世界全局约束常量
inline constexpr usize kMaxEntitiesPerShard = 131072;
inline constexpr usize kMaxActiveComponents = 256;
inline constexpr f32   kWorldChunkSizeMeters = 1024.0f;
inline constexpr f32   kLeafCellSizeMeters = 16.0f;
inline constexpr usize kLeafCellsPerAxis = 64;
inline constexpr usize kTotalLeafCells = 4096;

// 紧凑 POD 类型概念约束
template <typename T>
concept TriviallyCopyablePOD = std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>;

} // namespace worldloom::core
