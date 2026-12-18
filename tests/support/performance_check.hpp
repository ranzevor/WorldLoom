#pragma once

#include <cstdlib>
#include <iostream>

// 实测耗时沿用各用例的历史阈值。共享宿主的功能回归可选择只记录超限，
// 不把耗时波动等同于功能失败；该模式不影响普通 assert 或工作负载执行。
namespace worldloom::test {

inline void CheckPerformance(
    bool passed,
    const char* expression,
    const char* file,
    int line) {
    if (passed) {
        return;
    }

#if defined(WORLDLOOM_OBSERVE_PERFORMANCE) && WORLDLOOM_OBSERVE_PERFORMANCE
    std::cerr << "[WorldLoom PERFORMANCE OBSERVATION] " << file << ':' << line
              << ": historical threshold exceeded: " << expression << '\n';
#else
    std::cerr << "[WorldLoom PERFORMANCE FAILURE] " << file << ':' << line
              << ": historical threshold exceeded: " << expression << std::endl;
    std::abort();
#endif
}

} // namespace worldloom::test

// 表达式在两种模式下均只求值一次，也不受 NDEBUG 影响。
#define WORLDLOOM_CHECK_PERFORMANCE(expression) \
    ::worldloom::test::CheckPerformance( \
        static_cast<bool>(expression), #expression, __FILE__, __LINE__)
