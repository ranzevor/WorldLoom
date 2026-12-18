#pragma once
#include "runtime_support.hpp"
#include <worldloom/sdk/v1/runtime.hpp>

namespace worldloom::apps::sdk {
[[nodiscard]] package::native::Service RuntimeService() noexcept;
} // namespace worldloom::apps::sdk
