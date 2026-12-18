#pragma once

#include "types.hpp"
#include <chrono>
#include <ctime>

namespace worldloom::core {

inline constexpr u32 kTargetFps = 60;
inline constexpr u32 kFrameBudgetUs = 16666;
inline constexpr u64 kFrameBudgetNs = 16666666ULL;
inline constexpr f32 kDeltaTimeSec = 1.0f / 60.0f;

using TimePointNs = u64;
using DurationNs  = u64;

[[nodiscard]] inline TimePointNs GetMonotonicTimeNs() noexcept {
#if defined(__linux__)
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return static_cast<u64>(ts.tv_sec) * 1'000'000'000ULL + static_cast<u64>(ts.tv_nsec);
#else
    // steady_clock 保持单调性；其纪元只用于本进程的间隔与调度计算。
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

} // namespace worldloom::core
