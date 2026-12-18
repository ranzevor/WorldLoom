#pragma once
#include "studio_extension.hpp"
#include "studio_support.hpp"
#include "authoring_schema.hpp"
#include <worldloom/package/native_api.hpp>
#include <array>

namespace worldloom::apps::sdk {
[[nodiscard]] package::native::Service StudioService() noexcept;
} // namespace worldloom::apps::sdk
