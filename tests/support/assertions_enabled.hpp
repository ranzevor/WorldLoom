#pragma once

// 在任何项目头之前启用断言，包括 Release 配置。
#undef NDEBUG
#include <cassert>

static_assert([] {
    bool evaluated = false;
    assert((evaluated = true));
    return evaluated;
}(), "WorldLoom tests require active assertions");
