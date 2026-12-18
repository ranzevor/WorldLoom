#pragma once

#include <iostream>

#if defined(WORLDLOOM_TEST_ASAN_UBSAN)
#if defined(__clang__)
#if !__has_feature(address_sanitizer) || !__has_feature(undefined_behavior_sanitizer)
#error ASan and UBSan instrumentation are required for this test configuration
#endif
#elif !defined(__SANITIZE_ADDRESS__)
#error ASan instrumentation is required for this test configuration
#endif
#endif

namespace worldloom::tests {
inline void ReportSanitizerInstrumentation() {
#if defined(WORLDLOOM_TEST_ASAN_UBSAN)
    std::cout << "WORLDLOOM_SANITIZERS=address,undefined" << std::endl;
#endif
}
}
