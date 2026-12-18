#include <worldloom/package/world_package_preview_runtime.hpp>

int main() {
    worldloom::kernel::WorldRuntime runtime({1, 1});
    return worldloom::package::WorldPackagePreviewRuntimeFactory::Create({}, 1, runtime, nullptr) ==
        worldloom::core::ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID ? 0 : 1;
}
