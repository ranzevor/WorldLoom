#include <worldloom/core/platform_paths.hpp>

int main() {
    const auto name = worldloom::core::PlatformPath("consumer");
    const auto combined = worldloom::core::PlatformPathJoin(name, name);
    return worldloom::core::PlatformPathString(name) == "consumer" && combined.filename() == name ? 0 : 1;
}
