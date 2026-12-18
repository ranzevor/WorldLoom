#include <worldloom/package/world_package_author_evidence.hpp>

int main() {
    worldloom::kernel::WorldRuntime runtime({1, 1});
    worldloom::package::WorldPackageAuthorEvidenceBuilder builder(runtime);
    return builder.SetIdentity(1, 2) == worldloom::core::ErrorCode::SUCCESS ? 0 : 1;
}
