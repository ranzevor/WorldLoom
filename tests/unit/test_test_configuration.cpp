#include "../support/performance_check.hpp"

#include <cassert>
#include <iostream>
#include <sstream>
#include <string>

int main() {
    // 必须用独立错误返回检查副作用，避免验证本身随 NDEBUG 一同消失。
    int assertion_evaluations = 0;
    assert(++assertion_evaluations == 1);
    if (assertion_evaluations != 1) {
        std::cerr << "Test assertions were disabled.\n";
        return 1;
    }

    int performance_evaluations = 0;
    WORLDLOOM_CHECK_PERFORMANCE(++performance_evaluations == 1);
    if (performance_evaluations != 1) {
        std::cerr << "Performance expression was not evaluated exactly once.\n";
        return 1;
    }

#if defined(WORLDLOOM_OBSERVE_PERFORMANCE) && WORLDLOOM_OBSERVE_PERFORMANCE
    std::ostringstream observation;
    auto* original_buffer = std::cerr.rdbuf(observation.rdbuf());
    WORLDLOOM_CHECK_PERFORMANCE(++performance_evaluations == 0);
    std::cerr.rdbuf(original_buffer);

    if (performance_evaluations != 2) {
        std::cerr << "Failed performance expression was not evaluated exactly once.\n";
        return 1;
    }
    if (observation.str().find("[WorldLoom PERFORMANCE OBSERVATION]") == std::string::npos ||
        observation.str().find("++performance_evaluations == 0") == std::string::npos) {
        std::cerr << "Performance observation did not identify the exceeded threshold.\n";
        return 1;
    }
    std::cout << "Assertions enabled; performance observations retain expression evaluation.\n";
#else
    std::cout << "Assertions enabled; historical performance enforcement retains expression evaluation.\n";
#endif
    return 0;
}
